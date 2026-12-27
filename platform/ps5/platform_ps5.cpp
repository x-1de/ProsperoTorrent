#include "platform/platform.hpp"

#include <dlfcn.h>
#include <sys/param.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>

extern "C" {
#include <ps5/kernel.h>
int sceKernelSendNotificationRequest(int, void*, size_t, int);
}

#include "core/util.hpp"
#include "diagnostics/log.hpp"

extern const unsigned char pt_icon_png[];
extern const size_t pt_icon_png_len;

// Uses only read access to kernel data (the firmware version). The SDK's own startup
// code additionally adjusts this process's credentials; see docs/SAFETY.md.
namespace pt::platform {

namespace {
const char kData[] = "/data/ProsperoTorrent";
const char kTileDir[] = "/user/app/PTOR00001";

// USB and extended storage appear as directories even when nothing is plugged in.
// Writing there would fill the system partition, so require a real mount.
bool mounted(const std::string& path) {
  struct statfs s;
  return ::statfs(path.c_str(), &s) == 0 && std::strcmp(s.f_mntonname, path.c_str()) == 0;
}

// Looked up when used. A module or function that this firmware lacks then costs one
// feature, instead of the SDK refusing to start the program at all.
template <typename F>
F* sys(const char* module, const char* function) {
  void* m = ::dlopen(module, RTLD_LAZY);
  void* f = m ? ::dlsym(m, function) : nullptr;
  if (!f) log::warn("system", std::string(function) + " is not available in " + module);
  return reinterpret_cast<F*>(f);
}

std::string native_code(int err) {
  char s[16];
  std::snprintf(s, sizeof(s), "0x%08X", unsigned(err));
  return s;
}

struct NotifyRequest { char useless1[45]; char message[3075]; };  // layout as used by ps5-payload-dev/elfldr and websrv
}  // namespace

const char* name() { return "ps5"; }

std::string firmware_version() {
  uint32_t v = kernel_get_fw_version();
  if (!v) return "";
  char s[16];
  std::snprintf(s, sizeof(s), "%x.%02x", (v >> 24) & 0xff, (v >> 16) & 0xff);
  return s;
}

std::string state_dir() { return std::string(kData) + "/state"; }
std::string homebrew_dir() { return "/data/homebrew"; }

std::vector<StorageRoot> storage_roots() {
  std::vector<StorageRoot> r{{"internal", "/data", std::string(kData) + "/downloads"}};
  auto add = [&](const std::string& id) {
    std::string base = "/mnt/" + id;
    if (mounted(base)) r.push_back({id, base, base + "/ProsperoTorrent"});
  };
  for (int i = 0; i < 8; i++) add("usb" + std::to_string(i));
  for (int i = 0; i < 2; i++) add("ext" + std::to_string(i));
  return r;
}

bool disk_space(const std::string& path, uint64_t& free_bytes, uint64_t& total_bytes) {
  struct statfs s;
  if (::statfs(path.c_str(), &s) != 0) return false;
  free_bytes = s.f_bavail > 0 ? uint64_t(s.f_bavail) * uint64_t(s.f_bsize) : 0;
  total_bytes = uint64_t(s.f_blocks) * uint64_t(s.f_bsize);
  return true;
}

uint64_t memory_used() { return 0; }  // no documented way to read it from a payload
uint64_t memory_peak() { rusage u{}; return ::getrusage(RUSAGE_SELF, &u) == 0 ? uint64_t(u.ru_maxrss) * 1024 : 0; }

void notify(const std::string& text) {
  NotifyRequest req;
  std::memset(&req, 0, sizeof(req));
  std::snprintf(req.message, sizeof(req.message), "%s", text.c_str());
  sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

void notify_crash(const char* what) {
  static NotifyRequest req;
  static const char prefix[] = "ProsperoTorrent crashed: ";
  std::memcpy(req.message, prefix, sizeof(prefix));
  for (size_t n = sizeof(prefix) - 1; *what && n < sizeof(req.message) - 1; n++) req.message[n] = *what++;
  sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

void set_thread_name(const char* n) { ::syscall(SYS_thr_set_name, -1, n); }

void keep_awake() {
  static auto* tick = sys<int()>("libSceSystemService.sprx", "sceSystemServicePowerTick");
  if (tick) tick();
}

bool open_browser(const std::string& url) {
  static auto* user = sys<int(void*)>("libSceUserService.sprx", "sceUserServiceInitialize");
  static auto* launch = sys<int(const char*, void*)>("libSceSystemService.sprx", "sceSystemServiceLaunchWebBrowser");
  if (!user || !launch) return false;
  static const int ready = user(nullptr);  // "already initialized" is fine
  (void)ready;
  return launch(url.c_str(), nullptr) == 0;
}

bool tile_supported() { return true; }
bool tile_present() { return exists(std::string(kTileDir) + "/sce_sys/param.json") || exists("/user/appmeta/PTOR00001/param.json"); }

void install_tile(int port) {
  static auto* init = sys<int()>("libSceAppInstUtil.sprx", "sceAppInstUtilInitialize");
  static auto* install = sys<int(const char*, const char*, void*)>("libSceAppInstUtil.sprx", "sceAppInstUtilAppInstallTitleDir");
  if (!init || !install) throw Error(501, "tile_unsupported", "this firmware has no application installer the program can use");
  static bool ready = false;  // once per process; the callers hold a lock
  int err = ready ? 0 : init();
  if (err) throw Error(502, "tile_failed", "sceAppInstUtilInitialize failed", {{"native", native_code(err)}});
  ready = true;
  std::string sys = std::string(kTileDir) + "/sce_sys";
  make_dirs(sys);
  write_file_atomic(sys + "/param.json", tile_param(port), 0644);
  write_file_atomic(sys + "/icon0.png", std::string_view(reinterpret_cast<const char*>(pt_icon_png), pt_icon_png_len), 0644);
  err = install(kTileTitleId, "/user/app/", nullptr);
  if (err) throw Error(502, "tile_failed", "sceAppInstUtilAppInstallTitleDir failed", {{"native", native_code(err)}});
}

}  // namespace pt::platform
