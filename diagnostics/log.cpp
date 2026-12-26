#include "diagnostics/log.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <deque>
#include <mutex>

namespace pt::log {
namespace {
std::mutex mu;
std::deque<json> ring;
std::string file_path;
int fd = -1;
off_t size_now = 0;
constexpr off_t kMaxFile = 1 << 20;
constexpr int kFiles = 3;
const char* names[] = {"debug", "info", "warn", "error"};

void open_locked() {
  fd = ::open(file_path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW, 0600);
  struct stat st;
  size_now = fd >= 0 && ::fstat(fd, &st) == 0 ? st.st_size : 0;
}

void rotate_locked() {
  ::close(fd);
  for (int i = kFiles - 1; i > 0; i--) {
    std::string from = i == 1 ? file_path : file_path + "." + std::to_string(i - 1);
    ::rename(from.c_str(), (file_path + "." + std::to_string(i)).c_str());
  }
  open_locked();
}

bool is_hex(char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; }
bool word(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

// "1.2.3.4" at position i; returns its length or 0
size_t ipv4_at(const std::string& s, size_t i, int octet[4]) {
  if (i > 0 && (word(s[i - 1]) || s[i - 1] == '.')) return 0;
  size_t p = i;
  for (int k = 0; k < 4; k++) {
    int v = 0, digits = 0;
    while (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p])) && digits < 3) { v = v * 10 + (s[p] - '0'); p++; digits++; }
    if (!digits || v > 255) return 0;
    octet[k] = v;
    if (k < 3) { if (p >= s.size() || s[p] != '.') return 0; p++; }
  }
  if (p < s.size() && (word(s[p]) || (s[p] == '.' && p + 1 < s.size() && std::isdigit(static_cast<unsigned char>(s[p + 1]))))) return 0;
  return p - i;
}
}  // namespace

std::string redact(const std::string& in) {
  std::string s;
  // 1. links: magnet URIs entirely, other URLs down to scheme and host
  for (size_t i = 0; i < in.size();) {
    auto stop = [&](size_t p) { while (p < in.size() && !std::isspace(static_cast<unsigned char>(in[p])) && in[p] != '"' && in[p] != '\'' && in[p] != '<' && in[p] != '>') p++; return p; };
    if (lower(in.substr(i, 7)) == "magnet:") { s += "magnet:[redacted]"; i = stop(i); continue; }
    if (in.compare(i, 3, "://") == 0) {
      size_t end = stop(i + 3);
      std::string rest = in.substr(i + 3, end - i - 3);
      size_t slash = rest.find_first_of("/?#");
      std::string host = rest.substr(0, slash);
      if (auto at = host.rfind('@'); at != std::string::npos) host = "[redacted]@" + host.substr(at + 1);
      s += "://" + host + (slash != std::string::npos && slash + 1 < rest.size() ? "/[redacted]" : "");
      i = end;
      continue;
    }
    s += in[i++];
  }
  // 2. long hex runs (tokens, info hashes) keep 8 characters; public IPv4 keeps its first half
  std::string out;
  for (size_t i = 0; i < s.size();) {
    if (is_hex(s[i]) && (i == 0 || !word(s[i - 1]))) {
      size_t e = i;
      while (e < s.size() && is_hex(s[e])) e++;
      if (e - i >= 32) { out += s.substr(i, 8) + "~"; i = e; continue; }
    }
    int o[4];
    if (std::isdigit(static_cast<unsigned char>(s[i]))) {
      if (size_t n = ipv4_at(s, i, o)) {
        bool local = o[0] == 10 || o[0] == 127 || o[0] == 0 || (o[0] == 192 && o[1] == 168) || (o[0] == 172 && o[1] >= 16 && o[1] < 32) || (o[0] == 169 && o[1] == 254);
        out += local ? s.substr(i, n) : std::to_string(o[0]) + "." + std::to_string(o[1]) + ".x.x";
        i += n;
        continue;
      }
    }
    out += s[i++];
  }
  return out;
}

void open(const std::string& dir) {
  std::lock_guard<std::mutex> l(mu);
  make_dirs(dir);
  file_path = join_path(dir, "prosperotorrent.log");
  open_locked();
}

void close() {
  std::lock_guard<std::mutex> l(mu);
  if (fd >= 0) { ::fsync(fd); ::close(fd); }
  fd = -1;
}

void write(Level level, const std::string& module, const std::string& raw) {
  std::string text = redact(raw);
  for (char& c : text) if (static_cast<unsigned char>(c) < 0x20) c = ' ';  // one event, one line
  if (text.size() > 2000) text = text.substr(0, 2000) + "...";
  if (!valid_utf8(text)) for (char& c : text) if (static_cast<unsigned char>(c) >= 0x80) c = '?';
  std::time_t t = std::time(nullptr);
  std::tm tm{};
  ::gmtime_r(&t, &tm);
  char ts[32];
  std::strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%SZ", &tm);
  std::string line = std::string(ts) + " " + names[int(level)] + " [" + module + "] " + text + "\n";

  std::lock_guard<std::mutex> l(mu);
  if (level != Level::debug) {
    ring.push_back({{"time", int64_t(t)}, {"level", names[int(level)]}, {"module", module}, {"text", text}});
    if (ring.size() > 500) ring.pop_front();
  }
  std::fputs(line.c_str(), stderr);
  if (fd < 0) return;
  if (size_now + off_t(line.size()) > kMaxFile) rotate_locked();
  if (fd >= 0 && ::write(fd, line.data(), line.size()) > 0) size_now += off_t(line.size());
  if (level == Level::error && fd >= 0) ::fsync(fd);
}

std::vector<json> recent(size_t max) {
  std::lock_guard<std::mutex> l(mu);
  size_t n = std::min(max, ring.size());
  return {ring.end() - std::ptrdiff_t(n), ring.end()};
}

std::string export_all() {
  std::lock_guard<std::mutex> l(mu);
  std::string out;
  for (int i = kFiles - 1; i >= 0; i--) {
    std::string p = i == 0 ? file_path : file_path + "." + std::to_string(i);
    try { out += read_file(p, 4 << 20); } catch (const std::exception&) {}
  }
  return redact(out);  // lines were redacted when written; this covers older versions
}

}  // namespace pt::log
