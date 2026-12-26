#pragma once
#include <string>
#include <vector>

#include "core/util.hpp"
#include "platform/platform.hpp"

namespace pt {

// All file access requested by users goes through here. The API speaks in
// (storage id, relative path) pairs and never accepts absolute paths. Each storage
// exposes exactly one folder, and symlinks are refused at every level.
class Sandbox {
 public:
  static bool valid_storage_id(const std::string& id);
  // Normalizes "a/b" style paths. Throws on "..", absolute paths, backslashes, control
  // characters, invalid UTF-8 and over-long names.
  static std::string clean_relative(const std::string& path);
  static bool valid_component(const std::string& name);

  static platform::StorageRoot root(const std::string& id);  // throws when not mounted
  // Absolute path inside the storage. With must_exist the target has to exist.
  static std::string resolve(const std::string& id, const std::string& path, bool must_exist = true);

  static json list(const std::string& id, const std::string& path);
  static json storages(int reserve_mb);
  static void mkdir(const std::string& id, const std::string& path);
  static void rename(const std::string& id, const std::string& path, const std::string& new_name);
  static void remove(const std::string& id, const std::string& path);
};

// Bytes free on the file system that holds `path`; the nearest existing parent is used.
uint64_t free_space(const std::string& path);
uint64_t tree_size(const std::string& path);

}  // namespace pt
