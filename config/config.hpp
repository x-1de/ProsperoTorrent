#pragma once
#include <mutex>
#include <string>
#include <vector>

#include "core/util.hpp"

namespace pt {

struct Settings {
  // network interface
  int web_port = 8710;
  bool lan_access = true;                  // false: only the console itself
  std::vector<std::string> allowed_hosts;  // extra Host names, e.g. "ps5.lan"
  std::string language = "auto";           // auto, en, ru
  // storage
  std::string download_storage = "internal";
  std::string download_subfolder;          // inside the storage's ProsperoTorrent folder
  int reserve_mb = 2048;                   // free space that downloads never touch
  // torrent engine
  int torrent_port = 6881;
  int download_limit_kib = 0;              // 0 = unlimited
  int upload_limit_kib = 0;
  int max_connections = 200;
  int max_active_downloads = 3;
  int max_active_seeds = 3;
  int seed_ratio_percent = 200;            // 0 = no limit
  bool dht = true;
  bool pex = true;
  bool lsd = true;
  bool upnp = false;                       // opens the torrent port on the router
  std::string encryption = "enabled";      // enabled, forced, disabled
  std::string disk_backend = "pread";      // pread, posix (applied at start)
  int memory_limit_mb = 512;               // above it, connections are cut back
  // installer
  int max_unpacked_gb = 16;
};

json to_json(const Settings& s);
// Applies the known keys of `patch`. Throws Error(400) naming the first invalid key.
Settings merge_settings(Settings base, const json& patch);

class Config {
 public:
  explicit Config(std::string path);
  void load();  // keeps defaults (and the broken file as .bad) when it cannot be parsed
  Settings get() const;
  Settings update(const json& patch);

 private:
  std::string path_;
  mutable std::mutex mu_;
  Settings s_;
};

}  // namespace pt
