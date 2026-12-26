#pragma once
// The only interface between the application and the console. platform/ps5
// implements it for the PS5, platform/posix for Linux (development and tests).
#include <cstdint>
#include <string>
#include <vector>

namespace pt::platform {

struct StorageRoot {
  std::string id;      // stable name used by the API: "internal", "usb0", "ext0"
  std::string base;    // mount point that must be present, e.g. /mnt/usb0
  std::string folder;  // the only directory the app may use on it
};

const char* name();                       // "ps5" or "posix"
std::string firmware_version();           // "14.42", or "" when unknown
std::string state_dir();                  // settings, resume data, logs
std::vector<StorageRoot> storage_roots(); // storage that is mounted right now
std::string homebrew_dir();               // where websrv looks for homebrew
bool disk_space(const std::string& path, uint64_t& free_bytes, uint64_t& total_bytes);

uint64_t memory_used();   // resident bytes now, 0 when the platform cannot tell
uint64_t memory_peak();   // peak resident bytes

void notify(const std::string& text);     // on-screen notification
void notify_crash(const char* what);      // the same from a signal handler: no allocation
void set_thread_name(const char* name);
void keep_awake();                        // resets the idle timer while downloading
bool open_browser(const std::string& url);
std::vector<std::string> lan_addresses();

// Home-screen tile that opens the web UI. Registered through the system's own
// installer service, only when the user asks for it.
bool tile_supported();
void install_tile(int port);

}  // namespace pt::platform
