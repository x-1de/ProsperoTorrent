#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <thread>

#include "config/config.hpp"
#include "core/update.hpp"
#include "core/util.hpp"
#include "diagnostics/log.hpp"
#include "diagnostics/run_state.hpp"
#include "installer/elf_check.hpp"
#include "installer/installer.hpp"
#include "networking/auth.hpp"
#include "storage/gap_guard.hpp"
#include "storage/sandbox.hpp"

using namespace pt;

static std::string temp_dir() {
  char t[] = "/tmp/ptunit-XXXXXX";
  std::string d = ::mkdtemp(t);
  ::setenv("PT_HOME", d.c_str(), 1);
  make_dirs(d + "/downloads");
  return d;
}
static std::string code_of(const std::function<void()>& f) {
  try { f(); } catch (const Error& e) { return e.code; }
  return "";
}

TEST_CASE("SHA-256 matches the FIPS 180-4 examples") {
  CHECK(sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  CHECK(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CHECK(sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  CHECK(sha256_hex(std::string(1000000, 'a')) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
  for (size_t n : {55, 56, 63, 64, 65, 119, 120}) {  // chunking must not matter around block borders
    std::string s(n, 'x');
    Sha256 h;
    for (char c : s) h.update(&c, 1);
    auto d = h.finish();
    CHECK(hex(d.data(), 32) == sha256_hex(s));
  }
}

TEST_CASE("UTF-8 validation") {
  CHECK(valid_utf8("plain"));
  CHECK(valid_utf8("Привет 日本 🎮"));
  for (auto s : {"\xff", "\xc0\xaf", "\xe0\x80\xaf", "\xed\xa0\x80", "\xf5\x80\x80\x80", "\xd0", "a\xe2\x82"}) CHECK_FALSE(valid_utf8(s));
}

TEST_CASE("paths cannot leave the sandbox") {
  CHECK(Sandbox::clean_relative("a//b/") == "a/b");
  CHECK(Sandbox::clean_relative("Папка/файл.zip") == "Папка/файл.zip");
  for (std::string s : {"..", "../x", "a/../b", "a/..", "/etc/passwd", "a\\..\\b", "./a", "a/./b", "a\nb", "\xff"}) CHECK(code_of([&] { Sandbox::clean_relative(s); }) == "bad_path");
  CHECK(code_of([] { Sandbox::clean_relative(std::string("a\0b", 3)); }) == "bad_path");
  CHECK(code_of([] { Sandbox::clean_relative(std::string(300, 'a')); }) == "bad_path");
  for (auto s : {"internal", "usb0", "usb7", "ext1"}) CHECK(Sandbox::valid_storage_id(s));
  for (auto s : {"", "usb8", "ext2", "usb", "../x", "system"}) CHECK_FALSE(Sandbox::valid_storage_id(s));
}

TEST_CASE("symlinks are refused at every level") {
  std::string d = temp_dir();
  make_dirs(d + "/outside");
  std::ofstream(d + "/outside/secret") << "x";
  REQUIRE(::symlink((d + "/outside").c_str(), (d + "/downloads/link").c_str()) == 0);
  CHECK(code_of([] { Sandbox::resolve("internal", "link"); }) == "symlink");
  CHECK(code_of([] { Sandbox::resolve("internal", "link/secret"); }) == "symlink");
  CHECK(code_of([] { Sandbox::remove("internal", "link/secret"); }) == "symlink");
  CHECK(Sandbox::list("internal", "")["items"].empty());
  remove_tree(d + "/downloads");  // must delete the link, not what it points to
  CHECK(exists(d + "/outside/secret"));
}

TEST_CASE("the storage folder itself is protected") {
  temp_dir();
  CHECK(code_of([] { Sandbox::remove("internal", ""); }) == "bad_path");
  CHECK(code_of([] { Sandbox::remove("internal", "//"); }) == "bad_path");
  CHECK(code_of([] { Sandbox::root("usb3"); }) == "storage_missing");
}

TEST_CASE("log redaction") {
  CHECK(log::redact("add magnet:?xt=urn:btih:abc&tr=http://t/pass ok") == "add magnet:[redacted] ok");
  CHECK(log::redact("GET https://user:pw@tracker.example/abc123/announce?passkey=1 failed") == "GET https://[redacted]@tracker.example/[redacted] failed");
  CHECK(log::redact("hash 0123456789abcdef0123456789abcdef01234567.") == "hash 01234567~.");
  CHECK(log::redact("peer 93.184.216.34:51413 and 192.168.1.7") == "peer 93.184.x.x:51413 and 192.168.1.7");
  CHECK(log::redact("version 2.1.3, 14.42") == "version 2.1.3, 14.42");
}

TEST_CASE("request origin checks") {
  for (auto ip : {"127.0.0.1", "10.1.2.3", "172.16.0.1", "172.31.255.1", "192.168.0.5", "169.254.1.1", "::1", "fe80::1", "fd00::1", "::ffff:192.168.1.1"}) CHECK(is_private_address(ip));
  for (auto ip : {"8.8.8.8", "172.32.0.1", "172.15.0.1", "192.169.0.1", "2001:4860::1", "::ffff:8.8.8.8", "", "x"}) CHECK_FALSE(is_private_address(ip));
  CHECK(host_allowed("192.168.1.5:8710", 8710, {}));
  CHECK(host_allowed("localhost:8710", 8710, {}));
  CHECK(host_allowed("[::1]:8710", 8710, {}));
  CHECK(host_allowed("PS5.lan:8710", 8710, {"ps5.lan"}));
  for (auto x : {"evil.example:8710", "192.168.1.5", "192.168.1.5:80", "127.0.0.1.evil.example:8710", "", "[::1", "ps5.lan:8710"}) CHECK_FALSE(host_allowed(x, 8710, {}));
  CHECK(origin_matches("http://192.168.1.5:8710", "192.168.1.5:8710"));
  for (auto o : {"null", "http://192.168.1.5:8080", "https://192.168.1.5:8710", "http://192.168.1.5:8710.evil.example"}) CHECK_FALSE(origin_matches(o, "192.168.1.5:8710"));
  CHECK(cookie_value("a=1; pt_session=xyz; b=2", "pt_session") == "xyz");
  CHECK(cookie_value("xpt_session=no", "pt_session").empty());
}

TEST_CASE("pairing codes: single use, limited attempts, only hashes stored") {
  std::string file = temp_dir() + "/sessions.json";
  Auth a(file);
  std::string code = a.code();
  CHECK(code.size() == 8);
  std::string token = a.pair("10.0.0.2", code, "Phone");
  Auth::Session s;
  CHECK(a.check(token, s));
  CHECK(code_of([&] { a.pair("10.0.0.2", code, "Phone"); }) == "wrong_code");
  CHECK(read_file(file, 1 << 20).find(token) == std::string::npos);
  CHECK_FALSE(a.check(token.substr(0, 63) + "z", s));
  Auth b(file);  // survives a restart
  CHECK(b.check(token, s));
  b.revoke(s.key);
  CHECK_FALSE(b.check(token, s));
  for (int i = 0; i < 5; i++) CHECK(code_of([&] { b.pair("10.0.0.3", "x", ""); }) == "wrong_code");
  CHECK(code_of([&] { b.pair("10.0.0.3", b.code(), ""); }) == "too_many_attempts");
  CHECK_FALSE(b.pair("10.0.0.4", b.code(), "").empty());  // others are not locked out
  std::string before = b.code();
  for (int i = 0; i < 30; i++) code_of([&] { b.pair("10.0.1." + std::to_string(i), "x", ""); });
  CHECK(b.code() != before);
}

TEST_CASE("settings are validated and written atomically") {
  std::string d = temp_dir(), file = d + "/settings.json";
  Config c(file);
  c.load();
  CHECK(c.update({{"maxConnections", 50}, {"downloadSubfolder", "a/b"}}).max_connections == 50);
  for (json bad : {json{{"maxConnections", 5}}, json{{"maxConnections", "50"}}, json{{"downloadSubfolder", "../x"}}, json{{"downloadStorage", "/etc"}}, json{{"encryption", "x"}}, json{{"webPort", 80}}, json{{"torrentPort", 8710}}, json{{"allowedHosts", {"a b"}}}})
    CHECK(code_of([&] { c.update(bad); }) == "invalid_setting");
  CHECK(c.get().max_connections == 50);
  std::ofstream(file) << "{ broken";
  Config e(file);
  e.load();
  CHECK(e.get().max_connections == Settings{}.max_connections);
  CHECK(exists(file + ".bad"));
}

TEST_CASE("an untouched old default is raised, a chosen value stays") {
  std::string file = temp_dir() + "/s.json";
  auto loaded = [&](const char* text) { std::ofstream(file) << text; Config c(file); c.load(); return c.get().max_connections; };
  CHECK(loaded(R"({"maxConnections": 80})") == 200);
  CHECK(loaded(R"({"maxConnections": 60})") == 60);
  CHECK(loaded(R"({"maxConnections": 80, "defaultsVersion": 2})") == 80);
}

TEST_CASE("files on drives without sparse files have no holes and lose no data") {
  std::string d = temp_dir();
  int fd = ::open((d + "/f").c_str(), O_RDWR | O_CREAT, 0600);
  REQUIRE(fd >= 0);
  auto size = [&] { struct stat st; ::fstat(fd, &st); return st.st_size; };
  auto dense = [&] { struct stat st; ::fsync(fd); ::fstat(fd, &st); return st.st_blocks * 512 >= st.st_size; };
  // not guarded yet: calls pass through
  CHECK(gap_guard::truncate(fd, 8 << 20) == 0);
  CHECK(size() == 8 << 20);
  CHECK_FALSE(dense());
  CHECK(::ftruncate(fd, 0) == 0);
  gap_guard::watch(d);
  REQUIRE(gap_guard::watched(fd));
  CHECK(gap_guard::truncate(fd, 1ll << 40) == 0);  // growing ahead is skipped
  CHECK(size() == 0);
  CHECK(gap_guard::write(fd, "end", 3, (5 << 20) + 7) == 3);
  CHECK(size() == (5 << 20) + 10);
  CHECK(dense());
  CHECK(gap_guard::truncate(fd, 0) == 0);  // shrinking works
  CHECK(size() == 0);
  // many threads write their blocks in random order
  const int kBlock = 16384 + 13, kBlocks = 1600;
  std::vector<int> order(kBlocks);
  for (int i = 0; i < kBlocks; i++) order[size_t(i)] = i;
  for (int i = kBlocks - 1; i > 0; i--) { uint32_t r; random_bytes(&r, 4); std::swap(order[size_t(i)], order[r % uint32_t(i + 1)]); }
  std::atomic<int> next{0}, failed{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 8; t++) threads.emplace_back([&, t] {
    for (int i; (i = next++) < kBlocks;) {
      int b = order[size_t(i)];
      std::string data(size_t(kBlock), char(1 + b % 251));
      iovec v[2] = {{&data[0], 100}, {&data[100], size_t(kBlock - 100)}};
      ssize_t n = t % 2 ? gap_guard::write(fd, data.data(), data.size(), off_t(b) * kBlock) : gap_guard::writev(fd, v, 2, off_t(b) * kBlock);
      if (n != kBlock) failed++;
    }
  });
  for (auto& t : threads) t.join();
  CHECK(failed == 0);
  CHECK(size() == off_t(kBlock) * kBlocks);
  std::string all = read_file(d + "/f", 1 << 30);
  int wrong = 0;
  for (int b = 0; b < kBlocks; b++) for (int k = 0; k < kBlock; k++) wrong += all[size_t(b) * size_t(kBlock) + size_t(k)] != char(1 + b % 251);
  CHECK(wrong == 0);
  gap_guard::abort_fills(true);
  CHECK(gap_guard::write(fd, "x", 1, 1ll << 40) == -1);
  gap_guard::abort_fills(false);
  ::close(fd);
}

TEST_CASE("three early crashes lead to safe mode, a stable run clears it") {
  std::string d = temp_dir();
  for (int i = 0; i < 3; i++) { RunState r(d); r.begin(); CHECK_FALSE(r.safe_mode()); CHECK(r.previous_unclean() == (i > 0)); }
  { RunState r(d); r.begin(); CHECK(r.safe_mode()); r.mark_stable(); }
  { RunState r(d); r.begin(); CHECK_FALSE(r.safe_mode()); CHECK(r.previous_unclean()); r.end("test"); }
  { RunState r(d); r.begin(); CHECK_FALSE(r.previous_unclean()); CHECK(r.previous_exit() == "test"); }
}

TEST_CASE("ELF inspection") {
  CHECK(inspect_elf("").reason == "not_elf");
  CHECK(inspect_elf("#!/bin/sh").reason == "not_elf");
  CHECK(inspect_elf("\x7f" "ELF").reason == "truncated");
  char exe[4096] = {};
  REQUIRE(::readlink("/proc/self/exe", exe, sizeof(exe) - 1) > 0);
  std::string self = read_file(exe, 1 << 30);
  CHECK(inspect_elf(self).reason == "linux");
  if (const char* p = std::getenv("PT_PS5_ELF")) {
    std::string elf = read_file(p, 1 << 30);
    ElfInfo i = inspect_elf(elf);
    CHECK(i.compatible);
    CHECK_FALSE(i.needed.empty());
    CHECK(inspect_elf(elf.substr(0, elf.size() / 3)).reason == "truncated");
    for (size_t n = 0; n < 6000; n++) {  // header fuzzing: any result is fine, a crash is not
      std::string x = elf.substr(0, 4096);
      for (int k = 0; k < 4; k++) { uint32_t r; random_bytes(&r, 4); x[4 + r % 300] = char(r >> 24); }
      inspect_elf(x);
    }
  } else {
    MESSAGE("PT_PS5_ELF is not set, PS5 payload recognition was not tested");
  }
}

TEST_CASE("release versions and SHA256SUMS") {
  CHECK(version_newer("0.1.5", "0.1.4"));
  CHECK(version_newer("v0.2.0", "0.1.9"));
  CHECK_FALSE(version_newer("0.1.1", "0.1.5"));
  CHECK_FALSE(version_newer("0.1.5", "0.1.5"));
  CHECK(sums_hash("aa" + std::string(62, 'b') + "  ProsperoTorrent.elf\n", "ProsperoTorrent.elf") == "aa" + std::string(62, 'b'));
  CHECK(sums_hash("deadbeef  other\n", "ProsperoTorrent.elf").empty());
}

TEST_CASE("homebrew names") {
  for (auto n : {"LakeSnes", "My App 1.0", "a"}) CHECK(Installer::valid_name(n));
  for (auto n : {"", ".hidden", "a/b", "..", "PPSA12345", "CUSA00001", "a\\b", "x ", "x.", "имя"}) CHECK_FALSE(Installer::valid_name(n));
}
