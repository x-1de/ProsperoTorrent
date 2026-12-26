#pragma once
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include "config/config.hpp"
#include "core/util.hpp"
#include "installer/elf_check.hpp"
#include "installer/zip.hpp"

namespace pt {

// Installs homebrew in the one layout that is publicly documented and needs no system
// changes: ps5-payload-websrv's /data/homebrew/<Name>/{eboot.elf|homebrew.js, sce_sys/icon0.png}.
// Nothing is ever executed here, and packages or game folders are only recognized so
// that the user gets a clear explanation.
class Installer {
 public:
  Installer(std::string state_dir, std::string homebrew_dir, const Config& cfg);
  ~Installer();

  // One background job at a time (inspection or installation).
  // origin is returned with the result, so the interface can offer to delete the file
  void inspect(const std::string& path, const std::string& torrent_id, const json& origin);
  void install(const std::string& inspection, const std::string& name, bool replace, bool accept_unverified);
  void cancel();
  json status() const;             // running job, last inspection, last result
  std::string icon() const;        // PNG of the last inspection, or ""

  json installed() const;
  json uninstall(const std::string& name);

  static bool valid_name(const std::string& name);

 private:
  struct Found;
  void start_job(const std::string& kind, std::function<void()> fn);
  void do_inspect(const std::string& path, const std::string& torrent_id, const json& origin);
  void do_install(json inspection, std::string source, std::string prefix, bool is_dir, std::string name, bool replace);
  void recover();
  bool step(uint64_t done, uint64_t total);
  json load_registry() const;

  std::string state_, staging_, homebrew_;
  const Config& cfg_;
  mutable std::mutex mu_;
  std::thread worker_;
  std::atomic<bool> cancel_{false};
  json job_, inspection_, result_;
  std::string source_, prefix_, icon_;
  bool source_dir_ = false;
};

}  // namespace pt
