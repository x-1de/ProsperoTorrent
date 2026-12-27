#!/usr/bin/env bash
# Runs a command in the pinned build container. Dependencies and build output live
# in a named volume, which is far faster than a Windows bind mount. Temporary files stay
# in memory: a busy disk would otherwise make the timed tests fail.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && (pwd -W 2>/dev/null || pwd))"
MSYS_NO_PATHCONV=1 exec docker run --rm --tmpfs /tmp:exec,size=5g -v "$ROOT:/src" -v prosperotorrent-work:/work \
  -e PT_WORK=/work -e PT_JOBS="${PT_JOBS:-8}" ${PT_DOCKER_ARGS:-} prosperotorrent-build:1 "$@"
