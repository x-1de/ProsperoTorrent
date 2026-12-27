#include "config/config.hpp"

#include <unistd.h>

#include <cstdio>

#include "diagnostics/log.hpp"
#include "storage/sandbox.hpp"

namespace pt {

// 2: maxConnections 80 -> 200. The file holds every setting, also untouched ones.
static const int kDefaultsVersion = 2;

json to_json(const Settings& s) {
  return {{"webPort", s.web_port}, {"lanAccess", s.lan_access}, {"allowedHosts", s.allowed_hosts}, {"language", s.language},
          {"downloadStorage", s.download_storage}, {"downloadSubfolder", s.download_subfolder}, {"reserveMb", s.reserve_mb},
          {"torrentPort", s.torrent_port}, {"downloadLimitKib", s.download_limit_kib}, {"uploadLimitKib", s.upload_limit_kib},
          {"maxConnections", s.max_connections}, {"maxActiveDownloads", s.max_active_downloads}, {"maxActiveSeeds", s.max_active_seeds},
          {"seedRatioPercent", s.seed_ratio_percent}, {"dht", s.dht}, {"pex", s.pex}, {"lsd", s.lsd}, {"upnp", s.upnp},
          {"encryption", s.encryption}, {"diskBackend", s.disk_backend}, {"memoryLimitMb", s.memory_limit_mb},
          {"maxUnpackedGb", s.max_unpacked_gb}, {"defaultsVersion", kDefaultsVersion}};
}

namespace {
[[noreturn]] void bad(const std::string& key) {
  throw Error(400, "invalid_setting", "invalid value for " + key, {{"key", key}});
}
void number(const json& p, const char* key, int& out, int lo, int hi) {
  auto it = p.find(key);
  if (it == p.end()) return;
  if (!it->is_number_integer()) bad(key);
  auto v = it->get<int64_t>();
  if (v < lo || v > hi) bad(key);
  out = int(v);
}
void flag(const json& p, const char* key, bool& out) {
  auto it = p.find(key);
  if (it == p.end()) return;
  if (!it->is_boolean()) bad(key);
  out = it->get<bool>();
}
void choice(const json& p, const char* key, std::string& out, std::initializer_list<const char*> allowed) {
  auto it = p.find(key);
  if (it == p.end()) return;
  if (!it->is_string()) bad(key);
  for (auto a : allowed) if (it->get_ref<const std::string&>() == a) { out = a; return; }
  bad(key);
}
}  // namespace

Settings merge_settings(Settings s, const json& p) {
  if (!p.is_object()) throw Error(400, "bad_request", "settings must be an object");
  number(p, "webPort", s.web_port, 1024, 65535);
  flag(p, "lanAccess", s.lan_access);
  if (auto it = p.find("allowedHosts"); it != p.end()) {
    if (!it->is_array() || it->size() > 16) bad("allowedHosts");
    std::vector<std::string> hosts;
    for (auto& h : *it) {
      if (!h.is_string()) bad("allowedHosts");
      std::string v = lower(h.get<std::string>());
      if (v.empty() || v.size() > 253 || v.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-") != std::string::npos) bad("allowedHosts");
      hosts.push_back(v);
    }
    s.allowed_hosts = hosts;
  }
  choice(p, "language", s.language, {"auto", "en", "ru"});
  if (auto it = p.find("downloadStorage"); it != p.end()) {
    if (!it->is_string() || !Sandbox::valid_storage_id(it->get_ref<const std::string&>())) bad("downloadStorage");
    s.download_storage = it->get<std::string>();
  }
  if (auto it = p.find("downloadSubfolder"); it != p.end()) {
    if (!it->is_string()) bad("downloadSubfolder");
    try { s.download_subfolder = Sandbox::clean_relative(it->get<std::string>()); } catch (const Error&) { bad("downloadSubfolder"); }
  }
  number(p, "reserveMb", s.reserve_mb, 256, 1024 * 1024);
  number(p, "torrentPort", s.torrent_port, 1024, 65535);
  number(p, "downloadLimitKib", s.download_limit_kib, 0, 2000000);
  number(p, "uploadLimitKib", s.upload_limit_kib, 0, 2000000);
  number(p, "maxConnections", s.max_connections, 10, 400);
  number(p, "maxActiveDownloads", s.max_active_downloads, 1, 10);
  number(p, "maxActiveSeeds", s.max_active_seeds, 0, 20);
  number(p, "seedRatioPercent", s.seed_ratio_percent, 0, 100000);
  flag(p, "dht", s.dht);
  flag(p, "pex", s.pex);
  flag(p, "lsd", s.lsd);
  flag(p, "upnp", s.upnp);
  choice(p, "encryption", s.encryption, {"enabled", "forced", "disabled"});
  choice(p, "diskBackend", s.disk_backend, {"pread", "posix"});
  number(p, "memoryLimitMb", s.memory_limit_mb, 128, 4096);
  number(p, "maxUnpackedGb", s.max_unpacked_gb, 1, 200);
  if (s.web_port == s.torrent_port) bad("torrentPort");
  return s;
}

Config::Config(std::string path) : path_(std::move(path)) {}

void Config::load() {
  std::lock_guard<std::mutex> l(mu_);
  if (!exists(path_)) return;
  try {
    json j = json::parse(read_file(path_, 256 * 1024));
    if (j.is_object() && !j.contains("defaultsVersion") && j.contains("maxConnections") && j["maxConnections"] == 80) j.erase("maxConnections");
    s_ = merge_settings(Settings{}, j);
  } catch (const std::exception& e) {
    log::error("config", std::string("settings are unreadable, using defaults: ") + e.what());
    ::rename(path_.c_str(), (path_ + ".bad").c_str());
    s_ = Settings{};
  }
}

Settings Config::get() const { std::lock_guard<std::mutex> l(mu_); return s_; }

Settings Config::update(const json& patch) {
  std::lock_guard<std::mutex> l(mu_);
  Settings next = merge_settings(s_, patch);
  write_file_atomic(path_, to_json(next).dump(2));
  s_ = next;
  return next;
}

}  // namespace pt
