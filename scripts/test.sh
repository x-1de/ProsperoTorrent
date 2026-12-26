#!/usr/bin/env bash
# Builds the PC version and runs all tests. Every integration test is a separate
# process with its own ports, folders and time limit, so they run side by side.
#   test.sh [--sanitize] [--no-build]
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK="${PT_WORK:-$ROOT/.work}"
B="$WORK/build-host"; OPT=(-DPT_SANITIZE=OFF); BUILD=1
for a in "$@"; do case "$a" in
  --sanitize) B="$WORK/build-asan"; OPT=(-DPT_SANITIZE=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo) ;;
  --no-build) BUILD=0 ;;
  *) echo "unknown option $a" >&2; exit 2 ;;
esac; done
if [ $BUILD = 1 ]; then
  cmake -S "$ROOT" -B "$B" -G Ninja -DPT_WORK="$WORK" -DCMAKE_C_COMPILER=clang-18 -DCMAKE_CXX_COMPILER=clang++-18 "${OPT[@]}" > /dev/null
  ninja -C "$B" -j"${PT_JOBS:-$(nproc)}" | tail -n 15
fi
ELF="$WORK/build-ps5/ProsperoTorrent.elf"; EXTRA=()
[ -f "$ELF" ] && { export PT_PS5_ELF="$ELF"; EXTRA=(--elf "$ELF"); }
export UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
mapfile -t names < <(awk '/^class /{c=$2; sub(/\(.*/,"",c)} /^    def test_/{t=$2; sub(/\(.*/,"",t); print c"."t}' "$ROOT/tests/integration.py")
run() { local n="$1"; shift; local s=$SECONDS; local r=0; timeout -k 5 200 "$@" > "$T/$n" 2>&1 || r=$?; echo "$((SECONDS - s))" > "$T/$n.sec"; return $r; }
pids=()
run unit "$B/unit_tests" & pids+=($!)
for c in "${names[@]}"; do run "$c" python3 "$ROOT/tests/integration.py" "$B" "${EXTRA[@]}" "$c" & pids+=($!); done
rc=0; i=0
for n in unit "${names[@]}"; do
  if wait "${pids[$i]}"; then
    if grep -q "OK (skipped" "$T/$n"; then s=SKIP; else s=PASS; fi
    echo "$s $n ($(cat "$T/$n.sec") s) $(grep -a 'assertions:' "$T/$n" || true)"
  else rc=1; echo "FAIL $n ($(cat "$T/$n.sec") s)"; tail -n 30 "$T/$n" | cut -c1-700; fi
  i=$((i + 1))
done
exit $rc
