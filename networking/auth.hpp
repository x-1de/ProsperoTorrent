#pragma once
#include <map>
#include <mutex>
#include <string>

#include "core/util.hpp"

namespace pt {

// Pairing-code login and sessions.
//  * The console shows an 8-digit code (notification and TV screen). A phone or PC
//    trades it for a session cookie. A code works once.
//  * Only SHA-256 hashes of session tokens are stored.
//  * Wrong codes are rate limited per address and globally; too many replace the code.
class Auth {
 public:
  explicit Auth(std::string path);

  struct Session { std::string key, device, csrf; bool local = false; int64_t created = 0, seen = 0; };

  std::string code() const;
  std::string renew_code();
  std::string pair(const std::string& address, const std::string& code, const std::string& device);  // returns the token
  std::string local_session();  // for the console's own browser
  bool check(const std::string& token, Session& out);
  void revoke(const std::string& key);
  json devices(const std::string& current_key) const;

 private:
  struct Attempts { int count = 0; int64_t blocked_until = 0; };
  std::string add(Session s);
  void save();
  std::string path_;
  mutable std::mutex mu_;
  std::string code_;
  std::map<std::string, Session> sessions_;  // by token hash
  std::map<std::string, Attempts> attempts_;
  int total_failures_ = 0;
};

// Request checks that do not depend on a session.
bool is_private_address(const std::string& ip);
bool is_loopback(const std::string& ip);
// Rejects names an attacker could point at us (DNS rebinding): only IP literals,
// localhost and explicitly configured names pass.
bool host_allowed(const std::string& host_header, int port, const std::vector<std::string>& extra);
bool origin_matches(const std::string& origin, const std::string& host_header);
std::string cookie_value(const std::string& header, const std::string& name);

}  // namespace pt
