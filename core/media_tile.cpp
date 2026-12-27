#include "core/media_tile.hpp"

#include "core/version.hpp"
#include "diagnostics/log.hpp"
#include "platform/platform.hpp"

namespace pt {
namespace {
const int kRevision = 1;  // raise it when the tile's name, icon or category changes
}

MediaTile::Record MediaTile::load() const {
  Record r;
  try {
    json j = json::parse(read_file(path_, 4096));
    r.result = j.at("result").get<std::string>();
    r.port = j.at("port").get<int>();
    r.revision = j.at("revision").get<int>();
  } catch (const std::exception&) { return {}; }
  return r;
}

void MediaTile::save(const Record& r) const {
  write_file_atomic(path_, json{{"result", r.result}, {"port", r.port}, {"revision", r.revision}}.dump());
}

std::string MediaTile::state_of(const Record& r) const {
  if (!platform::tile_supported()) return "unsupported";
  if (r.result == "pending") return "interrupted";
  if (r.result == "failed") return "failed";
  if (r.result == "added") return platform::tile_present() ? "added" : "removed";
  return "none";
}

std::string MediaTile::state() const {
  std::lock_guard<std::mutex> l(mu_);
  return state_of(load());
}

void MediaTile::add_locked(int port) {
  if (!platform::tile_supported()) throw Error(501, "not_supported", "the tile exists only on the PS5");
  // written first: if the call ends the program, the next start knows not to repeat it
  save({"pending", port, kRevision});
  try {
    platform::install_tile(port);
  } catch (...) {
    save({"failed", port, kRevision});
    throw;
  }
  save({"added", port, kRevision});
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
  if (now == "interrupted") { log::warn("tile", "adding the tile ended the program last time, not repeating it"); return; }
  if (now == "removed") { log::info("tile", "the tile was deleted, leaving it that way"); return; }
  if (now == "added" && r.port == port && r.revision == kRevision) return;
  try {
    add_locked(port);
    if (now != "added") platform::notify(PT_NAME " is now in the Media section");
  } catch (const Error& e) {
    log::warn("tile", std::string(e.what()) + " " + e.details.dump());
    if (now != "failed") platform::notify(PT_NAME " could not add itself to the Media section. Everything else works.");
  } catch (const std::exception& e) {
    log::warn("tile", e.what());
  }
}

}  // namespace pt
