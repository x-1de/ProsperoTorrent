#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "json.hpp"

namespace pt {

using json = nlohmann::json;

// An error that is safe to show to the user. `code` is stable and is what the
// UI translates; `what()` is English text for logs.
struct Error : std::runtime_error {
  Error(int http_status, std::string error_code, const std::string& message, json extra = json::object())
      : std::runtime_error(message), http(http_status), code(std::move(error_code)), details(std::move(extra)) {}
  int http;
  std::string code;
  json details;
};

class Sha256 {
 public:
  Sha256();
  void update(const void* data, size_t len);
  std::array<uint8_t, 32> finish();

 private:
  void block(const uint8_t* p);
  uint32_t h_[8];
  uint8_t buf_[64];
  size_t used_ = 0;
  uint64_t total_ = 0;
};

std::string hex(const void* data, size_t len);
std::string sha256_hex(std::string_view data);
// Hash of a file. `progress` gets the bytes read so far; returning false cancels.
std::string sha256_file(const std::string& path, const std::function<bool(uint64_t)>& progress = {});

void random_bytes(void* out, size_t len);
std::string random_token(size_t bytes = 32);
std::string random_digits(size_t count);
bool const_time_equal(std::string_view a, std::string_view b);

bool valid_utf8(std::string_view s);
std::string lower(std::string s);
std::string trim(std::string_view s);
std::vector<std::string> split(std::string_view s, char sep);
std::string join_path(const std::string& a, const std::string& b);
std::string base_name(const std::string& path);
std::string dir_name(const std::string& path);
bool ends_with(std::string_view s, std::string_view suffix);

bool exists(const std::string& path);
void make_dirs(const std::string& path, unsigned mode = 0755);
std::string read_file(const std::string& path, uint64_t max_size);
// Writes to a temporary file in the same directory, fsyncs it, then renames it over
// `path`, so a power cut leaves either the old or the new content.
void write_file_atomic(const std::string& path, std::string_view data, unsigned mode = 0600);
void fsync_dir(const std::string& path);
// Deletes a tree without following symlinks. Missing paths are not an error.
void remove_tree(const std::string& path);

int64_t now_unix();
int64_t now_mono_ms();

}  // namespace pt
