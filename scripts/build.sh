#!/usr/bin/env bash
# Builds ProsperoTorrent for the PS5 on Ubuntu 24.04 (WSL2, PC or the build container).
#   build.sh              dependencies (first run only), PS5 program, package in dist/
#   build.sh --test       the same, then the PC version and all tests
#   build.sh --apt        installs the Ubuntu packages first (asks for sudo)
#   build.sh --jobs N     limits parallel jobs (default: all processors)
# PT_WORK holds downloads and build output. Default: .work in the project, or
# ~/.cache/prosperotorrent when the project is on a Windows drive, which is far faster.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
case "$ROOT" in /mnt/*) D="$HOME/.cache/prosperotorrent" ;; *) D="$ROOT/.work" ;; esac
export PT_WORK="${PT_WORK:-$D}" PT_JOBS="${PT_JOBS:-$(nproc)}"
TEST=0; APT=0
while [ $# -gt 0 ]; do case "$1" in
  --apt) APT=1 ;;
  --test) TEST=1 ;;
  --jobs) PT_JOBS="${2:?--jobs needs a number}"; shift ;;
  *) sed -n '2,8p' "$0"; exit 2 ;;
esac; shift; done
[ "$APT" = 1 ] && bash "$ROOT/scripts/install-deps.sh" apt
for t in clang-18 ld.lld-18 cmake ninja python3 curl unzip git make perl; do
  command -v "$t" > /dev/null || { echo "error: $t is missing, run: bash scripts/build.sh --apt" >&2; exit 1; }
done
bash "$ROOT/scripts/install-deps.sh" all
export PS5_PAYLOAD_SDK="$PT_WORK/ps5-payload-sdk"
B="$PT_WORK/build-ps5"
cmake -S "$ROOT" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release -DPT_WORK="$PT_WORK" -DCMAKE_TOOLCHAIN_FILE="$PS5_PAYLOAD_SDK/toolchain/prospero.cmake" > /dev/null
ninja -C "$B" -j"$PT_JOBS"
llvm-strip-18 --strip-all -o "$B/stripped.elf" "$B/ProsperoTorrent.elf"
llvm-strip-18 --strip-all -o "$B/check.elf" "$B/ProsperoTorrent-check.elf"
# a payload is a position independent x86-64 ELF that names its system modules
llvm-readelf-18 -h -d "$B/stripped.elf" > "$B/readelf.txt"
grep -q "DYN" "$B/readelf.txt" && grep -q "X86-64" "$B/readelf.txt" && grep -q "NEEDED.*libkernel" "$B/readelf.txt" || { echo "error: the result is not a PS5 payload" >&2; exit 1; }
python3 "$ROOT/scripts/package.py" "$B/stripped.elf" "$ROOT/dist" "$B/check.elf"
if [ "$TEST" = 1 ]; then PT_PACKAGE="$ROOT/dist/ProsperoTorrent-homebrew.zip" bash "$ROOT/scripts/test.sh"; fi
echo "done: $ROOT/dist"
