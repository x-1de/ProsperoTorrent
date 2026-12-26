#pragma once
#include <functional>
#include <string>
#include <vector>

#include "core/util.hpp"

namespace pt {

struct ZipLimits {
  uint64_t max_total = 16ull << 30;
  uint32_t max_entries = 20000;
  uint32_t max_ratio = 200;  // applied to archives that unpack to more than 64 MiB
};

struct ZipEntry {
  uint32_t index = 0;
  std::string path;  // cleaned, relative, '/' separated
  uint64_t size = 0;
  bool dir = false;
};

// Opens a ZIP and validates the whole directory before anything is written: names
// (ZIP Slip, absolute paths, drive letters), links and special files, duplicates,
// encryption, entry count, total size and compression ratio.
class ZipReader {
 public:
  ZipReader(const std::string& path, const ZipLimits& limits);
  ~ZipReader();
  ZipReader(const ZipReader&) = delete;
  ZipReader& operator=(const ZipReader&) = delete;

  const std::vector<ZipEntry>& entries() const { return entries_; }
  uint64_t total_size() const { return total_; }
  const ZipEntry* find(const std::string& path) const;
  std::string read(const ZipEntry& e, uint64_t max_size);  // small files, into memory
  // Extracts entries below `prefix` (without it) into the empty directory `dest`.
  // CRC-32 of every entry is verified. `progress` returning false cancels.
  void extract(const std::string& prefix, const std::string& dest, const std::function<bool(uint64_t)>& progress);
  void verify(const std::function<bool(uint64_t)>& progress);  // CRC check without writing

 private:
  struct Impl;
  Impl* p_;
  std::vector<ZipEntry> entries_;
  uint64_t total_ = 0;
};

}  // namespace pt
