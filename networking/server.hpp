#pragma once
#include <atomic>
#include <memory>
#include <string>
#include <thread>

#include "config/config.hpp"
#include "core/media_tile.hpp"
#include "core/update.hpp"
#include "diagnostics/run_state.hpp"
#include "installer/installer.hpp"
#include "networking/auth.hpp"
#include "torrent/engine.hpp"

namespace pt {

struct Services {
  Config& config;
  Engine& engine;
  Installer& installer;
  Auth& auth;
  RunState& run;
  MediaTile& tile;
  Updater& update;
  std::function<void(const std::string&)> quit;
};

class WebServer {
 public:
  explicit WebServer(Services s);
  ~WebServer();
  // Binds the port or throws; then serves from background threads.
  void start();
  void stop();
  bool running() const;
  int port() const { return port_; }

 private:
  struct Impl;
  std::unique_ptr<Impl> p_;
  int port_ = 0;
};

// True when a ProsperoTorrent instance answers on this port.
bool instance_running(int port);
bool port_open_locally(int port);

}  // namespace pt
