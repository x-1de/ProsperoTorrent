#include "diagnostics/run_state.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <csignal>
#include <cstring>

#include "core/util.hpp"
#include "diagnostics/log.hpp"

// defined by the PS5 linker script only
extern "C" char __image_start[] __attribute__((weak));
extern "C" char __text_end[] __attribute__((weak));

namespace pt {
namespace {
char crash_file[512];
const char* volatile current_stage = "start";
void (*volatile report_crash)(const char*) = nullptr;

// Writes the offsets of code addresses found in `words`, for symbolizing with the
// unstripped ELF. The layout of the console's signal context is not documented, so
// everything that points into the program's code is listed.
void write_code_offsets(int fd, const uintptr_t* words, int count, int limit) {
  for (int i = 0; i < count && limit > 0; i++) {
    if (words[i] < uintptr_t(__image_start) || words[i] >= uintptr_t(__text_end)) continue;
    uintptr_t v = words[i] - uintptr_t(__image_start);
    char hex[10];
    for (int d = 7; d >= 0; d--, v >>= 4) hex[d] = "0123456789abcdef"[v & 15];
    hex[8] = ' ';
    (void)!::write(fd, hex, 9);
    limit--;
  }
  (void)!::write(fd, "\n", 1);
}

// Only async-signal-safe calls here.
void on_fatal(int sig, siginfo_t*, void* context) {
  static char msg[128] = "signal 00 during ";
  msg[7] = char('0' + (sig / 10) % 10);
  msg[8] = char('0' + sig % 10);
  size_t n = 17;
  for (const char* s = current_stage; *s && n < sizeof(msg) - 1; s++) msg[n++] = *s;
  msg[n] = 0;
  int fd = ::open(crash_file, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd >= 0) { (void)!::write(fd, msg, n); (void)!::write(fd, "\n", 1); ::fsync(fd); }
  if (report_crash) report_crash(msg);
  if (fd >= 0 && __image_start && __text_end) {
    // last, because reading past the end of the stack would end the process here
    write_code_offsets(fd, static_cast<const uintptr_t*>(context), 64, 16);
    ::fsync(fd);
    write_code_offsets(fd, static_cast<const uintptr_t*>(__builtin_frame_address(0)), 1024, 40);
    ::fsync(fd);
  }
  ::_exit(128 + sig);
}
}  // namespace

RunState::RunState(const std::string& dir) : path_(join_path(dir, "run.json")), crash_path_(join_path(dir, "crash.txt")) {}

void RunState::save(bool running, const std::string& reason) {
  json j = {{"running", running}, {"earlyDeaths", early_deaths_}, {"reason", reason}, {"time", now_unix()}};
  try { write_file_atomic(path_, j.dump()); } catch (const std::exception& e) { log::error("run", e.what()); }
}

void RunState::begin() {
  json j = json::object();
  try { j = json::parse(read_file(path_, 4096)); } catch (const std::exception&) {}
  if (!j.is_object()) j = json::object();
  auto str = j.find("reason");
  previous_ = str != j.end() && str->is_string() ? str->get<std::string>() : "first run";
  auto run = j.find("running");
  unclean_ = run != j.end() && run->is_boolean() && run->get<bool>();
  if (unclean_) {
    previous_ = "unexpected stop (power loss, crash or killed)";
    try {
      std::string c = read_file(crash_path_, 4096);
      previous_ = "crashed: " + trim(c.substr(0, c.find('\n')));
      log::warn("run", "crash report: " + trim(c));
    } catch (const std::exception&) {}
    auto n = j.find("earlyDeaths");
    early_deaths_ = n != j.end() && n->is_number_integer() ? n->get<int>() : 0;
  }
  ::unlink(crash_path_.c_str());
  safe_mode_ = early_deaths_ >= 3;
  if (unclean_) log::warn("run", "previous run: " + previous_);
  if (safe_mode_) log::error("run", "three early crashes in a row: starting in safe mode with torrents paused");
  early_deaths_++;  // assume the worst until mark_stable()
  save(true, "");
}

void RunState::mark_stable() { early_deaths_ = 0; save(true, ""); }
void RunState::end(const std::string& reason) { early_deaths_ = 0; save(false, reason); }

void RunState::stage(const char* name) {
  current_stage = name;
  log::info("start", name);
}

void RunState::install_crash_handler(void (*report)(const char*)) {
  report_crash = report;
  std::strncpy(crash_file, crash_path_.c_str(), sizeof(crash_file) - 1);
  for (int s : {SIGSEGV, SIGABRT, SIGFPE, SIGILL, SIGBUS, SIGSYS}) {
    struct sigaction a{};
    a.sa_sigaction = on_fatal;
    a.sa_flags = int(SA_RESETHAND | SA_SIGINFO);
    ::sigaction(s, &a, nullptr);
  }
}

}  // namespace pt
