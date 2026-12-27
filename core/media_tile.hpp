#pragma once
#include <mutex>
#include <string>

#include "core/util.hpp"

namespace pt {

// Keeps ProsperoTorrent listed in the console's Media section. The tile is added once,
// at the first start. A tile that the user deleted stays deleted, and a registration
// that ended or blocked the program is never repeated without being asked for.
class MediaTile {
 public:
  explicit MediaTile(const std::string& state_dir) : path_(join_path(state_dir, "tile.json")) {}
  // At start. Never throws: the program is fully usable without the tile.
  void ensure(int port);
  // Requested in the interface. Throws Error when the console refuses.
  void add(int port);
  // {"state": "unsupported" | "none" | "added" | "removed" | "failed" | "interrupted", "error": text}
  json status() const;

 private:
  struct Record { std::string result, error; int port = 0, revision = 0; };
  Record load() const;
  void save(const Record& r) const;
  std::string state_of(const Record& r) const;
  void add_locked(int port);

  std::string path_;
  mutable std::mutex mu_;
};

}  // namespace pt
