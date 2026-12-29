#include "core/media_tile.hpp"

#include <chrono>
#include <condition_variable>
#include <memory>
#include <thread>

#include "core/version.hpp"
#include "diagnostics/log.hpp"
#include "platform/platform.hpp"

namespace pt {
namespace {
// Raise it when the tile changes, or when registering it works differently: every start
// then tries once more, whatever the older version recorded.
const int kRevision = 3;

// The console's installer service can fail to answer. Waits for it on another thread and
// gives up after a while; that thread then stays behind, which costs nothing else.
void install_with_limit(int port) {
  struct Shared { std::mutex mu; std::condition_variable cv; bool done = false; std::exception_ptr error; };
  auto s = std::make_shared<Shared>();
  std::thread([s, port] {
    std::exception_ptr e;
    try { platform::install_tile(port); } catch (...) { e = std::current_exception(); }
    std::lock_guard<std::mutex> l(s->mu);
    s->error = e;
    s->done = true;
    s->cv.notify_one();
  }).detach();
  std::unique_lock<std::mutex> l(s->mu);
  if (!s->cv.wait_for(l, std::chrono::seconds(platform::tile_timeout()), [&] { return s->done; }))
    throw Error(504, "tile_timeout", "the console's installer service does not answer");
  if (s->error) std::rethrow_exception(s->error);
}
}

MediaTile::Record MediaTile::load() const {
  Record r;
  try {
    json j = json::parse(read_file(path_, 4096));
    r.result = j.at("result").get<std::string>();
    r.port = j.at("port").get<int>();
    r.revision = j.at("revision").get<int>();
    r.error = j.value("error", "");
  } catch (const std::exception&) { return {}; }
  return r.revision == kRevision ? r : Record{};
}

void MediaTile::save(const Record& r) const {
  write_file_atomic(path_, json{{"result", r.result}, {"error", r.error}, {"port", r.port}, {"revision", r.revision}}.dump());
}

std::string MediaTile::state_of(const Record& r) const {
  if (!platform::tile_supported()) return "unsupported";
  if (r.result == "pending") return "interrupted";
  if (r.result == "failed") return "failed";
  if (r.result == "added") return platform::tile_present() ? "added" : "removed";
  return "none";
}

json MediaTile::status() const {
  std::lock_guard<std::mutex> l(mu_);
  Record r = load();
  return {{"state", state_of(r)}, {"error", r.error}};
}

void MediaTile::add_locked(int port) {
  if (!platform::tile_supported()) throw Error(501, "not_supported", "the tile exists only on the PS5");
  // written first: if the call ends the program, the next start knows not to repeat it
  save({"pending", "", port, kRevision});
  try {
    install_with_limit(port);
  } catch (const Error& e) {
    std::string text = std::string(e.what()) + (e.details.contains("native") ? " (" + e.details["native"].get<std::string>() + ")" : "");
    // a service that hangs is treated like one that ended the program: not again by itself
    save({e.code == "tile_timeout" ? "pending" : "failed", text, port, kRevision});
    throw;
  } catch (const std::exception& e) {
    save({"failed", e.what(), port, kRevision});
    throw;
  }
  save({"added", "", port, kRevision});
  log::info("tile", "registered in the Media section");
}

void MediaTile::add(int port) {
  std::lock_guard<std::mutex> l(mu_);
  add_locked(port);
}

void MediaTile::ensure(int port) {
  std::lock_guard<std::mutex> l(mu_);
  Record r = load();
  std::string now = state_of(r);
  if (now == "unsupported") return;
  if (now == "interrupted") { log::warn("tile", "adding the tile did not finish last time, not repeating it"); return; }
  if (now == "removed") { log::info("tile", "the tile was deleted, leaving it that way"); return; }
  if (now == "added" && r.port == port) return;
  try {
    add_locked(port);
    if (now != "added") platform::notify(PT_NAME " is now in the Media section");
  } catch (const Error& e) {
    log::warn("tile", std::string(e.what()) + " " + e.details.dump());
    if (now != "failed") platform::notify(PT_NAME " could not add itself to the Media section:\n" + load().error);
  } catch (const std::exception& e) {
    log::warn("tile", e.what());
  }
}

}  // namespace pt
