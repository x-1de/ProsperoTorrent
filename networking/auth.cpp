#include "networking/auth.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <algorithm>

#include "diagnostics/log.hpp"

namespace pt {
namespace {
constexpr int64_t kMaxAge = 90 * 86400;
constexpr size_t kMaxSessions = 32;
constexpr int kFreeAttempts = 5, kGlobalAttempts = 25;

bool parse_v4(const std::string& ip, uint32_t& out) {
  in_addr a;
  std::string s = ip.compare(0, 7, "::ffff:") == 0 ? ip.substr(7) : ip;
  if (::inet_pton(AF_INET, s.c_str(), &a) != 1) return false;
  out = ntohl(a.s_addr);
  return true;
}
}  // namespace

Auth::Auth(std::string path) : path_(std::move(path)), code_(random_digits(8)) {
  try {
    if (!exists(path_)) return;
    json all = json::parse(read_file(path_, 1 << 20));
    for (auto& [hash, j] : all.items()) {
      Session s;
      s.device = j.at("device").get<std::string>();
      s.local = j.at("local").get<bool>();
      s.created = j.at("created").get<int64_t>();
      s.seen = j.at("seen").get<int64_t>();
      s.key = hash.substr(0, 16);
      s.csrf = random_token();  // per run; the page fetches it again
      if (hash.size() == 64) sessions_[hash] = s;
    }
  } catch (const std::exception& e) {
    log::warn("auth", std::string("stored sessions are unreadable, devices must pair again: ") + e.what());
    sessions_.clear();
  }
}

void Auth::save() {
  json j = json::object();
  for (auto& [hash, s] : sessions_) j[hash] = {{"device", s.device}, {"local", s.local}, {"created", s.created}, {"seen", s.seen}};
  try { write_file_atomic(path_, j.dump()); } catch (const std::exception& e) { log::error("auth", e.what()); }
}

std::string Auth::code() const { std::lock_guard<std::mutex> l(mu_); return code_; }

std::string Auth::renew_code() {
  std::lock_guard<std::mutex> l(mu_);
  total_failures_ = 0;
  return code_ = random_digits(8);
}

std::string Auth::add(Session s) {
  std::string token = random_token(), hash = sha256_hex(token);
  s.key = hash.substr(0, 16);
  s.csrf = random_token();
  s.created = s.seen = now_unix();
  while (sessions_.size() >= kMaxSessions) {
    auto oldest = std::min_element(sessions_.begin(), sessions_.end(), [](auto& a, auto& b) { return a.second.seen < b.second.seen; });
    sessions_.erase(oldest);
  }
  sessions_[hash] = s;
  save();
  return token;
}

std::string Auth::pair(const std::string& address, const std::string& code, const std::string& device) {
  std::lock_guard<std::mutex> l(mu_);
  int64_t now = now_mono_ms();
  if (attempts_.size() > 256) attempts_.clear();
  auto& a = attempts_[address];
  if (a.blocked_until > now) throw Error(429, "too_many_attempts", "too many attempts", {{"retryAfter", (a.blocked_until - now) / 1000 + 1}});
  if (!const_time_equal(code, code_)) {
    a.count++;
    if (a.count >= kFreeAttempts) a.blocked_until = now + std::min<int64_t>(3600000, 30000ll << std::min(a.count - kFreeAttempts, 7));
    if (++total_failures_ >= kGlobalAttempts) {
      code_ = random_digits(8);
      total_failures_ = 0;
      log::warn("auth", "too many wrong pairing codes, a new code was made");
    }
    log::warn("auth", "wrong pairing code from " + address);
    throw Error(403, "wrong_code", "wrong pairing code");
  }
  attempts_.erase(address);
  code_ = random_digits(8);
  Session s;
  for (unsigned char c : device.substr(0, 60)) s.device += c < 0x20 || c == 0x7f ? ' ' : char(c);
  if (!valid_utf8(s.device) || trim(s.device).empty()) s.device = "Device";
  log::info("auth", "a new device was paired from " + address);
  return add(s);
}

std::string Auth::local_session() {
  std::lock_guard<std::mutex> l(mu_);
  for (auto it = sessions_.begin(); it != sessions_.end();) it = it->second.local ? sessions_.erase(it) : std::next(it);
  Session s;
  s.device = "PS5";
  s.local = true;
  return add(s);
}

bool Auth::check(const std::string& token, Session& out) {
  if (token.size() != 64) return false;
  std::lock_guard<std::mutex> l(mu_);
  auto it = sessions_.find(sha256_hex(token));
  if (it == sessions_.end()) return false;
  int64_t now = now_unix();
  if (now - it->second.seen > kMaxAge) { sessions_.erase(it); save(); return false; }
  if (now - it->second.seen > 86400) { it->second.seen = now; save(); }
  out = it->second;
  return true;
}

void Auth::revoke(const std::string& key) {
  std::lock_guard<std::mutex> l(mu_);
  for (auto it = sessions_.begin(); it != sessions_.end(); ++it)
    if (it->second.key == key) { sessions_.erase(it); save(); log::info("auth", "a device was removed"); return; }
  throw Error(404, "not_found", "no such device");
}

json Auth::devices(const std::string& current) const {
  std::lock_guard<std::mutex> l(mu_);
  json out = json::array();
  for (auto& [h, s] : sessions_) out.push_back({{"key", s.key}, {"device", s.device}, {"local", s.local}, {"created", s.created}, {"seen", s.seen}, {"current", s.key == current}});
  return out;
}

bool is_loopback(const std::string& ip) {
  uint32_t v;
  return ip == "::1" || (parse_v4(ip, v) && (v >> 24) == 127);
}

bool is_private_address(const std::string& ip) {
  uint32_t v;
  if (parse_v4(ip, v))
    return (v >> 24) == 127 || (v >> 24) == 10 || (v >> 20) == 0xAC1 || (v >> 16) == 0xC0A8 || (v >> 16) == 0xA9FE;
  in6_addr a;
  if (::inet_pton(AF_INET6, ip.substr(0, ip.find('%')).c_str(), &a) != 1) return false;
  return ip == "::1" || (a.s6_addr[0] & 0xfe) == 0xfc || (a.s6_addr[0] == 0xfe && (a.s6_addr[1] & 0xc0) == 0x80);
}

bool host_allowed(const std::string& header, int port, const std::vector<std::string>& extra) {
  std::string host = lower(header), p;
  if (host.empty()) return false;
  if (host[0] == '[') {
    auto end = host.find(']');
    if (end == std::string::npos) return false;
    if (end + 1 < host.size()) { if (host[end + 1] != ':') return false; p = host.substr(end + 2); }
    host = host.substr(1, end - 1);
  } else if (auto c = host.find(':'); c != std::string::npos) {
    p = host.substr(c + 1);
    host = host.substr(0, c);
  }
  if (p != std::to_string(port)) return false;
  if (host == "localhost" || std::find(extra.begin(), extra.end(), host) != extra.end()) return true;
  in_addr a4;
  in6_addr a6;
  return ::inet_pton(AF_INET, host.c_str(), &a4) == 1 || ::inet_pton(AF_INET6, host.c_str(), &a6) == 1;
}

bool origin_matches(const std::string& origin, const std::string& host) { return lower(origin) == "http://" + lower(host); }

std::string cookie_value(const std::string& header, const std::string& name) {
  for (auto& part : split(header, ';')) {
    std::string p = trim(part);
    if (p.size() > name.size() && p[name.size()] == '=' && p.compare(0, name.size(), name) == 0) return p.substr(name.size() + 1);
  }
  return "";
}

}  // namespace pt
