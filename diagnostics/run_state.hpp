#pragma once
#include <string>

namespace pt {

// Detects how the previous run ended and stops crash loops: after three runs in a row
// that died within a minute of starting, the next one starts with torrents paused.
class RunState {
 public:
  explicit RunState(const std::string& dir);
  void begin();         // call once at startup
  void mark_stable();   // call after a minute of normal operation
  void end(const std::string& reason);  // orderly shutdown

  bool previous_unclean() const { return unclean_; }
  bool safe_mode() const { return safe_mode_; }
  const std::string& previous_exit() const { return previous_; }

  // Records fatal signals in <dir>/crash.txt, passes a one-line summary to `report`
  // (called inside the signal handler), then lets the process die.
  void install_crash_handler(void (*report)(const char*) = nullptr);
  // Names what the program is doing, for the log and the crash report.
  // `name` must be a string literal.
  static void stage(const char* name);

 private:
  void save(bool running, const std::string& reason);
  std::string path_, crash_path_, previous_;
  int early_deaths_ = 0;
  bool unclean_ = false, safe_mode_ = false;
};

}  // namespace pt
