#include "torrent/engine.hpp"

#include <dirent.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <limits>

#include <libtorrent/add_torrent_params.hpp>
#include <libtorrent/alert_types.hpp>
#include <libtorrent/announce_entry.hpp>
#include <libtorrent/address.hpp>
#include <libtorrent/file_storage.hpp>
#include <libtorrent/ip_filter.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/magnet_uri.hpp>
#include <libtorrent/peer_info.hpp>
#include <libtorrent/posix_disk_io.hpp>
#include <libtorrent/pread_disk_io.hpp>
#include <libtorrent/read_resume_data.hpp>
#include <libtorrent/session.hpp>
#include <libtorrent/session_params.hpp>
#include <libtorrent/session_stats.hpp>
#include <libtorrent/torrent_flags.hpp>
#include <libtorrent/torrent_info.hpp>
#include <libtorrent/torrent_status.hpp>
#include <libtorrent/version.hpp>
#include <libtorrent/write_resume_data.hpp>

#include "core/version.hpp"
#include "diagnostics/log.hpp"
#include "platform/platform.hpp"
#include "storage/gap_guard.hpp"
#include "storage/sandbox.hpp"

namespace lt = libtorrent;
using lt::torrent_flags_t;

namespace pt {
namespace {

constexpr size_t kMaxTorrents = 200;
constexpr int kMaxFiles = 20000;
constexpr size_t kMaxTorrentFile = 10 << 20;

// Every connection takes a file descriptor; leave some for files and the web page.
int connection_limit(int wanted) {
  rlimit r{};
  if (::getrlimit(RLIMIT_NOFILE, &r) != 0 || r.rlim_cur == RLIM_INFINITY || r.rlim_cur > 100000) return wanted;
  return std::max(10, std::min(wanted, int(r.rlim_cur) - 128));
}

lt::settings_pack make_settings(const Settings& s) {
  lt::settings_pack p;
  using sp = lt::settings_pack;
  p.set_str(sp::user_agent, std::string(PT_NAME "/" PT_VERSION " libtorrent/") + lt::version());
  p.set_str(sp::listen_interfaces, "0.0.0.0:" + std::to_string(s.torrent_port));
  p.set_int(sp::alert_mask, int(static_cast<uint32_t>(lt::alert_category::error | lt::alert_category::status | lt::alert_category::storage)));
  p.set_int(sp::alert_queue_size, 4000);
  p.set_bool(sp::enable_dht, s.dht);
  p.set_bool(sp::enable_lsd, s.lsd);
  p.set_bool(sp::enable_upnp, s.upnp);
  p.set_bool(sp::enable_natpmp, s.upnp);
  p.set_bool(sp::enable_ip_notifier, false);  // the app reopens sockets itself, see reopen_network()
  p.set_bool(sp::validate_https_trackers, true);
  p.set_bool(sp::ssrf_mitigation, true);
  p.set_int(sp::download_rate_limit, s.download_limit_kib * 1024);
  p.set_int(sp::upload_rate_limit, s.upload_limit_kib * 1024);
  p.set_int(sp::connections_limit, connection_limit(s.max_connections));
  p.set_int(sp::connection_speed, 40);
  p.set_int(sp::torrent_connect_boost, 60);
  p.set_int(sp::utp_connect_timeout, 1500);  // peers without uTP are tried over TCP only after this
  p.set_bool(sp::announce_to_all_trackers, true);  // more peers sooner
  p.set_bool(sp::announce_to_all_tiers, true);
  // the default holds TCP back as soon as a single uTP peer is connected
  p.set_int(sp::mixed_mode_algorithm, sp::prefer_tcp);
  // our libtorrent patch keeps sequential downloads within a window, which is for drives
  // without sparse files only and slows the others down
  p.set_bool(sp::auto_sequential, false);
  p.set_int(sp::min_reconnect_time, 10);  // the default of 60 s leaves a resumed download idle for a minute
  p.set_int(sp::active_downloads, s.max_active_downloads);
  p.set_int(sp::active_seeds, s.max_active_seeds);
  p.set_int(sp::active_checking, 1);
  p.set_int(sp::active_limit, s.max_active_downloads + s.max_active_seeds + 4);
  auto enc = s.encryption == "forced" ? sp::pe_forced : s.encryption == "disabled" ? sp::pe_disabled : sp::pe_enabled;
  p.set_int(sp::out_enc_policy, enc);
  p.set_int(sp::in_enc_policy, enc);
  // memory: bounded queues instead of libtorrent's desktop defaults
  p.set_int(sp::max_queued_disk_bytes, 32 << 20);  // peers wait while more than this is unwritten
  p.set_int(sp::checking_mem_usage, 128);  // 16 KiB blocks
  p.set_int(sp::file_pool_size, 64);
  p.set_int(sp::aio_threads, 4);
  p.set_int(sp::hashing_threads, 2);
  p.set_int(sp::max_peerlist_size, 3000);
  p.set_int(sp::max_paused_peerlist_size, 200);
  p.set_int(sp::send_buffer_watermark, 256 * 1024);
  p.set_int(sp::max_metadata_size, int(kMaxTorrentFile));
  return p;
}

std::string id_of(const lt::info_hash_t& h) { auto b = h.get_best(); return hex(b.data(), size_t(b.size())); }

bool valid_id(const std::string& id) {
  return id.size() == 40 && id.find_first_not_of("0123456789abcdef") == std::string::npos;
}

// Structural checks libtorrent leaves to the application.
void check_layout(const lt::torrent_info& ti) {
  auto& fs = ti.layout();
  if (fs.num_files() > kMaxFiles) throw Error(400, "too_many_files", "the torrent has too many files");
  for (auto i : fs.file_range())
    if (fs.file_flags(i) & lt::file_storage::flag_symlink) throw Error(400, "torrent_symlink", "torrents with symbolic links are not accepted");
}

std::vector<lt::download_priority_t> to_priorities(const std::vector<int>& in, int count) {
  if (!in.empty() && int(in.size()) != count) throw Error(400, "bad_selection", "file selection does not match the torrent");
  std::vector<lt::download_priority_t> out(size_t(count), lt::default_priority);
  bool any = in.empty();
  for (size_t i = 0; i < in.size(); i++) {
    if (in[i] < 0 || in[i] > 7) throw Error(400, "bad_selection", "file priority must be 0..7");
    out[i] = lt::download_priority_t(uint8_t(in[i]));
    any = any || in[i] > 0;
  }
  if (!any) throw Error(400, "nothing_selected", "select at least one file");
  return out;
}

int64_t selected_size(const lt::file_storage& fs, const std::vector<lt::download_priority_t>& pr) {
  int64_t sum = 0;
  for (auto i : fs.file_range())
    if (!fs.pad_file_at(i) && (size_t(int(i)) >= pr.size() || pr[size_t(int(i))] != lt::dont_download)) sum += fs.file_size(i);
  return sum;
}

// Tracker URLs may contain private passkeys: show the host only.
std::string url_host(const std::string& url) {
  auto a = url.find("://");
  if (a == std::string::npos) return "";
  auto rest = url.substr(a + 3);
  rest = rest.substr(0, rest.find_first_of("/?#"));
  auto at = rest.rfind('@');
  return url.substr(0, a + 3) + (at == std::string::npos ? rest : rest.substr(at + 1));
}

std::string safe_text(std::string s) {
  if (!valid_utf8(s)) for (char& c : s) if (static_cast<unsigned char>(c) >= 0x80) c = '?';
  return s;
}
}  // namespace

struct Engine::Record {
  std::string id, storage, save_path, name;
  lt::torrent_handle h;       // invalid while the storage is not connected
  bool pending = true;        // waiting for the user to choose files
  bool user_paused = false;
  bool settled = false;       // completed, and saved as such
  bool pause_after_check = false;
  int64_t start_by = 0;       // waiting for the file selection to be applied, at most until then
  bool careful = false;       // on a drive without sparse files
  int64_t added = 0, verified = 0;
  std::string problem, problem_text;  // "", disk_full, storage_missing, file_error, torrent_symlink, ...
  lt::torrent_status st;
  bool have_status = false;
};

struct Engine::Impl {
  Options opt;
  Settings cfg;
  std::unique_ptr<lt::session> ses;
  mutable std::mutex mu;
  std::map<std::string, Record> recs;
  std::map<lt::torrent_handle, std::string> by_handle;
  std::thread worker;
  std::atomic<bool> quit{false};
  bool session_paused = false;
  int saves_pending = 0;
  int64_t last_save = 0, last_space = 0, last_awake = 0, last_mem = 0;
  int connection_cap = 0;  // reduced while memory use is above the limit
  std::string listen_error;
  bool listening = false;

  std::string dir() const { return opt.state_dir + "/torrents"; }
  std::string meta_path(const std::string& id) const { return dir() + "/" + id + ".json"; }
  std::string resume_path(const std::string& id) const { return dir() + "/" + id + ".resume"; }

  Record& get(const std::string& id) {
    auto it = recs.find(id);
    if (it == recs.end()) throw Error(404, "no_torrent", "no such torrent");
    return it->second;
  }
  Record& live(const std::string& id) {
    Record& r = get(id);
    if (!r.h.is_valid()) throw Error(409, "storage_missing", "the storage of this torrent is not connected", {{"storage", r.storage}});
    return r;
  }

  void save_meta(const Record& r) {
    json j = {{"storage", r.storage}, {"savePath", r.save_path}, {"name", r.name}, {"pending", r.pending}, {"userPaused", r.user_paused},
              {"settled", r.settled}, {"added", r.added}, {"verified", r.verified}, {"problem", r.problem}, {"problemText", r.problem_text}};
    write_file_atomic(meta_path(r.id), j.dump());
  }
  void try_save_meta(const Record& r) {
    try { save_meta(r); } catch (const std::exception& e) { log::error("torrent", std::string("cannot save torrent state: ") + e.what()); }
  }

  void request_save(Record& r, bool force = false) {
    if (!r.h.is_valid()) return;
    if (!force && !r.h.need_save_resume_data()) return;
    r.h.save_resume_data(lt::torrent_handle::save_info_dict);
    saves_pending++;
  }

  void apply_flags(const lt::torrent_handle& h) {
    h.set_flags(cfg.pex ? torrent_flags_t{} : lt::torrent_flags::disable_pex, lt::torrent_flags::disable_pex);
  }

  void run(Record& r) {  // let the queue decide when it is active
    r.start_by = 0;
    r.h.set_flags(lt::torrent_flags::auto_managed);
    r.h.resume();
  }
  void halt(Record& r) {
    r.start_by = 0;
    r.h.unset_flags(lt::torrent_flags::auto_managed);
    r.h.pause(lt::torrent_handle::graceful_pause);
  }

  void set_problem(Record& r, const std::string& code, const std::string& text) {
    r.problem = code;
    r.problem_text = safe_text(text);
    log::error("torrent", r.name + ": " + code + (text.empty() ? "" : ": " + text));
    if (r.h.is_valid()) halt(r);
    try_save_meta(r);
  }

  // Free bytes that new downloads may still claim on a storage.
  int64_t available(const std::string& storage, const std::string& except) {
    int64_t avail = int64_t(free_space(Sandbox::root(storage).folder)) - (int64_t(cfg.reserve_mb) << 20);
    for (auto& [id, r] : recs)
      if (id != except && r.storage == storage && !r.pending && r.have_status) avail -= std::max<int64_t>(0, r.st.total_wanted - r.st.total_wanted_done);
    return avail;
  }
  void require_space(const Record& r, int64_t need) {
    int64_t avail = available(r.storage, r.id);
    if (need > avail)
      throw Error(409, "not_enough_space", "not enough free space", {{"needed", need}, {"available", std::max<int64_t>(0, avail)}, {"storage", r.storage}});
  }

  // exFAT and FAT32 drives: keep the console responsive, see storage/gap_guard.hpp. Pieces
  // are fetched in order, so that files grow from the front and gaps stay short.
  static bool needs_care(const platform::StorageRoot& root) { return !root.fs.empty(); }

  static void require_file_sizes(const Record& r, const lt::file_storage& fs, const std::vector<lt::download_priority_t>& pr) {
    constexpr int64_t kLimit = 0xFFFFFFFFll;  // FAT32 keeps file sizes in 32 bits
    if (Sandbox::root(r.storage).fs != "FAT32") return;
    for (auto i : fs.file_range())
      if (!fs.pad_file_at(i) && pr[size_t(int(i))] != lt::dont_download && fs.file_size(i) > kLimit)
        throw Error(409, "file_too_big", "FAT32 cannot hold files of 4 GiB or more", {{"storage", r.storage}});
  }

  std::string attach(lt::add_torrent_params atp, Record r) {
    lt::error_code ec;
    auto root = Sandbox::root(r.storage);
    r.careful = needs_care(root);
    if (r.careful) {
      gap_guard::watch(root.base);
      atp.flags |= lt::torrent_flags::sequential_download;
    } else {
      atp.flags &= ~lt::torrent_flags::sequential_download;
    }
    atp.save_path = r.save_path;
    atp.flags |= lt::torrent_flags::duplicate_is_error;
    if (!cfg.pex) atp.flags |= lt::torrent_flags::disable_pex;
    r.h = ses->add_torrent(std::move(atp), ec);
    if (ec) throw Error(ec == lt::errors::duplicate_torrent ? 409 : 400, ec == lt::errors::duplicate_torrent ? "duplicate" : "bad_torrent", ec.message());
    std::string id = r.id;
    by_handle[r.h] = id;
    recs[id] = std::move(r);
    return id;
  }

  std::string add_new(lt::add_torrent_params atp) {
    if (recs.size() >= kMaxTorrents) throw Error(409, "too_many_torrents", "too many torrents in the list");
    Record r;
    r.id = id_of(atp.info_hashes);
    if (recs.count(r.id)) throw Error(409, "duplicate", "this torrent is already in the list", {{"id", r.id}});
    auto root = Sandbox::root(cfg.download_storage);
    r.storage = root.id;
    r.save_path = join_path(root.folder, cfg.download_subfolder);
    make_dirs(root.folder);
    Sandbox::resolve(root.id, cfg.download_subfolder, false);  // refuses symlinks on the way
    make_dirs(r.save_path);
    r.added = now_unix();
    r.name = safe_text(atp.ti ? atp.ti->name() : !atp.name.empty() ? atp.name : r.id);
    atp.file_priorities.clear();
    atp.flags &= ~(lt::torrent_flags::auto_managed | lt::torrent_flags::paused | lt::torrent_flags::seed_mode);
    atp.flags |= lt::torrent_flags::default_dont_download;
    // A .torrent already carries its file list. A magnet link has to run to fetch it.
    if (atp.ti) atp.flags |= lt::torrent_flags::paused;
    std::string id = attach(std::move(atp), std::move(r));
    Record& rec = recs[id];
    save_meta(rec);
    request_save(rec, true);
    log::info("torrent", "added " + rec.name);
    return id;
  }

  void load_all() {
    std::vector<std::string> ids;
    if (DIR* d = ::opendir(dir().c_str())) {
      while (dirent* e = ::readdir(d)) {
        std::string n = e->d_name;
        if (ends_with(n, ".json") && valid_id(n.substr(0, n.size() - 5))) ids.push_back(n.substr(0, n.size() - 5));
      }
      ::closedir(d);
    }
    for (auto& id : ids) {
      Record r;
      r.id = id;
      try {
        json j = json::parse(read_file(meta_path(id), 65536));
        r.storage = j.at("storage").get<std::string>();
        r.save_path = j.at("savePath").get<std::string>();
        r.name = j.value("name", id);
        r.pending = j.value("pending", true);
        r.user_paused = j.value("userPaused", false);
        r.settled = j.value("settled", false);
        r.added = j.value("added", int64_t(0));
        r.verified = j.value("verified", int64_t(0));
        r.problem = j.value("problem", "");
        r.problem_text = j.value("problemText", "");
      } catch (const std::exception& e) {
        log::error("torrent", "skipping an unreadable torrent record: " + std::string(e.what()));
        continue;
      }
      recs[id] = r;
      connect(id, opt.recheck);
    }
    log::info("torrent", "restored " + std::to_string(recs.size()) + " torrents");
  }

  // Loads a stored torrent into the session once its storage is present.
  void connect(const std::string& id, bool recheck) {
    Record& r = recs[id];
    try {
      auto root = Sandbox::root(r.storage);
      if (r.save_path.compare(0, root.folder.size(), root.folder) != 0) throw Error(400, "bad_path", "saved outside the download folder");
      auto buf = read_file(resume_path(id), 64 << 20);
      lt::error_code ec;
      auto atp = lt::read_resume_data(buf, ec);
      if (ec) throw Error(400, "bad_resume", "resume data is damaged: " + ec.message());
      if (atp.ti) check_layout(*atp.ti);
      // the program ended just after the start, before the selection was saved: ask again
      auto& pr = atp.file_priorities;
      if (!r.pending && atp.ti && !pr.empty() && int(pr.size()) >= atp.ti->layout().num_files() &&
          std::all_of(pr.begin(), pr.end(), [](lt::download_priority_t p) { return p == lt::dont_download; })) {
        log::warn("torrent", r.name + ": the file selection was not saved, choose the files again");
        r.pending = true;
        recheck = false;
      }
      if (r.problem == "storage_missing") { r.problem.clear(); r.problem_text.clear(); }
      bool run_now = r.pending ? !atp.ti : (!r.user_paused && r.problem.empty());
      atp.flags &= ~(lt::torrent_flags::paused | lt::torrent_flags::auto_managed);
      if (!run_now) atp.flags |= lt::torrent_flags::paused;
      else if (!r.pending) atp.flags |= lt::torrent_flags::auto_managed;
      Record copy = r;
      attach(std::move(atp), std::move(copy));
      Record& now = recs[id];
      if (recheck && !now.pending && !now.settled) start_check(now);
    } catch (const Error& e) {
      bool changed = r.problem != e.code;
      r.problem = e.code;
      r.problem_text = e.what();
      if (changed) log::warn("torrent", r.name + ": " + e.what());
    }
  }

  void start_check(Record& r) {
    bool paused = bool(r.h.flags() & lt::torrent_flags::paused) && !(r.h.flags() & lt::torrent_flags::auto_managed);
    r.pause_after_check = paused || r.user_paused;
    r.verified = 0;
    r.h.clear_error();
    r.h.force_recheck();
    if (r.pause_after_check) {  // libtorrent checks only running torrents
      r.h.set_flags(lt::torrent_flags::stop_when_ready);
      r.h.resume();
    }
  }

  void on_alert(lt::alert* a) {
    auto rec = [&](const lt::torrent_handle& h) -> Record* {
      auto it = by_handle.find(h);
      return it == by_handle.end() ? nullptr : &recs[it->second];
    };
    if (auto* s = lt::alert_cast<lt::save_resume_data_alert>(a)) {
      saves_pending--;
      if (Record* r = rec(s->handle)) {
        auto buf = lt::write_resume_data_buf(s->params);
        try { write_file_atomic(resume_path(r->id), {buf.data(), buf.size()}); }
        catch (const std::exception& e) { log::error("torrent", std::string("cannot save progress: ") + e.what()); }
      }
    } else if (auto* f = lt::alert_cast<lt::save_resume_data_failed_alert>(a)) {
      saves_pending--;
      if (f->error != lt::errors::resume_data_not_modified) log::warn("torrent", "progress not saved: " + f->error.message());
    } else if (auto* m = lt::alert_cast<lt::metadata_received_alert>(a)) {
      Record* r = rec(m->handle);
      auto ti = m->handle.torrent_file();
      if (!r || !ti) return;
      r->name = safe_text(ti->name());
      if (r->pending) halt(*r);
      try { check_layout(*ti); } catch (const Error& e) { set_problem(*r, e.code, ""); }
      log::info("torrent", "metadata received for " + r->name);
      try_save_meta(*r);
      request_save(*r, true);
    } else if (auto* d = lt::alert_cast<lt::torrent_finished_alert>(a)) {
      Record* r = rec(d->handle);
      if (!r || r->pending || d->handle.status(lt::status_flags_t{}).total_wanted == 0) return;
      if (!r->settled) {
        r->settled = true;
        log::info("torrent", "completed " + r->name);
        platform::notify(std::string(PT_NAME ": ") + r->name);
      }
      try_save_meta(*r);
      request_save(*r, true);
    } else if (auto* f = lt::alert_cast<lt::file_prio_alert>(a)) {
      // the file selection is applied in the background; what was saved before lacks it
      if (Record* r = rec(f->handle); r && !r->pending) {
        if (r->start_by) run(*r);
        request_save(*r, true);
      }
    } else if (auto* c = lt::alert_cast<lt::torrent_checked_alert>(a)) {
      Record* r = rec(c->handle);
      if (!r || r->pending) return;
      auto st = c->handle.status(lt::status_flags_t{});
      bool complete = st.total_wanted > 0 && st.total_wanted_done == st.total_wanted;
      r->verified = complete ? now_unix() : 0;
      r->settled = complete;
      if (r->pause_after_check) { r->pause_after_check = false; halt(*r); }
      log::info("torrent", "checked " + r->name + (complete ? ": all selected files are intact" : ": incomplete"));
      try_save_meta(*r);
      request_save(*r, true);
    } else if (auto* fe = lt::alert_cast<lt::file_error_alert>(a)) {
      if (Record* r = rec(fe->handle)) {
        bool full = fe->error == boost::system::errc::no_space_on_device;
        set_problem(*r, full ? "disk_full" : "file_error", fe->error.message());
      }
    } else if (auto* te = lt::alert_cast<lt::torrent_error_alert>(a)) {
      if (Record* r = rec(te->handle)) if (r->problem.empty()) set_problem(*r, "file_error", te->error.message());
    } else if (auto* le = lt::alert_cast<lt::listen_failed_alert>(a)) {
      listen_error = le->error.message();
      log::warn("torrent", "cannot listen: " + le->message());
    } else if (auto* ls = lt::alert_cast<lt::listen_succeeded_alert>(a)) {
      if (ls->socket_type == lt::socket_type_t::tcp) log::info("torrent", a->message());
      listening = true;
      listen_error.clear();
    } else if (auto* del = lt::alert_cast<lt::torrent_delete_failed_alert>(a)) {
      if (del->error) log::warn("torrent", "some files were not deleted: " + del->error.message());
    } else if (lt::alert_cast<lt::fastresume_rejected_alert>(a)) {
      log::warn("torrent", a->message());
    }
  }

  void tick() {
    int64_t now = now_mono_ms();
    bool check_space = now - last_space > 2000;
    if (check_space) last_space = now;
    bool downloading = false;
    std::vector<std::string> reconnect;
    for (auto& [id, r] : recs) {
      if (!r.h.is_valid()) { if (check_space) reconnect.push_back(id); continue; }
      r.st = r.h.status(lt::torrent_handle::query_name);
      r.have_status = true;
      if (r.pending) continue;
      if (r.start_by && now > r.start_by) run(r);
      bool stopped = bool(r.st.flags & lt::torrent_flags::paused) && !(r.st.flags & lt::torrent_flags::auto_managed);
      bool loading = !stopped && r.st.state == lt::torrent_status::downloading;
      downloading = downloading || loading;
      if (!stopped && check_space) {
        try {
          uint64_t reserve = uint64_t(cfg.reserve_mb) << 20;
          uint64_t avail = free_space(Sandbox::root(r.storage).folder);
          if (loading && avail < reserve / 10 * 9) set_problem(r, "disk_full", "free space fell below the reserve");
        } catch (const Error& e) {
          // unplugged: drop it from the session so nothing is written to an empty mount point
          log::error("torrent", r.name + ": " + e.what());
          r.problem = "storage_missing";
          r.problem_text = e.what();
          by_handle.erase(r.h);
          ses->remove_torrent(r.h);
          r.h = {};
          r.have_status = false;
          continue;
        }
      }
      if (!stopped && r.st.is_finished && cfg.seed_ratio_percent > 0 && r.st.total_wanted > 0 &&
          r.st.all_time_upload * 100 >= r.st.total_wanted * int64_t(cfg.seed_ratio_percent) && r.st.state != lt::torrent_status::checking_files) {
        r.user_paused = true;
        halt(r);
        try_save_meta(r);
        log::info("torrent", "seed ratio reached for " + r.name);
      }
    }
    for (auto& id : reconnect) {
      bool present = false;
      for (auto& s : platform::storage_roots()) present = present || s.id == recs[id].storage;
      if (present && recs[id].problem == "storage_missing") connect(id, !recs[id].settled);
    }
    if (now - last_save > 60000) {
      last_save = now;
      for (auto& [id, r] : recs) request_save(r);
    }
    if (downloading && now - last_awake > 60000) { last_awake = now; platform::keep_awake(); }
    if (now - last_mem > 15000) { last_mem = now; watch_memory(); }
  }

  void watch_memory() {
    uint64_t used = platform::memory_used(), limit = uint64_t(cfg.memory_limit_mb) << 20;
    int want = cfg.max_connections;
    if (used > limit) {
      want = std::max(10, (connection_cap ? connection_cap : cfg.max_connections) / 2);
      log::warn("torrent", "memory use " + std::to_string(used >> 20) + " MiB is above the limit, allowing " + std::to_string(want) + " connections");
    } else if (connection_cap && used > limit / 4 * 3) {
      return;  // hysteresis
    }
    int cap = want == cfg.max_connections ? 0 : want;
    if (cap == connection_cap) return;
    connection_cap = cap;
    lt::settings_pack p;
    p.set_int(lt::settings_pack::connections_limit, connection_limit(want));
    ses->apply_settings(std::move(p));
  }

  void loop() {
    platform::set_thread_name("pt-engine");
    int64_t last_tick = 0;
    while (!quit) {
      ses->wait_for_alert(std::chrono::milliseconds(250));
      std::vector<lt::alert*> alerts;
      std::lock_guard<std::mutex> l(mu);
      ses->pop_alerts(&alerts);
      for (auto* a : alerts) guarded([&] { on_alert(a); });
      if (now_mono_ms() - last_tick >= 1000) { last_tick = now_mono_ms(); guarded([&] { tick(); }); }
    }
  }
  template <class F> void guarded(F f) {
    try { f(); } catch (const std::exception& e) { log::error("torrent", std::string("internal: ") + e.what()); }
  }

  const char* state_of(const Record& r) const {
    if (!r.problem.empty()) return "error";
    if (!r.have_status) return "loading";
    bool paused = bool(r.st.flags & lt::torrent_flags::paused), managed = bool(r.st.flags & lt::torrent_flags::auto_managed);
    if (r.pending) return r.st.has_metadata ? "select" : "metadata";
    if (r.start_by) return "queued";
    if (r.st.state == lt::torrent_status::checking_files || r.st.state == lt::torrent_status::checking_resume_data) return paused && managed ? "queued" : "checking";
    // right after the start the file selection is not applied yet: nothing wanted, nothing finished
    if (r.st.is_finished && r.st.total_wanted > 0) return paused || session_paused ? "completed" : "seeding";
    if (paused && !managed) return "paused";
    if (session_paused) return "paused";
    return paused ? "queued" : "downloading";
  }

  json summary(const Record& r) const {
    auto& s = r.st;
    int64_t left = s.total_wanted - s.total_wanted_done;
    // libtorrent's rates are moving averages that fade for half a minute after the last peer is gone
    bool live = s.num_peers > 0 && !(s.flags & lt::torrent_flags::paused);
    int down = live ? s.download_payload_rate : 0, up = live ? s.upload_payload_rate : 0;
    json eta = nullptr;
    if (down > 0 && left > 0) eta = left / down;
    return {{"id", r.id}, {"name", r.name}, {"state", state_of(r)}, {"storage", r.storage}, {"added", r.added},
            {"problem", r.problem}, {"problemText", r.problem_text}, {"verified", r.verified},
            {"progress", s.total_wanted > 0 ? double(s.total_wanted_done) / double(s.total_wanted) : 0.0},
            {"checkProgress", s.progress_ppm / 1e6},
            {"done", s.total_wanted_done}, {"wanted", s.total_wanted}, {"size", s.total},
            {"downloadRate", down}, {"uploadRate", up}, {"uploaded", s.all_time_upload}, {"eta", eta},
            {"seeds", s.num_seeds}, {"peers", std::max(0, s.num_peers - s.num_seeds)},
            {"swarmSeeds", s.num_complete}, {"swarmPeers", s.num_incomplete},
            {"queue", int(s.queue_position)}, {"failedBytes", s.total_failed_bytes}, {"careful", r.careful}};
  }
};

Engine::Engine(Options opt, Settings settings) : p_(new Impl) {
  p_->opt = std::move(opt);
  p_->cfg = std::move(settings);
}
Engine::~Engine() { stop(); }

void Engine::start() {
  auto& p = *p_;
  make_dirs(p.dir(), 0700);
  lt::session_params params;
  try {
    auto buf = read_file(p.opt.state_dir + "/session.state", 4 << 20);
    params = lt::read_session_params(buf, lt::session_handle::save_dht_state);
  } catch (const std::exception&) {}
  params.settings = make_settings(p.cfg);
  if (p.cfg.disk_backend == "posix") params.disk_io_constructor = lt::posix_disk_io_constructor;
  else params.disk_io_constructor = lt::pread_disk_io_constructor;
  p.ses.reset(new lt::session(std::move(params)));
  lt::ip_filter all;  // libtorrent exempts local addresses from the limits by default
  all.add_rule(lt::make_address_v4("0.0.0.0"), lt::make_address_v4("255.255.255.255"), 1u << static_cast<std::uint32_t>(lt::session::global_peer_class_id));
  p.ses->set_peer_class_filter(all);
  if (p.opt.start_paused) { p.ses->pause(); p.session_paused = true; }
  {
    std::lock_guard<std::mutex> l(p.mu);
    p.load_all();
  }
  p.last_save = now_mono_ms();
  p.worker = std::thread([&p] { p.loop(); });
  log::info("torrent", "engine started, libtorrent " + std::to_string(LIBTORRENT_VERSION_MAJOR) + "." + std::to_string(LIBTORRENT_VERSION_MINOR) + "." + std::to_string(LIBTORRENT_VERSION_TINY) + ", disk backend " + p.cfg.disk_backend + ", up to " + std::to_string(connection_limit(p.cfg.max_connections)) + " connections");
}

void Engine::stop() {
  auto& p = *p_;
  if (!p.ses) return;
  p.quit = true;
  if (p.worker.joinable()) p.worker.join();
  std::lock_guard<std::mutex> l(p.mu);
  p.ses->pause();
  for (auto& [id, r] : p.recs) p.guarded([&, rec = &r] { p.request_save(*rec, true); });
  int64_t deadline = now_mono_ms() + 10000;
  while (p.saves_pending > 0 && now_mono_ms() < deadline) {
    p.ses->wait_for_alert(std::chrono::milliseconds(200));
    std::vector<lt::alert*> alerts;
    p.ses->pop_alerts(&alerts);
    for (auto* a : alerts) p.guarded([&] { p.on_alert(a); });
  }
  if (p.saves_pending > 0) log::warn("torrent", "stopped before all progress was saved");
  p.guarded([&] {
    auto buf = lt::write_session_params_buf(p.ses->session_state(lt::session_handle::save_dht_state), lt::session_handle::save_dht_state);
    write_file_atomic(p.opt.state_dir + "/session.state", {buf.data(), buf.size()});
  });
  for (auto& [id, r] : p.recs) r.h = {};
  p.by_handle.clear();
  gap_guard::abort_fills(true);
  p.ses.reset();  // joins libtorrent's threads
  log::info("torrent", "engine stopped");
}

std::string Engine::add_magnet(const std::string& raw) {
  std::string uri = trim(raw);
  if (uri.size() > 16384 || lower(uri.substr(0, 8)) != "magnet:?") throw Error(400, "bad_magnet", "this is not a magnet link");
  lt::error_code ec;
  auto atp = lt::parse_magnet_uri(uri, ec);
  if (ec || (!atp.info_hashes.has_v1() && !atp.info_hashes.has_v2())) throw Error(400, "bad_magnet", "the magnet link is damaged" + (ec ? ": " + ec.message() : ""));
  std::lock_guard<std::mutex> l(p_->mu);
  auto peers = atp.peers;
  std::string id = p_->add_new(std::move(atp));
  // libtorrent forgets the peers named in the link after one disconnect, which the pause for
  // choosing files would cause; announcing them as ordinary peers keeps them
  auto& h = p_->live(id).h;
  for (size_t i = 0; i < peers.size() && i < 50; i++) h.connect_peer(peers[i], lt::peer_info::tracker);
  return id;
}

std::string Engine::add_file(const std::string& data) {
  if (data.empty() || data.size() > kMaxTorrentFile) throw Error(400, "bad_torrent", "the .torrent file is empty or too large");
  lt::add_torrent_params atp;
  try {
    lt::load_torrent_limits limits;
    limits.max_buffer_size = int(kMaxTorrentFile);
    limits.max_directory_depth = 32;
    atp = lt::load_torrent_buffer(data, limits);
  } catch (const std::exception& e) {
    throw Error(400, "bad_torrent", std::string("the .torrent file is damaged: ") + e.what());
  }
  if (!atp.ti || atp.ti->layout().num_files() == 0) throw Error(400, "bad_torrent", "the .torrent file has no content");
  check_layout(*atp.ti);
  std::lock_guard<std::mutex> l(p_->mu);
  return p_->add_new(std::move(atp));
}

void Engine::begin(const std::string& id, const std::vector<int>& pr) {
  auto& p = *p_;
  std::lock_guard<std::mutex> l(p.mu);
  Record& r = p.live(id);
  if (!r.pending) throw Error(409, "already_started", "the download has already started");
  if (!r.problem.empty()) throw Error(409, r.problem, "this torrent cannot be started");
  auto ti = r.h.torrent_file();
  if (!ti) throw Error(409, "no_metadata", "the file list has not arrived yet");
  auto files = to_priorities(pr, ti->layout().num_files());
  p.require_file_sizes(r, ti->layout(), files);
  p.require_space(r, selected_size(ti->layout(), files));
  // Never write over something that is already in the folder.
  if (exists(join_path(r.save_path, ti->name()))) {
    r.save_path = join_path(r.save_path, "torrent-" + id.substr(0, 8));
    make_dirs(r.save_path);
    r.h.move_storage(r.save_path, lt::move_flags_t::reset_save_path_unchecked);
  }
  r.h.prioritize_files(files);
  r.pending = false;
  r.user_paused = false;
  p.save_meta(r);
  // Running before the selection is applied would tell the tracker that nothing is wanted.
  r.start_by = now_mono_ms() + 5000;
  log::info("torrent", "started " + r.name);
}

void Engine::set_files(const std::string& id, const std::vector<int>& pr) {
  auto& p = *p_;
  std::lock_guard<std::mutex> l(p.mu);
  Record& r = p.live(id);
  auto ti = r.h.torrent_file();
  if (!ti || r.pending) throw Error(409, "no_metadata", "the download has not started yet");
  auto files = to_priorities(pr, ti->layout().num_files());
  auto st = r.h.status(lt::status_flags_t{});
  p.require_file_sizes(r, ti->layout(), files);
  p.require_space(r, std::max<int64_t>(0, selected_size(ti->layout(), files) - st.total_done));
  r.h.prioritize_files(files);
  r.settled = false;
  p.save_meta(r);
  p.request_save(r, true);
}

void Engine::pause(const std::string& id) {
  auto& p = *p_;
  std::lock_guard<std::mutex> l(p.mu);
  Record& r = p.live(id);
  if (r.pending) throw Error(409, "not_started", "choose the files first");
  r.user_paused = true;
  p.halt(r);
  p.save_meta(r);
  p.request_save(r, true);
}

void Engine::resume(const std::string& id) {
  auto& p = *p_;
  std::lock_guard<std::mutex> l(p.mu);
  Record& r = p.live(id);
  if (r.pending) throw Error(409, "not_started", "choose the files first");
  if (r.problem == "torrent_symlink" || r.problem == "too_many_files") throw Error(409, r.problem, "this torrent cannot be started");
  auto st = r.h.status(lt::status_flags_t{});
  p.require_space(r, std::max<int64_t>(0, st.total_wanted - st.total_wanted_done));
  r.problem.clear();
  r.problem_text.clear();
  r.user_paused = false;
  r.h.clear_error();
  p.run(r);
  p.save_meta(r);
}

void Engine::recheck(const std::string& id) {
  auto& p = *p_;
  std::lock_guard<std::mutex> l(p.mu);
  Record& r = p.live(id);
  if (r.pending) throw Error(409, "not_started", "choose the files first");
  p.start_check(r);
  p.save_meta(r);
}

void Engine::remove(const std::string& id, bool delete_files) {
  auto& p = *p_;
  std::lock_guard<std::mutex> l(p.mu);
  Record& r = p.get(id);
  if (r.h.is_valid()) {
    p.by_handle.erase(r.h);
    // pending torrents never wrote anything, so there is nothing of ours to delete
    if (delete_files && !r.pending) p.ses->remove_torrent(r.h, lt::session::delete_files | lt::session::delete_partfile);
    else p.ses->remove_torrent(r.h, lt::session::delete_partfile);
  }
  ::unlink(p.meta_path(id).c_str());
  ::unlink(p.resume_path(id).c_str());
  log::info("torrent", "removed " + r.name + (delete_files ? " with its files" : ""));
  p.recs.erase(id);
}

void Engine::move_in_queue(const std::string& id, const std::string& w) {
  std::lock_guard<std::mutex> l(p_->mu);
  auto& h = p_->live(id).h;
  if (w == "up") h.queue_position_up();
  else if (w == "down") h.queue_position_down();
  else if (w == "top") h.queue_position_top();
  else if (w == "bottom") h.queue_position_bottom();
  else throw Error(400, "bad_request", "unknown queue move");
}

void Engine::set_limits(const std::string& id, int down, int up) {
  if (down < 0 || up < 0 || down > 2000000 || up > 2000000) throw Error(400, "bad_request", "limit out of range");
  std::lock_guard<std::mutex> l(p_->mu);
  auto& h = p_->live(id).h;
  h.set_download_limit(down ? down * 1024 : -1);
  h.set_upload_limit(up ? up * 1024 : -1);
}

json Engine::torrents() const {
  std::lock_guard<std::mutex> l(p_->mu);
  json out = json::array();
  for (auto& [id, r] : p_->recs) out.push_back(p_->summary(r));
  std::sort(out.begin(), out.end(), [](const json& a, const json& b) {
    int qa = a["queue"].get<int>(), qb = b["queue"].get<int>();  // -1 when finished
    if ((qa < 0) != (qb < 0)) return qb < 0;
    if (qa != qb) return qa < qb;
    return a["added"].get<int64_t>() > b["added"].get<int64_t>();
  });
  return out;
}

json Engine::details(const std::string& id) const {
  auto& p = *p_;
  std::lock_guard<std::mutex> l(p.mu);
  Record& r = p.live(id);
  json j = p.summary(r);
  j["files"] = json::array();
  j["trackers"] = json::array();
  j["peerList"] = json::array();
  if (auto ti = r.h.torrent_file()) {
    auto& fs = ti->layout();
    std::vector<std::int64_t> prog;
    r.h.file_progress(prog, lt::torrent_handle::piece_granularity);
    auto pr = r.h.get_file_priorities();
    for (auto i : fs.file_range()) {
      size_t n = size_t(int(i));
      j["files"].push_back({{"path", safe_text(fs.file_path(i))}, {"size", fs.file_size(i)}, {"pad", fs.pad_file_at(i)},
                            {"done", n < prog.size() ? prog[n] : 0}, {"priority", r.pending ? 4 : n < pr.size() ? int(static_cast<uint8_t>(pr[n])) : 4}});
    }
    j["private"] = ti->priv();
    j["pieceLength"] = ti->piece_length();
  }
  for (auto& t : r.h.trackers()) {
    std::string msg;
    bool ok = false;
    for (auto& e : t.endpoints) for (auto& ih : e.info_hashes) {
      if (ih.last_error) msg = ih.last_error.message();
      ok = ok || (ih.fails == 0 && ih.start_sent);
    }
    j["trackers"].push_back({{"host", safe_text(url_host(t.url))}, {"ok", ok}, {"message", ok ? "" : safe_text(msg)}});
  }
  std::vector<lt::peer_info> peers;
  r.h.get_peer_info(peers);
  for (auto& q : peers) {
    if (j["peerList"].size() >= 50) break;
    if (q.flags & (lt::peer_info::connecting | lt::peer_info::handshake)) continue;
    j["peerList"].push_back({{"client", safe_text(q.client)}, {"progress", q.progress}, {"downloadRate", q.payload_down_speed}, {"uploadRate", q.payload_up_speed}});
  }
  j["savePath"] = r.save_path;
  return j;
}

json Engine::totals() const {
  auto& p = *p_;
  std::lock_guard<std::mutex> l(p.mu);
  int64_t down = 0, up = 0;
  int peers = 0, active = 0;
  for (auto& [id, r] : p.recs) {
    down += r.st.download_payload_rate;
    up += r.st.upload_payload_rate;
    peers += r.st.num_peers;
    active += std::string(p.state_of(r)) == "downloading";
  }
  bool ok = p.ses != nullptr;
  return {{"downloadRate", down}, {"uploadRate", up}, {"connections", peers}, {"active", active}, {"count", p.recs.size()},
          {"running", ok}, {"paused", p.session_paused}, {"listening", ok && p.listening}, {"listenError", p.listen_error},
          {"port", ok ? int(p.ses->listen_port()) : 0}, {"dht", ok && p.ses->is_dht_running()}, {"library", std::string("libtorrent ") + lt::version()},
          {"connectionCap", p.connection_cap}};
}

void Engine::apply(const Settings& s) {
  auto& p = *p_;
  std::lock_guard<std::mutex> l(p.mu);
  p.cfg = s;
  p.connection_cap = 0;
  p.ses->apply_settings(make_settings(s));
  for (auto& [id, r] : p.recs) if (r.h.is_valid()) p.apply_flags(r.h);
}

void Engine::set_session_paused(bool v) {
  std::lock_guard<std::mutex> l(p_->mu);
  if (v) p_->ses->pause(); else p_->ses->resume();
  p_->session_paused = v;
}

void Engine::reopen_network() {
  std::lock_guard<std::mutex> l(p_->mu);
  if (p_->ses) p_->ses->reopen_network_sockets();
}

Engine::PathInfo Engine::path_info(const std::string& path) const {
  auto& p = *p_;
  std::lock_guard<std::mutex> l(p.mu);
  PathInfo out;
  auto inside = [](const std::string& a, const std::string& b) {  // a == b or a below b
    return a == b || (a.size() > b.size() && a.compare(0, b.size(), b) == 0 && a[b.size()] == '/');
  };
  for (auto& [id, r] : p.recs) {
    if (r.pending) continue;
    std::string top = join_path(r.save_path, r.name);
    if (!inside(path, top) && !inside(top, path)) continue;
    out.managed = true;
    out.id = id;
    bool running = r.h.is_valid() && !((r.st.flags & lt::torrent_flags::paused) && !(r.st.flags & lt::torrent_flags::auto_managed));
    out.busy = out.busy || running;
    out.complete = false;
    if (!r.have_status) return out;
    if (r.st.is_finished && r.st.total_wanted > 0 && r.st.state != lt::torrent_status::checking_files && r.st.total_wanted_done == r.st.total_wanted) {
      out.complete = true;
      // a file that was deselected exists only partially, if at all
      if (auto ti = r.h.is_valid() ? r.h.torrent_file() : nullptr) {
        auto& fs = ti->layout();
        auto pr = r.h.get_file_priorities();
        for (auto i : fs.file_range()) {
          size_t n = size_t(int(i));
          if (n < pr.size() && pr[n] == lt::dont_download && !fs.pad_file_at(i) && inside(fs.file_path(i, r.save_path), path)) out.complete = false;
        }
      }
    }
    return out;
  }
  return out;
}

}  // namespace pt
