#pragma once
#include <string>
#include <vector>

namespace pt {

struct ElfInfo {
  bool elf = false;         // starts with the ELF magic
  bool compatible = false;  // x86-64 payload that links against PS5 system modules
  std::string reason;       // machine-readable: "", not_elf, truncated, wrong_arch, wrong_type, linux, not_ps5
  std::vector<std::string> needed;
};

// Reads headers only. Never executes or maps anything.
ElfInfo inspect_elf(const std::string& data);

}  // namespace pt
