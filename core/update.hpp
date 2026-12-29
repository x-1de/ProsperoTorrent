#pragma once
#include <mutex>
#include <string>

#include "core/util.hpp"

namespace pt {

// Looks up the latest GitHub release of this repository, downloads the ELF and
// replaces the copies already on the console. The running process is not overwritten:
// main() starts the new file through the ELF loader after a clean shutdown.
class Updater {
 public:
  explicit Updater(std::string state_dir);
  json status() const;
  json check();
  json install();
  std::string relaunch_path() const;

 private:
  json status_locked() const;

  std::string state_dir_;
  mutable std::mutex mu_;
  json last_ = json::object();
  std::string relaunch_;
};

bool version_newer(std::string_view latest, std::string_view current);
std::string sums_hash(std::string_view sums, std::string_view name);

}  // namespace pt
