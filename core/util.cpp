#include "core/util.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#if defined(__linux__)
#include <sys/random.h>
#endif

namespace pt {

// ---- SHA-256 (FIPS 180-4) -------------------------------------------------
namespace {
const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
inline uint32_t ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

[[noreturn]] void io_error(const char* what, const std::string& path) {
  int e = errno;
  int http = e == ENOENT ? 404 : (e == ENOSPC ? 507 : 500);
  const char* code = e == ENOENT ? "not_found" : (e == ENOSPC ? "disk_full" : "io_error");
  throw Error(http, code, std::string(what) + " " + path + ": " + std::strerror(e));
}

struct Fd {
  int fd;
  explicit Fd(int f) : fd(f) {}
  ~Fd() { if (fd >= 0) ::close(fd); }
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
};
}  // namespace

Sha256::Sha256() {
  static const uint32_t init[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  std::memcpy(h_, init, sizeof(h_));
}

void Sha256::block(const uint8_t* p) {
  uint32_t w[64];
  for (int i = 0; i < 16; i++)
    w[i] = uint32_t(p[i * 4]) << 24 | uint32_t(p[i * 4 + 1]) << 16 | uint32_t(p[i * 4 + 2]) << 8 | p[i * 4 + 3];
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
    uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], h = h_[7];
  for (int i = 0; i < 64; i++) {
    uint32_t t1 = h + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
    uint32_t t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
    h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
  }
  h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d; h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
}

void Sha256::update(const void* data, size_t len) {
  auto p = static_cast<const uint8_t*>(data);
  total_ += len;
  while (len) {
    if (used_ == 0 && len >= 64) { block(p); p += 64; len -= 64; continue; }
    size_t n = std::min(len, size_t(64) - used_);
    std::memcpy(buf_ + used_, p, n);
    used_ += n; p += n; len -= n;
    if (used_ == 64) { block(buf_); used_ = 0; }
  }
}

std::array<uint8_t, 32> Sha256::finish() {
  uint64_t bits = total_ * 8;
  uint8_t pad[72] = {0x80};
  size_t n = (used_ < 56 ? 56 : 120) - used_;
  for (int i = 0; i < 8; i++) pad[n + i] = uint8_t(bits >> (56 - 8 * i));
  update(pad, n + 8);
  std::array<uint8_t, 32> out{};
  for (int i = 0; i < 32; i++) out[i] = uint8_t(h_[i / 4] >> (24 - 8 * (i % 4)));
  return out;
}

std::string hex(const void* data, size_t len) {
  static const char d[] = "0123456789abcdef";
  auto p = static_cast<const uint8_t*>(data);
  std::string s(len * 2, '0');
  for (size_t i = 0; i < len; i++) { s[i * 2] = d[p[i] >> 4]; s[i * 2 + 1] = d[p[i] & 15]; }
  return s;
}

std::string sha256_hex(std::string_view data) {
  Sha256 s; s.update(data.data(), data.size());
  auto h = s.finish();
  return hex(h.data(), h.size());
}

std::string sha256_file(const std::string& path, const std::function<bool(uint64_t)>& progress) {
  Fd f(::open(path.c_str(), O_RDONLY | O_NOFOLLOW));
  if (f.fd < 0) io_error("open", path);
  std::vector<char> buf(1 << 20);
  Sha256 s;
  uint64_t done = 0;
  for (;;) {
    ssize_t n = ::read(f.fd, buf.data(), buf.size());
    if (n < 0) { if (errno == EINTR) continue; io_error("read", path); }
    if (n == 0) break;
    s.update(buf.data(), size_t(n));
    done += uint64_t(n);
    if (progress && !progress(done)) throw Error(409, "cancelled", "hashing cancelled");
  }
  auto h = s.finish();
  return hex(h.data(), h.size());
}

// ---- randomness -----------------------------------------------------------
void random_bytes(void* out, size_t len) {
#if defined(__linux__)
  auto p = static_cast<char*>(out);
  while (len) {
    ssize_t n = ::getrandom(p, len, 0);
    if (n < 0) { if (errno == EINTR) continue; throw Error(500, "no_entropy", "getrandom failed"); }
    p += n; len -= size_t(n);
  }
#else
  ::arc4random_buf(out, len);
#endif
}

std::string random_token(size_t bytes) {
  std::vector<uint8_t> b(bytes);
  random_bytes(b.data(), b.size());
  return hex(b.data(), b.size());
}

std::string random_digits(size_t count) {
  std::string s;
  while (s.size() < count) {
    uint8_t b;
    random_bytes(&b, 1);
    if (b < 250) s += char('0' + b % 10);  // reject 250..255 to stay unbiased
  }
  return s;
}

bool const_time_equal(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  volatile uint8_t diff = 0;
  for (size_t i = 0; i < a.size(); i++) diff = uint8_t(diff | (uint8_t(a[i]) ^ uint8_t(b[i])));
  return diff == 0;
}

// ---- strings --------------------------------------------------------------
bool valid_utf8(std::string_view s) {
  size_t i = 0;
  while (i < s.size()) {
    uint8_t c = uint8_t(s[i]);
    int n = c < 0x80 ? 0 : (c >= 0xC2 && c <= 0xDF) ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c >= 0xF0 && c <= 0xF4) ? 3 : -1;
    if (n < 0 || i + size_t(n) >= s.size() + (n == 0)) return false;
    for (int k = 1; k <= n; k++) if ((uint8_t(s[i + k]) & 0xC0) != 0x80) return false;
    if (n == 2) {
      uint8_t d = uint8_t(s[i + 1]);
      if ((c == 0xE0 && d < 0xA0) || (c == 0xED && d > 0x9F)) return false;
    }
    if (n == 3) {
      uint8_t d = uint8_t(s[i + 1]);
      if ((c == 0xF0 && d < 0x90) || (c == 0xF4 && d > 0x8F)) return false;
    }
    i += size_t(n) + 1;
  }
  return true;
}

std::string lower(std::string s) {
  for (char& c : s) if (c >= 'A' && c <= 'Z') c = char(c + 32);
  return s;
}

std::string trim(std::string_view s) {
  size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
  return a == std::string_view::npos ? std::string() : std::string(s.substr(a, b - a + 1));
}

std::vector<std::string> split(std::string_view s, char sep) {
  std::vector<std::string> out;
  size_t start = 0;
  for (;;) {
    size_t p = s.find(sep, start);
    out.emplace_back(s.substr(start, p == std::string_view::npos ? p : p - start));
    if (p == std::string_view::npos) return out;
    start = p + 1;
  }
}

std::string join_path(const std::string& a, const std::string& b) {
  if (a.empty()) return b;
  if (b.empty()) return a;
  return a.back() == '/' ? a + b : a + "/" + b;
}
std::string base_name(const std::string& p) { auto i = p.rfind('/'); return i == std::string::npos ? p : p.substr(i + 1); }
std::string dir_name(const std::string& p) {
  auto i = p.rfind('/');
  return i == std::string::npos ? "." : i == 0 ? "/" : p.substr(0, i);
}
bool ends_with(std::string_view s, std::string_view x) { return s.size() >= x.size() && s.substr(s.size() - x.size()) == x; }

// ---- files ----------------------------------------------------------------
bool exists(const std::string& path) { struct stat st; return ::lstat(path.c_str(), &st) == 0; }

void make_dirs(const std::string& path, unsigned mode) {
  std::string cur = !path.empty() && path[0] == '/' ? "/" : "";
  for (auto& part : split(path, '/')) {
    if (part.empty()) continue;
    cur = join_path(cur, part);
    if (::mkdir(cur.c_str(), mode_t(mode)) != 0 && errno != EEXIST) {
      int e = errno;
      struct stat st;  // some mounts answer EROFS/EPERM for directories that exist
      if (::stat(cur.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) continue;
      errno = e;
      io_error("mkdir", cur);
    }
  }
}

std::string read_file(const std::string& path, uint64_t max_size) {
  Fd f(::open(path.c_str(), O_RDONLY | O_NOFOLLOW));
  if (f.fd < 0) io_error("open", path);
  std::string out;
  char buf[16384];
  for (;;) {
    ssize_t n = ::read(f.fd, buf, sizeof(buf));
    if (n < 0) { if (errno == EINTR) continue; io_error("read", path); }
    if (n == 0) return out;
    if (out.size() + size_t(n) > max_size) throw Error(413, "file_too_large", "file is too large: " + path);
    out.append(buf, size_t(n));
  }
}

void fsync_dir(const std::string& path) {
  Fd f(::open(path.c_str(), O_RDONLY));
  if (f.fd >= 0) ::fsync(f.fd);
}

void write_file_atomic(const std::string& path, std::string_view data, unsigned mode) {
  std::string tmp = path + ".tmp";
  {
    ::unlink(tmp.c_str());
    Fd f(::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, mode_t(mode)));
    if (f.fd < 0) io_error("create", tmp);
    size_t off = 0;
    while (off < data.size()) {
      ssize_t n = ::write(f.fd, data.data() + off, data.size() - off);
      if (n < 0) {
        if (errno == EINTR) continue;
        int e = errno; ::unlink(tmp.c_str()); errno = e;
        io_error("write", tmp);
      }
      off += size_t(n);
    }
    if (::fsync(f.fd) != 0 && errno != EINVAL) { int e = errno; ::unlink(tmp.c_str()); errno = e; io_error("fsync", tmp); }
  }
  if (::rename(tmp.c_str(), path.c_str()) != 0) { int e = errno; ::unlink(tmp.c_str()); errno = e; io_error("rename", path); }
  fsync_dir(dir_name(path));
}

void remove_tree(const std::string& path) {
  struct stat st;
  if (::lstat(path.c_str(), &st) != 0) { if (errno == ENOENT) return; io_error("stat", path); }
  if (S_ISDIR(st.st_mode)) {
    std::vector<std::string> names;
    if (DIR* d = ::opendir(path.c_str())) {
      while (dirent* e = ::readdir(d)) {
        std::string n = e->d_name;
        if (n != "." && n != "..") names.push_back(n);
      }
      ::closedir(d);
    } else {
      io_error("opendir", path);
    }
    for (auto& n : names) remove_tree(join_path(path, n));
    if (::rmdir(path.c_str()) != 0) io_error("rmdir", path);
  } else if (::unlink(path.c_str()) != 0) {
    io_error("unlink", path);
  }
}

int64_t now_unix() { return int64_t(::time(nullptr)); }
int64_t now_mono_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace pt
