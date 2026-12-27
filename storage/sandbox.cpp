#include "storage/sandbox.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace pt {

bool Sandbox::valid_storage_id(const std::string& id) {
  if (id == "internal") return true;
  if (id.size() != 4) return false;
  std::string kind = id.substr(0, 3);
  return (kind == "usb" && id[3] >= '0' && id[3] <= '7') || (kind == "ext" && (id[3] == '0' || id[3] == '1'));
}

bool Sandbox::valid_component(const std::string& n) {
  if (n.empty() || n.size() > 255 || n == "." || n == ".." || !valid_utf8(n)) return false;
  for (unsigned char c : n) if (c < 0x20 || c == 0x7f || c == '/' || c == '\\') return false;
  return true;
}

std::string Sandbox::clean_relative(const std::string& path) {
  if (path.empty()) return "";
  if (path.size() > 2048 || path[0] == '/') throw Error(400, "bad_path", "path is not allowed");
  std::string out;
  for (auto& c : split(path, '/')) {
    if (c.empty()) continue;
    if (!valid_component(c)) throw Error(400, "bad_path", "path is not allowed");
    out = join_path(out, c);
  }
  return out;
}

platform::StorageRoot Sandbox::root(const std::string& id) {
  if (!valid_storage_id(id)) throw Error(400, "bad_storage", "unknown storage");
  for (auto& r : platform::storage_roots()) if (r.id == id) return r;
  throw Error(409, "storage_missing", "storage " + id + " is not connected", {{"storage", id}});
}

std::string Sandbox::resolve(const std::string& id, const std::string& path, bool must_exist) {
  auto r = root(id);
  std::string cur = r.folder, clean = clean_relative(path);
  auto check = [&](const std::string& p, bool last) {
    struct stat st;
    if (::lstat(p.c_str(), &st) != 0) {
      if (errno == ENOENT && !must_exist) return false;
      throw Error(404, "not_found", "no such file or folder");
    }
    if (S_ISLNK(st.st_mode)) throw Error(403, "symlink", "symbolic links are not followed");
    if (!last && !S_ISDIR(st.st_mode)) throw Error(404, "not_found", "no such file or folder");
    return true;
  };
  bool present = check(cur, clean.empty());
  if (clean.empty()) return cur;
  auto parts = split(clean, '/');
  for (size_t i = 0; i < parts.size(); i++) {
    cur = join_path(cur, parts[i]);
    if (present) present = check(cur, i + 1 == parts.size());
  }
  return cur;
}

json Sandbox::list(const std::string& id, const std::string& path) {
  auto r = root(id);
  json items = json::array();
  bool truncated = false;
  if (path.empty() && !exists(r.folder)) return {{"storage", id}, {"path", ""}, {"items", items}, {"truncated", false}};
  std::string dir = resolve(id, path);
  DIR* d = ::opendir(dir.c_str());
  if (!d) throw Error(errno == ENOTDIR ? 400 : 500, errno == ENOTDIR ? "not_a_folder" : "io_error", std::string("opendir: ") + std::strerror(errno));
  while (dirent* e = ::readdir(d)) {
    std::string n = e->d_name;
    if (n == "." || n == ".." || !valid_component(n)) continue;
    struct stat st;
    if (::lstat(join_path(dir, n).c_str(), &st) != 0) continue;
    const char* type = S_ISDIR(st.st_mode) ? "dir" : S_ISREG(st.st_mode) ? "file" : nullptr;
    if (!type) continue;
    if (items.size() >= 2000) { truncated = true; break; }
    items.push_back({{"name", n}, {"type", type}, {"size", S_ISREG(st.st_mode) ? int64_t(st.st_size) : 0}, {"modified", int64_t(st.st_mtime)}});
  }
  ::closedir(d);
  std::sort(items.begin(), items.end(), [](const json& a, const json& b) {
    if (a["type"] != b["type"]) return a["type"] == "dir";
    return lower(a["name"].get<std::string>()) < lower(b["name"].get<std::string>());
  });
  return {{"storage", id}, {"path", clean_relative(path)}, {"items", items}, {"truncated", truncated}};
}

json Sandbox::storages(int reserve_mb) {
  json out = json::array();
  for (auto& r : platform::storage_roots()) {
    uint64_t f = 0, t = 0;
    bool ok = platform::disk_space(r.base, f, t);
    uint64_t reserve = uint64_t(reserve_mb) << 20;
    out.push_back({{"id", r.id}, {"folder", r.folder}, {"fs", r.fs}, {"known", ok}, {"free", f}, {"total", t}, {"usable", f > reserve ? f - reserve : 0}});
  }
  return out;
}

void Sandbox::mkdir(const std::string& id, const std::string& path) {
  if (clean_relative(path).empty()) throw Error(400, "bad_path", "a folder name is required");
  make_dirs(root(id).folder);
  std::string p = resolve(id, path, false);
  if (exists(p)) throw Error(409, "exists", "it already exists");
  if (!exists(dir_name(p))) throw Error(404, "not_found", "parent folder does not exist");
  if (::mkdir(p.c_str(), 0755) != 0) throw Error(500, "io_error", std::string("mkdir: ") + std::strerror(errno));
}

void Sandbox::rename(const std::string& id, const std::string& path, const std::string& name) {
  if (clean_relative(path).empty() || !valid_component(name)) throw Error(400, "bad_path", "name is not allowed");
  std::string from = resolve(id, path), to = join_path(dir_name(from), name);
  if (exists(to)) throw Error(409, "exists", "it already exists");
  if (::rename(from.c_str(), to.c_str()) != 0) throw Error(500, "io_error", std::string("rename: ") + std::strerror(errno));
}

void Sandbox::remove(const std::string& id, const std::string& path) {
  if (clean_relative(path).empty()) throw Error(400, "bad_path", "the storage folder itself cannot be deleted");
  remove_tree(resolve(id, path));
}

uint64_t free_space(const std::string& path) {
  std::string p = path;
  while (!exists(p) && p != "/" && p != ".") p = dir_name(p);
  uint64_t f = 0, t = 0;
  if (!platform::disk_space(p, f, t)) throw Error(500, "io_error", "cannot read free space of " + p);
  return f;
}

uint64_t tree_size(const std::string& path) {
  struct stat st;
  if (::lstat(path.c_str(), &st) != 0) return 0;
  if (!S_ISDIR(st.st_mode)) return S_ISREG(st.st_mode) ? uint64_t(st.st_size) : 0;
  uint64_t sum = 0;
  if (DIR* d = ::opendir(path.c_str())) {
    while (dirent* e = ::readdir(d)) {
      std::string n = e->d_name;
      if (n != "." && n != "..") sum += tree_size(join_path(path, n));
    }
    ::closedir(d);
  }
  return sum;
}

}  // namespace pt
