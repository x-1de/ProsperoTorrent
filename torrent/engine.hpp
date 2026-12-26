#pragma once
#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "config/config.hpp"
#include "core/util.hpp"

namespace pt {

// Owns the libtorrent session. All numbers reported here come from libtorrent.
//
// A new torrent is "pending": its metadata is available (or being fetched from peers),
// but nothing is downloaded until start() is called with the chosen files.
class Engine {
 public:
  struct Options {
    std::string state_dir;
    bool recheck = false;      // previous run did not end cleanly
    bool start_paused = false; // safe mode
  };

  Engine(Options opt, Settings settings);
  ~Engine();
  void start();
  void stop();  // saves everything; bounded to about ten seconds

  std::string add_magnet(const std::string& uri);
  std::string add_file(const std::string& data);
  // priorities: one per file, 0 = skip, 1..7; empty = download everything
  void begin(const std::string& id, const std::vector<int>& priorities);
  void set_files(const std::string& id, const std::vector<int>& priorities);
  void pause(const std::string& id);
  void resume(const std::string& id);
  void recheck(const std::string& id);
  void remove(const std::string& id, bool delete_files);
  void move_in_queue(const std::string& id, const std::string& where);  // up, down, top, bottom
  void set_limits(const std::string& id, int download_kib, int upload_kib);

  json torrents() const;
  json details(const std::string& id) const;
  json totals() const;

  void apply(const Settings& s);
  void set_session_paused(bool paused);
  void reopen_network();

  // Installer and file manager support. Paths are absolute.
  struct PathInfo { bool managed = false; bool complete = false; bool busy = false; std::string id; };
  PathInfo path_info(const std::string& path) const;

 private:
  struct Record;
  struct Impl;
  std::unique_ptr<Impl> p_;
};

}  // namespace pt
