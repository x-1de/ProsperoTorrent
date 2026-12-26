#include "installer/installer.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <memory>
#include <set>

#include "diagnostics/log.hpp"
#include "platform/platform.hpp"
#include "storage/sandbox.hpp"

namespace pt {
namespace {

constexpr uint64_t kMaxIcon = 4 << 20, kMaxElf = 256 << 20;

struct FileRef { std::string path; uint64_t size; uint32_t index; };

// A folder read the same way as an archive, with the same refusals.
void walk(const std::string& base, const std::string& rel, std::vector<FileRef>& out, uint64_t& total, const ZipLimits& lim, int depth = 0) {
  if (depth > 32) throw Error(422, "too_deep", "the folder is nested too deeply");
  DIR* d = ::opendir(join_path(base, rel).c_str());
  if (!d) throw Error(500, "io_error", std::string("opendir: ") + std::strerror(errno));
  std::vector<std::string> names;
  while (dirent* e = ::readdir(d)) { std::string n = e->d_name; if (n != "." && n != "..") names.push_back(n); }
  ::closedir(d);
  std::sort(names.begin(), names.end());
  for (auto& n : names) {
    if (!Sandbox::valid_component(n)) throw Error(422, "bad_path", "a file name is not allowed");
    std::string r = join_path(rel, n);
    struct stat st;
    if (::lstat(join_path(base, r).c_str(), &st) != 0) throw Error(500, "io_error", "stat failed");
    if (S_ISDIR(st.st_mode)) { walk(base, r, out, total, lim, depth + 1); continue; }
    if (!S_ISREG(st.st_mode)) throw Error(422, "zip_link", "the folder contains a link or a special file");
    total += uint64_t(st.st_size);
    if (total > lim.max_total) throw Error(422, "zip_too_big", "the size is above the limit");
    if (out.size() >= lim.max_entries) throw Error(422, "zip_too_many", "too many files");
    out.push_back({r, uint64_t(st.st_size), 0});
  }
}

std::string ext_of(const std::string& p) {
  std::string b = lower(base_name(p));
  auto i = b.rfind('.');
  return i == std::string::npos ? "" : b.substr(i + 1);
}

struct Layout { std::string kind, prefix, name; };  // websrv, payload, title, package, files

// Decides what a set of files is. `prefix` is the folder that holds the app.
Layout classify(const std::vector<FileRef>& files) {
  std::string elf;
  int elfs = 0;
  for (auto& f : files) {
    std::string b = lower(base_name(f.path)), e = ext_of(f.path);
    if (b == "eboot.bin" || b == "param.sfo") return {"title", "", ""};
    if (e == "pkg" || e == "ffpkg" || e == "ffpfs" || e == "ffpfsc" || e == "exfat") return {"package", "", ""};
  }
  for (auto& f : files) {
    auto parts = split(f.path, '/');
    if (parts.size() <= 2 && (parts.back() == "eboot.elf" || parts.back() == "homebrew.js")) {
      std::string p = parts.size() == 2 ? parts[0] : "";
      return {"websrv", p, p};
    }
    if (ext_of(f.path) == "elf") { elfs++; elf = f.path; }
  }
  if (elfs == 1) return {"payload", "", base_name(elf)};
  return {"files", "", ""};
}

void copy_file(const std::string& from, const std::string& to, const std::function<bool(size_t)>& progress) {
  int in = ::open(from.c_str(), O_RDONLY | O_NOFOLLOW);
  if (in < 0) throw Error(500, "io_error", std::string("open: ") + std::strerror(errno));
  int out = ::open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
  if (out < 0) { int e = errno; ::close(in); throw Error(500, "io_error", std::string("create: ") + std::strerror(e)); }
  std::vector<char> buf(1 << 20);
  int err = 0;
  bool stop = false;
  for (;;) {
    ssize_t n = ::read(in, buf.data(), buf.size());
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) err = errno;
    if (n <= 0) break;
    for (ssize_t off = 0; off < n && !err;) {
      ssize_t w = ::write(out, buf.data() + off, size_t(n - off));
      if (w < 0 && errno != EINTR) err = errno;
      if (w > 0) off += w;
    }
    if (err || (stop = !progress(size_t(n)))) break;
  }
  ::fsync(out);
  ::close(in);
  ::close(out);
  if (stop) throw Error(409, "cancelled", "cancelled");
  if (err) throw Error(err == ENOSPC ? 507 : 500, err == ENOSPC ? "disk_full" : "io_error", std::strerror(err));
}

void set_modes(const std::string& path) {
  struct stat st;
  if (::lstat(path.c_str(), &st) != 0) return;
  if (S_ISDIR(st.st_mode)) {
    ::chmod(path.c_str(), 0755);
    if (DIR* d = ::opendir(path.c_str())) {
      while (dirent* e = ::readdir(d)) { std::string n = e->d_name; if (n != "." && n != "..") set_modes(join_path(path, n)); }
      ::closedir(d);
    }
  } else {
    ::chmod(path.c_str(), ext_of(path) == "elf" ? 0755 : 0644);
  }
}
// After an update: moves files the user added to the old version (saves, ROMs) over.
void keep_user_files(const std::string& old_dir, const std::string& new_dir, const json& ours) {
  std::set<std::string> known;
  for (auto& f : ours) known.insert(f.get<std::string>());
  std::vector<FileRef> files;
  uint64_t size = 0;
  ZipLimits any;
  any.max_total = UINT64_MAX;
  any.max_entries = UINT32_MAX;
  walk(old_dir, "", files, size, any);
  for (auto& f : files) {
    std::string to = join_path(new_dir, f.path);
    if (known.count(f.path) || exists(to)) continue;
    make_dirs(dir_name(to));
    if (::rename(join_path(old_dir, f.path).c_str(), to.c_str()) != 0) throw Error(500, "io_error", std::string("keeping user files: ") + std::strerror(errno));
  }
}
}  // namespace

Installer::Installer(std::string state, std::string homebrew, const Config& cfg)
    : state_(std::move(state)), staging_(state_ + "/staging"), homebrew_(std::move(homebrew)), cfg_(cfg) {
  try {
    recover();
    remove_tree(staging_);
  } catch (const std::exception& e) {  // the backup stays; the next start or install tries again
    log::error("installer", std::string("an interrupted update could not be completed: ") + e.what());
  }
}

// Completes or reverts a replacement that was cut off. The marker holds the old file
// list and the new registry entry, so it works from any point of do_install().
void Installer::recover() {
  const std::string file = state_ + "/replace.json", backup = staging_ + "/backup";
  if (!exists(file)) return;
  json marker = json::parse(read_file(file, 64 << 20), nullptr, false);
  std::string name = marker.is_object() ? marker.value("name", "") : "";
  if (valid_name(name) && marker.contains("old") && marker.contains("entry") && exists(backup)) {
    std::string target = join_path(homebrew_, name);
    if (!exists(target)) {
      if (::rename(backup.c_str(), target.c_str()) != 0) throw Error(500, "io_error", std::string("rename: ") + std::strerror(errno));
      log::warn("installer", "restored " + name + " after an interrupted update");
    } else {
      keep_user_files(backup, target, marker["old"]);
      json reg = load_registry();
      reg[name] = marker["entry"];
      write_file_atomic(state_ + "/installed.json", reg.dump(1));
      log::warn("installer", "completed an interrupted update of " + name);
    }
  }
  ::unlink(file.c_str());
}

Installer::~Installer() { cancel_ = true; if (worker_.joinable()) worker_.join(); }

bool Installer::valid_name(const std::string& n) {
  if (n.empty() || n.size() > 64 || n[0] == '.' || n[0] == ' ' || n.back() == ' ' || n.back() == '.') return false;
  for (unsigned char c : n) if (!std::isalnum(c) && !std::strchr(" ._-+()", c)) return false;
  // PPSA12345-style folders are title IDs; other tools would try to register them
  bool title = n.size() == 9;
  for (size_t i = 0; title && i < 9; i++) title = i < 4 ? (n[i] >= 'A' && n[i] <= 'Z') : (n[i] >= '0' && n[i] <= '9');
  return !title;
}

bool Installer::step(uint64_t done, uint64_t total) {
  std::lock_guard<std::mutex> l(mu_);
  job_["progress"] = total ? std::min(1.0, double(done) / double(total)) : 0.0;
  return !cancel_;
}

void Installer::start_job(const std::string& kind, std::function<void()> fn) {
  // mu_ is held by the caller
  if (!job_.is_null()) throw Error(409, "busy", "another operation is running");
  if (worker_.joinable()) worker_.join();
  cancel_ = false;
  job_ = {{"kind", kind}, {"progress", 0.0}, {"step", "start"}};
  result_ = nullptr;
  worker_ = std::thread([this, kind, fn] {
    platform::set_thread_name("pt-installer");
    json res;
    try {
      fn();
      res = {{"kind", kind}, {"ok", true}};
    } catch (const Error& e) {
      log::error("installer", kind + " failed: " + e.what());
      res = {{"kind", kind}, {"ok", false}, {"error", e.code}, {"message", e.what()}, {"details", e.details}};
    } catch (const std::exception& e) {
      log::error("installer", kind + " failed: " + e.what());
      res = {{"kind", kind}, {"ok", false}, {"error", "internal"}, {"message", e.what()}};
    }
    std::lock_guard<std::mutex> l(mu_);
    result_ = res;
    job_ = nullptr;
  });
}

void Installer::inspect(const std::string& path, const std::string& torrent, const json& origin) {
  std::lock_guard<std::mutex> l(mu_);
  start_job("inspect", [=] { do_inspect(path, torrent, origin); });
  inspection_ = nullptr;
  icon_.clear();
}

void Installer::cancel() { cancel_ = true; }

json Installer::status() const {
  std::lock_guard<std::mutex> l(mu_);
  return {{"job", job_}, {"inspection", inspection_}, {"result", result_}, {"homebrewDir", homebrew_}};
}
std::string Installer::icon() const { std::lock_guard<std::mutex> l(mu_); return icon_; }

void Installer::do_inspect(const std::string& path, const std::string& torrent, const json& origin) {
  ZipLimits lim;
  lim.max_total = uint64_t(cfg_.get().max_unpacked_gb) << 30;
  struct stat st;
  if (::lstat(path.c_str(), &st) != 0) throw Error(404, "not_found", "no such file");
  bool is_dir = S_ISDIR(st.st_mode);
  auto set_step = [&](const char* s) { std::lock_guard<std::mutex> l(mu_); job_["step"] = s; job_["progress"] = 0.0; };

  std::vector<FileRef> files;
  uint64_t total = 0;
  std::unique_ptr<ZipReader> zip;
  std::string sha, ext = ext_of(path);
  if (is_dir) {
    walk(path, "", files, total, lim);
  } else {
    char magic[4] = {};
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW);
    if (fd >= 0) { (void)!::read(fd, magic, 4); ::close(fd); }
    if (ext == "zip" || std::memcmp(magic, "PK\3\4", 4) == 0) {
      zip.reset(new ZipReader(path, lim));
      total = zip->total_size();
      for (auto& e : zip->entries()) if (!e.dir) files.push_back({e.path, e.size, e.index});
    } else {
      total = uint64_t(st.st_size);
      files.push_back({base_name(path), total, 0});
    }
  }
  Layout lay = classify(files);

  set_step("hash");
  if (!is_dir) {
    sha = sha256_file(path, [&](uint64_t n) { return step(n, uint64_t(st.st_size)); });
  } else {  // digest of the sorted "<sha256>  <path>" list
    Sha256 all;
    uint64_t done = 0;
    for (auto& f : files) {
      std::string line = sha256_file(join_path(path, f.path), [&](uint64_t n) { return step(done + n, total); }) + "  " + f.path + "\n";
      done += f.size;
      all.update(line.data(), line.size());
    }
    auto h = all.finish();
    sha = hex(h.data(), h.size());
  }
  if (zip) {
    set_step("crc");
    zip->verify([&](uint64_t n) { return step(n, total); });
  }

  set_step("analyze");
  auto load = [&](const std::string& rel, uint64_t max) -> std::string {
    if (zip) { auto* e = zip->find(rel); return e && e->size <= max ? zip->read(*e, max) : ""; }
    try { return read_file(is_dir ? join_path(path, rel) : path, max); } catch (const Error&) { return ""; }
  };
  json elfs = json::array(), warnings = json::array();
  bool compatible = true, script = false, icon_found = false;
  std::string icon;
  if (lay.kind == "websrv" || lay.kind == "payload") {
    for (auto& f : files) {
      if (ext_of(f.path) != "elf" || (!lay.prefix.empty() && f.path.compare(0, lay.prefix.size() + 1, lay.prefix + "/") != 0)) continue;
      if (elfs.size() >= 16) break;
      ElfInfo info;
      if (f.size > kMaxElf) info.reason = "too_large"; else info = inspect_elf(load(f.path, kMaxElf));
      compatible = compatible && info.compatible;
      elfs.push_back({{"path", f.path}, {"size", f.size}, {"compatible", info.compatible}, {"reason", info.reason}, {"needed", info.needed}});
    }
    if (elfs.empty()) compatible = false;
  }
  if (lay.kind == "websrv") {
    for (auto& f : files) {
      if (f.path == join_path(lay.prefix, "homebrew.js")) script = true;
      if (f.path == join_path(lay.prefix, "sce_sys/icon0.png")) {
        icon = load(f.path, kMaxIcon);
        icon_found = icon.size() > 24 && icon.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0;
        if (!icon_found) icon.clear();
      }
    }
    if (script) warnings.push_back("runs_script");
    if (!icon_found) warnings.push_back("no_icon");
  }
  std::string name = lay.name;
  if (lay.kind == "websrv" && name.empty()) {
    name = base_name(path);
    if (!is_dir && ends_with(lower(name), ".zip")) name = name.substr(0, name.size() - 4);
  }
  std::string clean;
  for (char c : name) clean += valid_name(std::string("a") + c + "a") ? c : '_';
  clean = clean.substr(0, 64);
  while (!clean.empty() && (clean.back() == ' ' || clean.back() == '.')) clean.pop_back();
  if (!valid_name(clean)) clean = "Homebrew";

  uint64_t app_size = 0;
  size_t app_files = 0;
  for (auto& f : files) if (lay.prefix.empty() || f.path.compare(0, lay.prefix.size() + 1, lay.prefix + "/") == 0) { app_size += f.size; app_files++; }
  json reg = load_registry();
  std::string target = join_path(homebrew_, clean);
  std::string id = random_token(16);
  std::lock_guard<std::mutex> l(mu_);
  source_ = path;
  prefix_ = lay.prefix;
  source_dir_ = is_dir;
  icon_ = icon;
  inspection_ = {{"id", id}, {"kind", lay.kind}, {"installable", lay.kind == "websrv" && compatible}, {"compatible", compatible},
                 {"file", base_name(path)}, {"name", clean}, {"size", app_size}, {"files", app_files}, {"sha256", sha}, {"icon", icon_found},
                 {"elfs", elfs}, {"warnings", warnings}, {"torrent", torrent}, {"origin", origin}, {"target", target}, {"expires", now_unix() + 900},
                 {"conflict", exists(target) ? (reg.contains(clean) ? "ours" : "foreign") : "none"}};
  log::info("installer", "inspected " + base_name(path) + ": " + lay.kind + (compatible ? "" : ", not compatible"));
}

void Installer::install(const std::string& id, const std::string& name, bool replace, bool accept) {
  std::lock_guard<std::mutex> l(mu_);
  if (inspection_.is_null() || !const_time_equal(inspection_["id"].get<std::string>(), id) || inspection_["expires"].get<int64_t>() < now_unix())
    throw Error(409, "inspection_expired", "inspect the package again");
  if (!inspection_["installable"].get<bool>()) throw Error(409, "not_installable", "this content cannot be installed");
  if (!accept) throw Error(400, "confirmation_required", "the user has to confirm the installation");
  if (!valid_name(name)) throw Error(400, "bad_name", "this name is not allowed");
  json ins = inspection_;
  std::string src = source_, pre = prefix_;
  bool dir = source_dir_;
  start_job("install", [=] { do_install(ins, src, pre, dir, name, replace); });
}

void Installer::do_install(json ins, std::string src, std::string prefix, bool is_dir, std::string name, bool replace) {
  auto set_step = [&](const char* s) { std::lock_guard<std::mutex> l(mu_); job_["step"] = s; job_["progress"] = 0.0; };
  Settings cfg = cfg_.get();
  ZipLimits lim;
  lim.max_total = uint64_t(cfg.max_unpacked_gb) << 30;
  std::string target = join_path(homebrew_, name);
  json reg = load_registry();
  if (exists(target)) {
    if (!reg.contains(name)) throw Error(409, "exists_foreign", "a homebrew with this name exists and was not installed by this app");
    if (!replace) throw Error(409, "exists", "this homebrew is already installed");
  }
  uint64_t need = ins["size"].get<uint64_t>(), avail = free_space(state_), reserve = uint64_t(cfg.reserve_mb) << 20;
  if (avail < reserve || avail - reserve < need) throw Error(409, "not_enough_space", "not enough free space", {{"needed", need}, {"available", avail > reserve ? avail - reserve : 0}});

  std::string fresh = staging_ + "/new", backup = staging_ + "/backup";
  recover();
  remove_tree(staging_);
  make_dirs(fresh, 0755);
  try {
    set_step("unpack");
    uint64_t total = std::max<uint64_t>(need, 1);
    if (is_dir) {
      std::vector<FileRef> files;
      uint64_t size = 0, done = 0;
      walk(src, "", files, size, lim);
      Sha256 all;
      for (auto& f : files) {
        // hash the copy, so what is installed is exactly what was shown to the user
        bool inside = prefix.empty() || f.path.compare(0, prefix.size() + 1, prefix + "/") == 0;
        std::string check = join_path(src, f.path);
        if (inside) {
          std::string out = join_path(fresh, prefix.empty() ? f.path : f.path.substr(prefix.size() + 1));
          make_dirs(dir_name(out));
          copy_file(check, out, [&](size_t n) { return step(done += n, total); });
          check = out;
        }
        std::string line = sha256_file(check) + "  " + f.path + "\n";
        all.update(line.data(), line.size());
      }
      auto h = all.finish();
      if (hex(h.data(), h.size()) != ins["sha256"].get<std::string>()) throw Error(409, "changed", "the files changed after the inspection");
    } else {
      {
        ZipReader zip(src, lim);
        zip.extract(prefix, fresh, [&](uint64_t n) { return step(n, total); });
      }
      set_step("hash");
      if (sha256_file(src, [&](uint64_t) { return !cancel_; }) != ins["sha256"].get<std::string>()) throw Error(409, "changed", "the file changed after the inspection");
    }
    set_modes(fresh);
    std::vector<FileRef> placed;
    uint64_t size = 0;
    walk(fresh, "", placed, size, lim);
    json list = json::array();
    for (auto& f : placed) list.push_back(f.path);

    set_step("commit");
    if (cancel_) throw Error(409, "cancelled", "cancelled");
    make_dirs(homebrew_);
    struct stat hs;
    if (::lstat(homebrew_.c_str(), &hs) != 0 || !S_ISDIR(hs.st_mode)) throw Error(500, "io_error", "the homebrew folder is not a real folder");
    bool had = exists(target);
    json entry = {{"files", list}, {"sha256", ins["sha256"]}, {"source", ins["file"]}, {"size", size}, {"installed", now_unix()}};
    if (had) {
      write_file_atomic(state_ + "/replace.json", json({{"name", name}, {"old", reg[name]["files"]}, {"entry", entry}}).dump());
      if (::rename(target.c_str(), backup.c_str()) != 0) throw Error(500, "io_error", std::string("rename: ") + std::strerror(errno));
    }
    if (::rename(fresh.c_str(), target.c_str()) != 0) {
      int e = errno;
      if (had) ::rename(backup.c_str(), target.c_str());
      throw Error(500, "io_error", std::string("rename: ") + std::strerror(e));
    }
    if (had) keep_user_files(backup, target, reg[name]["files"]);
    fsync_dir(homebrew_);
    reg[name] = entry;
    write_file_atomic(state_ + "/installed.json", reg.dump(1));
    ::unlink((state_ + "/replace.json").c_str());
  } catch (...) {
    try { remove_tree(fresh); } catch (const std::exception&) {}
    ::rmdir(staging_.c_str());  // stays when it still holds a backup
    throw;
  }
  try { remove_tree(staging_); } catch (const std::exception& e) { log::warn("installer", e.what()); }
  log::info("installer", "installed " + name);
  std::lock_guard<std::mutex> l(mu_);
  inspection_["installedAs"] = name;
  inspection_["installable"] = false;
}

json Installer::load_registry() const {
  try {
    json j = json::parse(read_file(state_ + "/installed.json", 32 << 20));
    if (j.is_object()) return j;
  } catch (const std::exception&) {}
  return json::object();
}

json Installer::installed() const {
  json out = json::array();
  const json reg = load_registry();  // must outlive the loop
  for (auto& [name, e] : reg.items())
    out.push_back({{"name", name}, {"present", exists(join_path(homebrew_, name))}, {"size", e.value("size", 0ull)}, {"sha256", e.value("sha256", "")}, {"source", e.value("source", "")}, {"installed", e.value("installed", int64_t(0))}});
  return out;
}

json Installer::uninstall(const std::string& name) {
  std::lock_guard<std::mutex> l(mu_);
  if (!job_.is_null()) throw Error(409, "busy", "another operation is running");
  json reg = load_registry();
  if (!valid_name(name) || !reg.contains(name)) throw Error(404, "not_installed", "this homebrew was not installed by this app");
  std::string dir = join_path(homebrew_, name);
  struct stat st;
  if (::lstat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
    // only the files we placed; saves, ROMs and settings added later stay
    std::vector<std::string> dirs;
    for (auto& f : reg[name]["files"]) {
      std::string rel = Sandbox::clean_relative(f.get<std::string>()), full = join_path(dir, rel);
      ::unlink(full.c_str());
      for (std::string d = dir_name(rel); d != "." && d != "/"; d = dir_name(d)) dirs.push_back(d);
    }
    std::sort(dirs.begin(), dirs.end(), [](auto& a, auto& b) { return a.size() > b.size(); });
    for (auto& d : dirs) ::rmdir(join_path(dir, d).c_str());
    ::rmdir(dir.c_str());
  }
  reg.erase(name);
  write_file_atomic(state_ + "/installed.json", reg.dump(1));
  bool left = exists(dir);
  log::info("installer", "removed " + name + (left ? ", user files were kept" : ""));
  return {{"keptUserFiles", left}};
}

}  // namespace pt
