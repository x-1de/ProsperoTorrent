#include "platform/platform.hpp"

#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>

#include "core/util.hpp"

// Development build. Everything lives below $PT_HOME; $PT_FAKE_FREE_FILE lets tests
// simulate a full disk, $PT_FAKE_TILE (a folder) stands in for the console's app list.
namespace pt::platform {

static std::string home() {
  const char* h = std::getenv("PT_HOME");
  return h && *h ? h : "/tmp/prosperotorrent";
}

const char* name() { return "posix"; }
std::string firmware_version() { return ""; }
std::string state_dir() { return home() + "/state"; }
std::string homebrew_dir() { return home() + "/homebrew"; }

std::vector<StorageRoot> storage_roots() {
  std::vector<StorageRoot> r{{"internal", home(), home() + "/downloads", ""}};
  if (exists(home() + "/usb0")) r.push_back({"usb0", home() + "/usb0", home() + "/usb0/ProsperoTorrent", std::getenv("PT_FAKE_USB_FS") ? std::getenv("PT_FAKE_USB_FS") : ""});
  return r;
}

bool disk_space(const std::string& path, uint64_t& free_bytes, uint64_t& total_bytes) {
  struct statvfs s;
  if (::statvfs(path.c_str(), &s) != 0) return false;
  free_bytes = uint64_t(s.f_bavail) * s.f_frsize;
  total_bytes = uint64_t(s.f_blocks) * s.f_frsize;
  if (const char* f = std::getenv("PT_FAKE_FREE_FILE")) {
    try { free_bytes = std::stoull(read_file(f, 64)); } catch (...) {}
  }
  return true;
}

uint64_t memory_used() {
  unsigned long total = 0, rss = 0;
  if (FILE* f = std::fopen("/proc/self/statm", "r")) {
    if (std::fscanf(f, "%lu %lu", &total, &rss) != 2) rss = 0;
    std::fclose(f);
  }
  return uint64_t(rss) * uint64_t(::sysconf(_SC_PAGESIZE));
}
uint64_t memory_peak() { rusage u{}; ::getrusage(RUSAGE_SELF, &u); return uint64_t(u.ru_maxrss) * 1024; }

void notify_crash(const char*) {}
void notify(const std::string& text) { std::fprintf(stderr, "[notify] %s\n", text.c_str()); }
void set_thread_name(const char* n) { ::prctl(PR_SET_NAME, n, 0, 0, 0); }
void keep_awake() {}
bool open_browser(const std::string&) { return false; }
bool tile_supported() { return std::getenv("PT_FAKE_TILE") != nullptr; }
int tile_timeout() { return 2; }
bool tile_present() { return tile_supported() && exists(std::string(std::getenv("PT_FAKE_TILE")) + "/param.json"); }
bool elf_loader_ready() { return std::getenv("PT_UPDATE_RELAUNCH") != nullptr; }
void launch_payload(const std::string& path) {
  if (const char* m = std::getenv("PT_UPDATE_RELAUNCH")) write_file_atomic(m, path);
}

void install_tile(int port) {
  if (!tile_supported()) throw Error(501, "not_supported", "the tile exists only on the PS5");
  std::string dir = std::getenv("PT_FAKE_TILE");
  if (exists(dir + "/crash")) ::_exit(139);
  if (exists(dir + "/hang")) for (;;) ::pause();
  if (exists(dir + "/fail")) throw Error(502, "tile_failed", "simulated", {{"native", "0x80990001"}});
  write_file_atomic(dir + "/param.json", tile_param(port));
}

}  // namespace pt::platform
