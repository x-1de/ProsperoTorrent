#include <pthread.h>
#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <memory>
#include <mutex>

#include "config/config.hpp"
#include "core/media_tile.hpp"
#include "core/update.hpp"
#include "core/version.hpp"
#include "diagnostics/log.hpp"
#include "diagnostics/run_state.hpp"
#include "installer/installer.hpp"
#include "networking/server.hpp"
#include "platform/platform.hpp"
#include "torrent/engine.hpp"

extern const unsigned char pt_cacert_pem[];
extern const size_t pt_cacert_pem_len;

namespace {
volatile sig_atomic_t g_signal = 0, g_resumed = 0;
void on_stop(int s) { g_signal = s; }
void on_resume(int) { g_resumed = 1; }

std::mutex g_mu;
std::string g_quit;
}  // namespace

static int run() {
  using namespace pt;
  std::string state = platform::state_dir();
  make_dirs(state, 0700);
  log::open(state + "/logs");
  RunState run_state(state);
  run_state.install_crash_handler(platform::notify_crash);
  std::string fw = platform::firmware_version();
  log::info("app", PT_NAME " " PT_VERSION " on " + std::string(platform::name()) + ", firmware " + (fw.empty() ? "unknown" : fw));

  RunState::stage("reading settings");
  Config config(state + "/settings.json");
  config.load();
  Settings cfg = config.get();
  if (instance_running(cfg.web_port)) {
    log::warn("app", "another instance is already running, leaving it alone");
    platform::notify(PT_NAME " is already running");
    platform::open_browser("http://127.0.0.1:" + std::to_string(cfg.web_port) + "/");
    return 0;
  }

  run_state.begin();
  ::signal(SIGPIPE, SIG_IGN);
  ::signal(SIGINT, on_stop);
  ::signal(SIGTERM, on_stop);
  ::signal(SIGHUP, on_stop);
  ::signal(SIGCONT, on_resume);

  // The console offers payloads no certificate store: ship Mozilla's.
  if (pt_cacert_pem_len > 0) {
    std::string ca = state + "/cacert.pem";
    std::string_view pem(reinterpret_cast<const char*>(pt_cacert_pem), pt_cacert_pem_len);
    bool same = false;
    try { same = read_file(ca, 4 << 20) == pem; } catch (const std::exception&) {}
    if (!same) write_file_atomic(ca, pem, 0644);
    ::setenv("SSL_CERT_FILE", ca.c_str(), 1);
  }

  int code = 0;
  std::string reason;
  {
    RunState::stage("starting the torrent engine");
    Engine engine({state, run_state.previous_unclean(), run_state.safe_mode()}, cfg);
    engine.start();
    RunState::stage("starting the web server");
    Installer installer(state, platform::homebrew_dir(), config);
    Auth auth(state + "/sessions.json");
    MediaTile tile(state);
    Updater updater(state);
    Services services{config, engine, installer, auth, run_state, tile, updater, [](const std::string& r) { std::lock_guard<std::mutex> l(g_mu); g_quit = r; }};
    auto web = std::make_unique<WebServer>(services);
    web->start();

    auto addrs = platform::lan_addresses();
    std::string url = "http://" + (addrs.empty() ? std::string("127.0.0.1") : addrs[0]) + ":" + std::to_string(web->port()) + "/";
    log::info("web", "listening on port " + std::to_string(web->port()));
    platform::notify(std::string(PT_NAME) + "\n" + url + "\nCode: " + auth.code());
    // Everything that needs a system module goes first: if registering the tile hangs while
    // the console loads a module, no other module can be loaded after that.
    platform::keep_awake();
    RunState::stage("opening the browser");
    if (!std::getenv("PT_NO_BROWSER")) platform::open_browser("http://127.0.0.1:" + std::to_string(web->port()) + "/");
    RunState::stage("adding the tile to the Media section");
    tile.ensure(web->port());

    RunState::stage("running");

    int64_t started = now_mono_ms(), last = started, last_wall = now_unix();
    bool stable = false;
    int restarts = 0;
    int64_t next_restart = 0;
    while (reason.empty()) {
      ::usleep(200000);
      if (g_signal) reason = "signal " + std::to_string(int(g_signal));
      { std::lock_guard<std::mutex> l(g_mu); if (!g_quit.empty()) reason = g_quit; }
      int64_t now = now_mono_ms(), wall = now_unix();
      // Rest mode freezes the process and leaves its sockets dead.
      bool slept = g_resumed || now - last > 15000 || wall - last_wall > 15 + (now - last) / 1000;
      last = now;
      last_wall = wall;
      if (!stable && now - started > 60000) { stable = true; run_state.mark_stable(); }
      if (reason.empty() && (slept || !web || !web->running()) && now >= next_restart) {
        g_resumed = 0;
        // bounded: a server that keeps failing is retried ever more slowly, never in a loop
        restarts = now - next_restart > 600000 ? 1 : restarts + 1;
        next_restart = now + std::min<int64_t>(300000, 2000ll << std::min(restarts, 8));
        log::info("app", slept ? "back from a pause, reopening network sockets" : "web server stopped, restarting it");
        try {
          web.reset();
          web = std::make_unique<WebServer>(services);
          web->start();
          engine.reopen_network();
        } catch (const std::exception& e) {
          log::error("web", e.what());
        }
      }
    }
    log::info("app", "stopping: " + reason);
    RunState::stage("stopping");
    web.reset();
    engine.stop();
    std::string next = updater.relaunch_path();
    if (!next.empty()) {
      try {
        platform::launch_payload(next);
        run_state.end(reason);
        log::info("app", "started the updated program");
        log::close();
        return 0;
      } catch (const std::exception& e) {
        log::error("update", e.what());
        platform::notify(PT_NAME " was updated. Start it again from Payload Manager.");
      }
    }
  }
  run_state.end(reason);
  platform::notify(PT_NAME " stopped");
  log::info("app", "stopped");
  log::close();
  return code;
}

static int guarded_run() {
  try {
    return run();
  } catch (const std::exception& e) {
    pt::log::error("app", std::string("cannot start: ") + e.what());
    pt::platform::notify(std::string(PT_NAME " cannot start: ") + e.what());
    pt::log::close();
    return 1;
  }
}

// The main thread's stack belongs to whatever process the loader started, and its size
// is not documented. Run on a stack of known size instead.
int main() {
  static int code = 1;
  pthread_attr_t attr;
  pthread_t t;
  bool started = ::pthread_attr_init(&attr) == 0 && ::pthread_attr_setstacksize(&attr, 2 << 20) == 0 &&
                 ::pthread_create(&t, &attr, [](void*) -> void* { code = guarded_run(); return nullptr; }, nullptr) == 0;
  if (!started) return guarded_run();
  ::pthread_join(t, nullptr);
  return code;
}
