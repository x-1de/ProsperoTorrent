#include "platform/platform.hpp"

#include <dlfcn.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/param.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

extern "C" {
#include <ps5/kernel.h>
int sceKernelSendNotificationRequest(int, void*, size_t, int);
}

#include "core/util.hpp"
#include "diagnostics/log.hpp"

extern const unsigned char pt_icon_png[];
extern const size_t pt_icon_png_len;

// Uses only read access to kernel data (the firmware version, addresses of library functions). The SDK's own startup
// code additionally adjusts this process's credentials; see docs/SAFETY.md.
namespace pt::platform {

namespace {
const char kData[] = "/data/ProsperoTorrent";
const char kTileDir[] = "/user/app/PTOR00001";

// USB and extended storage appear as directories even when nothing is plugged in.
// Writing there would fill the system partition, so require a real mount.
bool mounted(const std::string& path, std::string& fs) {
  struct statfs s;
  if (::statfs(path.c_str(), &s) != 0 || std::strcmp(s.f_mntonname, path.c_str()) != 0) return false;
  // names as reported by PS5 consoles, see docs/ARCHITECTURE.md
  fs = !std::strcmp(s.f_fstypename, "exfatfs") ? "exFAT" : !std::strcmp(s.f_fstypename, "msdosfs") ? "FAT32" : "";
  return true;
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

unsigned firmware_major() {
  uint32_t v = kernel_get_fw_version();
  return (v >> 24) & 0xff;
}

// The SDK's dlsym misses some exports; Payload Manager and websrv find them by NID.
template <typename F>
F* installer_fn(const char* name, const char* nid) {
  if (F* f = sys<F>("libSceAppInstUtil.sprx", name)) return f;
  uint32_t handle = 0;
  intptr_t f = kernel_dynlib_handle(-1, "libSceAppInstUtil.sprx", &handle) == 0 ? kernel_dynlib_resolve(-1, handle, nid) : 0;
  log::info("tile", f ? std::string(name) + " found by its number" : std::string(name) + " is not available");
  return reinterpret_cast<F*>(f);
}

bool install_ok(int err) { return err == 0 || unsigned(err) == 0x80990002u; }  // 0x80990002: already registered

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
  std::vector<StorageRoot> r{{"internal", "/data", std::string(kData) + "/downloads", ""}};
  auto add = [&](const std::string& id) {
    std::string base = "/mnt/" + id, fs;
    if (mounted(base, fs)) r.push_back({id, base, base + "/ProsperoTorrent", fs});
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

namespace {
bool user_service() {
  static auto* init = sys<int(void*)>("libSceUserService.sprx", "sceUserServiceInitialize");
  static const int ready = init ? init(nullptr) : -1;  // "already initialized" is fine
  (void)ready;
  return init != nullptr;
}
}  // namespace

void keep_awake() {
  static auto* tick = sys<int()>("libSceSystemService.sprx", "sceSystemServicePowerTick");
  if (tick) tick();
}

bool open_browser(const std::string& url) {
  if (!user_service()) return false;
  static auto* launch = sys<int(const char*, void*)>("libSceSystemService.sprx", "sceSystemServiceLaunchWebBrowser");
  return launch && launch(url.c_str(), nullptr) == 0;
}

bool elf_loader_ready() {
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return false;
  timeval tv{1, 0};
  ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(9021);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  bool ok = ::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
  ::close(fd);
  return ok;
}

void launch_payload(const std::string& path) {
  std::string elf = read_file(path, 32 << 20);
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) throw Error(502, "update_failed", "cannot reach the ELF loader");
  timeval tv{5, 0};
  ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(9021);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
    ::close(fd);
    throw Error(502, "update_failed", "the ELF loader is not running");
  }
  size_t off = 0;
  while (off < elf.size()) {
    ssize_t n = ::send(fd, elf.data() + off, elf.size() - off, 0);
    if (n <= 0) { ::close(fd); throw Error(502, "update_failed", "the ELF loader did not take the new program"); }
    off += size_t(n);
  }
  ::shutdown(fd, SHUT_WR);
  ::close(fd);
  log::info("update", "sent the new program to the ELF loader");
}

bool tile_supported() { return true; }
int tile_timeout() { return 45; }  // AppInstallAll on newer firmware can take longer than one title
bool tile_present() { return exists(std::string(kTileDir) + "/sce_sys/param.json") || exists("/user/appmeta/PTOR00001/param.json"); }

void install_tile(int port) {
  // The installer talks to the user, the network and, on some firmware, PSN. A payload
  // starts without those modules; without them the library hangs or the call fails.
  // Same chain as Payload Manager and other homebrew launchers.
  static const char* const kSupport[] = {"libSceIpmi.sprx", "libSceSsl.sprx", "libSceHttp2.sprx",
                                         "libSceNetCtl.sprx", "libSceSystemService.sprx"};
  for (const char* lib : kSupport)
    if (!::dlopen(lib, RTLD_LAZY)) log::warn("tile", std::string(lib) + " is not available");
  static auto* user_init = sys<int(int*)>("libSceUserService.sprx", "sceUserServiceInitialize");
  int priority = 256;
  if (user_init) user_init(&priority);  // "already initialized" is fine
  else user_service();
  static auto* net_init = sys<int()>("libSceNetCtl.sprx", "sceNetCtlInit");
  if (net_init) net_init();

  static auto* init = sys<int()>("libSceAppInstUtil.sprx", "sceAppInstUtilInitialize");
  static auto* install_dir = installer_fn<int(const char*, const char*, void*)>("sceAppInstUtilAppInstallTitleDir", "Wudg3Xe3heE");
  static auto* install_all = installer_fn<int(void*)>("sceAppInstUtilAppInstallAll", "+scQA5stvjs");
  // Firmware 12.00 and later no longer offer a usable per-title call. ShadowMountPlus,
  // Payload Manager and other launchers then register every staged folder with AppInstallAll.
  unsigned fw = firmware_major();
  bool batch = fw >= 12 || !install_dir;
  if (!init || (batch ? !install_all && !install_dir : !install_dir))
    throw Error(501, "tile_unsupported", "this firmware has no application installer the program can use");

  static bool ready = false;  // once per process; the callers hold a lock
  int err = ready ? 0 : init();
  if (err) throw Error(502, "tile_failed", "sceAppInstUtilInitialize failed", {{"native", native_code(err)}});
  ready = true;
  bool existed = exists(kTileDir);
  std::string sysdir = std::string(kTileDir) + "/sce_sys";
  make_dirs(sysdir);
  write_file_atomic(sysdir + "/param.json", tile_param(port), 0644);
  write_file_atomic(sysdir + "/icon0.png", std::string_view(reinterpret_cast<const char*>(pt_icon_png), pt_icon_png_len), 0644);

  const char* how = "sceAppInstUtilAppInstallTitleDir";
  if (batch && install_all) {
    how = "sceAppInstUtilAppInstallAll";
    err = install_all(nullptr);
  } else {
    err = install_dir(kTileTitleId, "/user/app/", nullptr);
    if (!install_ok(err) && install_all) {
      log::warn("tile", std::string(how) + " failed (" + native_code(err) + "), trying AppInstallAll");
      how = "sceAppInstUtilAppInstallAll";
      err = install_all(nullptr);
    }
  }
  if (!install_ok(err)) {
    if (!existed) remove_tree(kTileDir);  // files without a registration would only mislead
    throw Error(502, "tile_failed", std::string(how) + " failed", {{"native", native_code(err)}});
  }
  log::info("tile", std::string(how) + " succeeded");
}

}  // namespace pt::platform
