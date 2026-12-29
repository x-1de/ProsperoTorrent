#include "core/update.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cctype>
#include <cstdlib>
#include <cstring>

#include "httplib.h"

#include "core/version.hpp"
#include "diagnostics/log.hpp"
#include "installer/elf_check.hpp"
#include "platform/platform.hpp"

namespace pt {
namespace {
constexpr size_t kMaxElf = 32 << 20;
constexpr size_t kMaxMeta = 1 << 20;
const char kRepo[] = "x-1de/ProsperoTorrent";

struct Url {
  std::string scheme, host, path;
  int port = 0;
};

Url parse_url(const std::string& url) {
  Url u;
  auto scheme = url.find("://");
  if (scheme == std::string::npos) throw Error(502, "update_failed", "the update address is not valid");
  u.scheme = lower(url.substr(0, scheme));
  std::string rest = url.substr(scheme + 3);
  auto slash = rest.find('/');
  std::string hostport = slash == std::string::npos ? rest : rest.substr(0, slash);
  u.path = slash == std::string::npos ? "/" : rest.substr(slash);
  auto colon = hostport.rfind(':');
  if (colon != std::string::npos && hostport.find(']') == std::string::npos) {
    u.host = hostport.substr(0, colon);
    u.port = std::atoi(hostport.c_str() + colon + 1);
  } else {
    u.host = hostport;
    u.port = u.scheme == "https" ? 443 : 80;
  }
  if (u.host.empty() || u.port <= 0 || u.port > 65535) throw Error(502, "update_failed", "the update address is not valid");
  return u;
}

bool loopback_host(const std::string& host) { return host == "127.0.0.1" || host == "localhost"; }

bool allowed_host(const Url& u) {
  if (u.scheme == "http") return loopback_host(u.host);  // tests only
  if (u.scheme != "https") return false;
  if (u.host == "api.github.com" || u.host == "github.com") return true;
  return ends_with(u.host, ".githubusercontent.com");
}

std::string ca_file() {
  std::string p = platform::state_dir() + "/cacert.pem";
  if (exists(p)) return p;
  p = std::string("/data/ProsperoTorrent/state/cacert.pem");
  return exists(p) ? p : "";
}

std::string http_get(std::string url, size_t max) {
  for (int hop = 0; hop < 6; hop++) {
    Url u = parse_url(url);
    if (!allowed_host(u)) throw Error(502, "update_failed", "the update host is not allowed");
    httplib::Headers headers = {{"User-Agent", std::string(PT_NAME) + "/" + PT_VERSION}, {"Accept", "application/vnd.github+json"}};
    httplib::Result res;
    if (u.scheme == "https") {
      httplib::SSLClient cli(u.host, u.port);
      std::string ca = ca_file();
      if (!ca.empty()) cli.set_ca_cert_path(ca);
      cli.enable_server_certificate_verification(true);
      cli.set_connection_timeout(15);
      cli.set_read_timeout(60);
      cli.set_follow_location(false);
      res = cli.Get(u.path, headers);
    } else {
      httplib::Client cli(u.host, u.port);
      cli.set_connection_timeout(5);
      cli.set_read_timeout(30);
      cli.set_follow_location(false);
      res = cli.Get(u.path, headers);
    }
    if (!res) throw Error(502, "update_failed", "GitHub did not answer");
    if (res->status == 301 || res->status == 302 || res->status == 303 || res->status == 307 || res->status == 308) {
      std::string next = res->get_header_value("Location");
      if (next.empty()) throw Error(502, "update_failed", "GitHub redirected without an address");
      if (next[0] == '/') next = u.scheme + "://" + u.host + next;
      url = next;
      continue;
    }
    if (res->status == 404) throw Error(404, "update_none", "there is no published release yet");
    if (res->status != 200) throw Error(502, "update_failed", "GitHub answered with HTTP " + std::to_string(res->status));
    if (res->body.size() > max) throw Error(413, "file_too_large", "the update file is too large");
    return res->body;
  }
  throw Error(502, "update_failed", "GitHub redirected too many times");
}

std::string api_root() {
  if (const char* t = std::getenv("PT_UPDATE_API"); t && *t) return t;
  return std::string("https://api.github.com/repos/") + kRepo + "/releases/latest";
}

std::string asset_url(const json& release, const char* name) {
  if (!release.contains("assets") || !release["assets"].is_array()) return "";
  for (auto& a : release["assets"]) {
    if (a.value("name", "") == name) return a.value("browser_download_url", "");
  }
  return "";
}

std::string clean_version(std::string v) {
  v = trim(v);
  if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.erase(v.begin());
  return v;
}

void collect_named(const std::string& dir, const char* name, std::vector<std::string>& out, int depth) {
  if (depth > 5) return;
  DIR* d = ::opendir(dir.c_str());
  if (!d) return;
  while (dirent* e = ::readdir(d)) {
    if (!std::strcmp(e->d_name, ".") || !std::strcmp(e->d_name, "..")) continue;
    std::string path = join_path(dir, e->d_name);
    struct stat st;
    if (::lstat(path.c_str(), &st) != 0) continue;
    if (S_ISLNK(st.st_mode)) continue;
    if (S_ISDIR(st.st_mode)) collect_named(path, name, out, depth + 1);
    else if (S_ISREG(st.st_mode) && std::strcmp(e->d_name, name) == 0) out.push_back(path);
  }
  ::closedir(d);
}

std::vector<std::string> install_targets() {
  std::vector<std::string> out;
  auto add_if = [&](const std::string& path) { if (exists(path)) out.push_back(path); };
  if (std::strcmp(platform::name(), "ps5") == 0) {
    out.push_back("/data/ProsperoTorrent/ProsperoTorrent.elf");
    add_if("/data/homebrew/ProsperoTorrent/eboot.elf");
    collect_named("/data/pldmgr", "ProsperoTorrent.elf", out, 0);
    collect_named("/data/pldmgr", "ProsperoTorrent-check.elf", out, 0);
    for (auto& s : platform::storage_roots()) {
      if (s.id == "internal") continue;
      collect_named(s.base + "/pldmgr", "ProsperoTorrent.elf", out, 0);
      add_if(s.folder + "/ProsperoTorrent.elf");
    }
  } else {
    std::string home = platform::state_dir();
    if (ends_with(home, "/state")) home.resize(home.size() - 6);
    out.push_back(home + "/ProsperoTorrent.elf");
    add_if(home + "/homebrew/ProsperoTorrent/eboot.elf");
  }
  return out;
}

void replace_file(const std::string& path, std::string_view data) {
  make_dirs(dir_name(path), 0755);
  write_file_atomic(path, data, 0755);
}
}  // namespace

bool version_newer(std::string_view latest, std::string_view current) {
  auto next = [](std::string_view& s) {
    int n = 0;
    while (!s.empty() && std::isdigit(static_cast<unsigned char>(s[0]))) { n = n * 10 + (s[0] - '0'); s.remove_prefix(1); }
    if (!s.empty() && s[0] == '.') s.remove_prefix(1);
    return n;
  };
  std::string a = clean_version(std::string(latest)), b = clean_version(std::string(current));
  std::string_view x = a, y = b;
  for (int i = 0; i < 4; i++) {
    int l = next(x), r = next(y);
    if (l != r) return l > r;
  }
  return false;
}

std::string sums_hash(std::string_view sums, std::string_view name) {
  for (auto& line : split(sums, '\n')) {
    std::string t = trim(line);
    if (t.size() < 66) continue;
    std::string hash = t.substr(0, 64), file = trim(t.substr(64));
    if (file == name && hash.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos) return lower(hash);
  }
  return "";
}

Updater::Updater(std::string state_dir) : state_dir_(std::move(state_dir)) {}

json Updater::status_locked() const {
  json j = last_.is_object() ? last_ : json::object();
  j["current"] = PT_VERSION;
  j["relaunch"] = !relaunch_.empty();
  return j;
}

json Updater::status() const {
  std::lock_guard<std::mutex> l(mu_);
  return status_locked();
}

std::string Updater::relaunch_path() const {
  std::lock_guard<std::mutex> l(mu_);
  return relaunch_;
}

json Updater::check() {
  json release = json::parse(http_get(api_root(), kMaxMeta), nullptr, false);
  if (release.is_discarded() || !release.is_object()) throw Error(502, "update_failed", "GitHub returned a release that cannot be read");
  std::string latest = clean_version(release.value("tag_name", ""));
  if (latest.empty()) throw Error(502, "update_failed", "the release has no version");
  std::string elf = asset_url(release, "ProsperoTorrent.elf");
  std::string sums = asset_url(release, "SHA256SUMS");
  json out = {{"current", PT_VERSION},
              {"latest", latest},
              {"available", version_newer(latest, PT_VERSION) && !elf.empty() && !sums.empty()},
              {"notes", release.value("body", "")},
              {"page", release.value("html_url", "")}};
  std::lock_guard<std::mutex> l(mu_);
  last_ = {{"latest", latest}, {"available", out["available"]}, {"notes", out["notes"]}, {"page", out["page"]},
           {"elf", elf}, {"sums", sums}, {"checked", now_unix()}};
  log::info("update", out["available"].get<bool>() ? "release " + latest + " is available" : "already on " + std::string(PT_VERSION) + ", latest release is " + latest);
  return status_locked();
}

json Updater::install() {
  json info;
  {
    std::lock_guard<std::mutex> l(mu_);
    info = last_;
  }
  if (!info.value("available", false) || info.value("elf", "").empty() || info.value("sums", "").empty()) check();
  {
    std::lock_guard<std::mutex> l(mu_);
    info = last_;
  }
  if (!info.value("available", false)) throw Error(409, "update_current", "this is already the latest published release");

  std::string sums = http_get(info["sums"].get<std::string>(), kMaxMeta);
  std::string want = sums_hash(sums, "ProsperoTorrent.elf");
  if (want.size() != 64) throw Error(502, "update_failed", "the release has no SHA-256 for ProsperoTorrent.elf");
  std::string elf = http_get(info["elf"].get<std::string>(), kMaxElf);
  if (sha256_hex(elf) != want) throw Error(502, "update_bad_hash", "the downloaded program does not match the published SHA-256");
  ElfInfo kind = inspect_elf(elf);
  if (std::strcmp(platform::name(), "ps5") == 0 && !kind.compatible)
    throw Error(502, "update_failed", "the downloaded file is not a PS5 payload");
  if (!kind.elf) throw Error(502, "update_failed", "the downloaded file is not a program");

  auto targets = install_targets();
  for (auto& path : targets) replace_file(path, elf);
  std::string primary = targets.empty() ? state_dir_ + "/ProsperoTorrent.elf" : targets.front();
  if (targets.empty()) replace_file(primary, elf);

  bool loader = platform::elf_loader_ready();
  {
    std::lock_guard<std::mutex> l(mu_);
    relaunch_ = loader ? primary : "";
    last_["installed"] = info.value("latest", "");
    last_["available"] = false;
  }
  log::info("update", "installed " + info.value("latest", "") + " to " + std::to_string(targets.size()) + " place(s)");
  json out = status();
  out["installed"] = info.value("latest", "");
  out["loader"] = loader;
  out["places"] = targets.size();
  return out;
}

}  // namespace pt
