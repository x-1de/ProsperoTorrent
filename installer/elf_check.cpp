#include "installer/elf_check.hpp"

#include <cstdint>
#include <cstring>

#include "core/util.hpp"

namespace pt {
namespace {
template <class T> bool get(const std::string& d, uint64_t off, T& out) {
  if (off > d.size() || d.size() - off < sizeof(T)) return false;
  std::memcpy(&out, d.data() + off, sizeof(T));
  return true;
}
struct Ehdr { uint8_t ident[16]; uint16_t type, machine; uint32_t version; uint64_t entry, phoff, shoff; uint32_t flags; uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; };
struct Phdr { uint32_t type, flags; uint64_t offset, vaddr, paddr, filesz, memsz, align; };
struct Dyn { int64_t tag; uint64_t val; };
}  // namespace

ElfInfo inspect_elf(const std::string& d) {
  ElfInfo r;
  Ehdr h;
  if (d.size() < 4 || std::memcmp(d.data(), "\x7f" "ELF", 4) != 0) { r.reason = "not_elf"; return r; }
  r.elf = true;
  if (!get(d, 0, h) || h.phentsize != sizeof(Phdr) || h.phnum == 0 || h.phnum > 128) { r.reason = "truncated"; return r; }
  if (h.ident[4] != 2 || h.ident[5] != 1 || h.machine != 62) { r.reason = "wrong_arch"; return r; }
  if (h.type != 2 && h.type != 3) { r.reason = "wrong_type"; return r; }
  std::vector<Phdr> ph(h.phnum);
  for (size_t i = 0; i < ph.size(); i++) {
    if (h.phoff > d.size() || !get(d, h.phoff + i * sizeof(Phdr), ph[i])) { r.reason = "truncated"; return r; }
    if (ph[i].type == 1 && (ph[i].offset > d.size() || ph[i].filesz > d.size() - ph[i].offset)) { r.reason = "truncated"; return r; }
    if (ph[i].type == 3) { r.reason = "linux"; return r; }  // PT_INTERP: needs an OS dynamic linker
  }
  auto file_off = [&](uint64_t va, uint64_t& off) {
    for (auto& p : ph) if (p.type == 1 && va >= p.vaddr && va - p.vaddr < p.filesz) { off = p.offset + (va - p.vaddr); return true; }
    return false;
  };
  uint64_t strtab = 0;
  std::vector<uint64_t> names;
  for (auto& p : ph) {
    if (p.type != 2) continue;
    uint64_t base = 0;
    if (!file_off(p.vaddr, base)) base = p.offset;
    for (uint64_t i = 0; i < p.filesz / sizeof(Dyn) && i < 4096; i++) {
      Dyn dyn;
      if (base > d.size() || !get(d, base + i * sizeof(Dyn), dyn)) { r.reason = "truncated"; return r; }
      if (dyn.tag == 0) break;
      if (dyn.tag == 1) names.push_back(dyn.val);
      if (dyn.tag == 5) strtab = dyn.val;
    }
  }
  uint64_t str = 0;
  if (!names.empty() && file_off(strtab, str)) {
    for (auto n : names) {
      if (n > d.size() || str + n >= d.size()) continue;
      const char* s = d.data() + str + n;
      std::string lib(s, ::strnlen(s, std::min<size_t>(128, d.size() - size_t(str + n))));
      if (valid_utf8(lib)) r.needed.push_back(lib);
    }
  }
  for (auto& n : r.needed) r.compatible = r.compatible || n.compare(0, 6, "libSce") == 0 || n.compare(0, 9, "libkernel") == 0;
  if (!r.compatible) r.reason = "not_ps5";
  return r;
}

}  // namespace pt
