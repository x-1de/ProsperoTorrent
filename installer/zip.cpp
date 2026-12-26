#include "installer/zip.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <set>

#include "miniz.h"
#include "storage/sandbox.hpp"

namespace pt {

struct ZipReader::Impl { mz_zip_archive zip; };

namespace {
[[noreturn]] void reject(const char* code, const std::string& what) { throw Error(422, code, what); }

struct Sink {
  int fd = -1;  // -1: discard
  uint64_t written = 0, declared = 0, base = 0, reported = 0;
  const std::function<bool(uint64_t)>* progress = nullptr;
  bool cancelled = false;
  int err = 0;
};

size_t sink_write(void* opaque, mz_uint64 offset, const void* data, size_t n) {
  auto& s = *static_cast<Sink*>(opaque);
  if (offset != s.written || s.written + n > s.declared) return 0;  // more data than the directory promised
  if (s.fd >= 0) {
    size_t off = 0;
    while (off < n) {
      ssize_t w = ::write(s.fd, static_cast<const char*>(data) + off, n - off);
      if (w < 0) { if (errno == EINTR) continue; s.err = errno; return 0; }
      off += size_t(w);
    }
  }
  s.written += n;
  if (s.progress && *s.progress && s.written - s.reported >= (1 << 20)) {
    s.reported = s.written;
    if (!(*s.progress)(s.base + s.written)) { s.cancelled = true; return 0; }
  }
  return n;
}

void run_entry(mz_zip_archive& zip, const ZipEntry& e, Sink& s) {
  s.declared = e.size;
  bool ok = mz_zip_reader_extract_to_callback(&zip, e.index, sink_write, &s, 0) != 0;
  if (s.cancelled) throw Error(409, "cancelled", "cancelled");
  if (s.err == ENOSPC) throw Error(507, "disk_full", "the disk is full");
  if (s.err) throw Error(500, "io_error", std::string("write: ") + std::strerror(s.err));
  if (!ok || s.written != e.size) reject("zip_damaged", "damaged entry in the archive: " + e.path);
}
}  // namespace

ZipReader::ZipReader(const std::string& path, const ZipLimits& lim) : p_(new Impl) {
  std::memset(&p_->zip, 0, sizeof(p_->zip));
  struct stat st;
  if (::lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) { delete p_; throw Error(404, "not_found", "no such file"); }
  if (!mz_zip_reader_init_file(&p_->zip, path.c_str(), 0)) { delete p_; reject("zip_damaged", "this is not a valid ZIP archive"); }
  try {
    uint32_t n = mz_zip_reader_get_num_files(&p_->zip);
    if (n == 0) reject("zip_empty", "the archive is empty");
    if (n > lim.max_entries) reject("zip_too_many", "the archive has too many files");
    std::set<std::string> files, dirs;  // lower case: exFAT and the PS5 user file systems may fold case
    for (uint32_t i = 0; i < n; i++) {
      mz_zip_archive_file_stat s;
      if (!mz_zip_reader_file_stat(&p_->zip, i, &s)) reject("zip_damaged", "the archive directory is damaged");
      // miniz truncates long names to its buffer; ask for the real length
      mz_uint len = mz_zip_reader_get_filename(&p_->zip, i, nullptr, 0);
      if (len == 0 || len > MZ_ZIP_MAX_ARCHIVE_FILENAME_SIZE) reject("zip_bad_name", "a file name in the archive is too long");
      std::string raw(s.m_filename);
      if (raw.size() + 1 != len) reject("zip_bad_name", "a file name in the archive contains a NUL byte");
      if (s.m_is_encrypted) reject("zip_encrypted", "encrypted archives are not supported");
      if (!s.m_is_supported) reject("zip_method", "the archive uses an unsupported compression method");
      uint32_t type = (s.m_external_attr >> 16) & 0170000;  // Unix mode; 0 when made on Windows
      if (type != 0 && type != 0100000 && type != 0040000) reject("zip_link", "the archive contains a link or a special file");
      ZipEntry e;
      e.index = i;
      e.dir = !raw.empty() && raw.back() == '/';
      if (raw.size() > 1 && raw[1] == ':') reject("zip_slip", "unsafe path in the archive");
      try { e.path = Sandbox::clean_relative(raw); } catch (const Error&) { reject("zip_slip", "unsafe path in the archive"); }
      if (e.path.empty()) { if (e.dir) continue; reject("zip_slip", "unsafe path in the archive"); }
      e.size = e.dir ? 0 : s.m_uncomp_size;
      if (e.dir && s.m_uncomp_size) reject("zip_damaged", "a folder entry carries data");
      std::string key = lower(e.path);
      std::string parent = dir_name(key);
      while (parent != "." && parent != "/") { if (files.count(parent)) reject("zip_duplicate", "conflicting names in the archive"); dirs.insert(parent); parent = dir_name(parent); }
      if (files.count(key) || (!e.dir && dirs.count(key))) reject("zip_duplicate", "duplicate names in the archive");
      (e.dir ? dirs : files).insert(key);
      if (e.size > lim.max_total || total_ > lim.max_total - e.size) reject("zip_too_big", "the unpacked size is above the limit");
      total_ += e.size;
      entries_.push_back(std::move(e));
    }
    if (total_ > (64ull << 20) && total_ / lim.max_ratio > uint64_t(st.st_size)) reject("zip_bomb", "suspicious compression ratio");
  } catch (...) {
    mz_zip_reader_end(&p_->zip);
    delete p_;
    throw;
  }
}

ZipReader::~ZipReader() { mz_zip_reader_end(&p_->zip); delete p_; }

const ZipEntry* ZipReader::find(const std::string& path) const {
  for (auto& e : entries_) if (!e.dir && e.path == path) return &e;
  return nullptr;
}

std::string ZipReader::read(const ZipEntry& e, uint64_t max) {
  if (e.size > max) reject("file_too_large", e.path + " is too large");
  std::string out(size_t(e.size), '\0');
  if (e.size && !mz_zip_reader_extract_to_mem(&p_->zip, e.index, &out[0], out.size(), 0)) reject("zip_damaged", "damaged entry in the archive: " + e.path);
  return out;
}

void ZipReader::verify(const std::function<bool(uint64_t)>& progress) {
  uint64_t done = 0;
  for (auto& e : entries_) {
    if (e.dir) continue;
    Sink s;
    s.base = done;
    s.progress = &progress;
    run_entry(p_->zip, e, s);
    done += e.size;
    if (progress && !progress(done)) throw Error(409, "cancelled", "cancelled");
  }
}

void ZipReader::extract(const std::string& prefix, const std::string& dest, const std::function<bool(uint64_t)>& progress) {
  uint64_t done = 0;
  for (auto& e : entries_) {
    std::string rel = e.path;
    if (!prefix.empty()) {
      if (rel.compare(0, prefix.size() + 1, prefix + "/") != 0) continue;
      rel = rel.substr(prefix.size() + 1);
    }
    std::string out = join_path(dest, rel);
    if (e.dir) { make_dirs(out); continue; }
    make_dirs(dir_name(out));
    // O_EXCL: the staging folder starts empty and names are unique, so an existing
    // file means something is interfering.
    Sink s;
    s.fd = ::open(out.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
    if (s.fd < 0) throw Error(500, "io_error", "create " + rel + ": " + std::strerror(errno));
    s.base = done;
    s.progress = &progress;
    try { run_entry(p_->zip, e, s); } catch (...) { ::close(s.fd); throw; }
    ::fsync(s.fd);
    ::close(s.fd);
    done += e.size;
    if (progress && !progress(done)) throw Error(409, "cancelled", "cancelled");
  }
}

}  // namespace pt
