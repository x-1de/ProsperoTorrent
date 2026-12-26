#!/usr/bin/env bash
# Fetches and builds the pinned dependencies into $PT_WORK (default: .work).
#   install-deps.sh            everything
#   install-deps.sh apt        Ubuntu packages (needs sudo; WSL/bare Ubuntu only)
#   install-deps.sh fetch|sdk|openssl|libtorrent-host|libtorrent-ps5
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK="${PT_WORK:-$ROOT/.work}"
JOBS="${PT_JOBS:-$(nproc)}"
source "$ROOT/scripts/versions.lock"
DL="$WORK/downloads"; SRC="$WORK/src"; STAMP="$WORK/stamps"
SDK="$WORK/ps5-payload-sdk"; PS5="$WORK/ps5"; HOST="$WORK/host"
mkdir -p "$DL" "$SRC" "$STAMP"

die() { echo "error: $*" >&2; exit 1; }
# done_stamp name key...: true when the step already ran with the same inputs
done_stamp() { [ -f "$STAMP/$1" ] && [ "$(cat "$STAMP/$1")" = "${*:2}" ]; }
set_stamp() { echo "${*:2}" > "$STAMP/$1"; }

get() { # file sha256 url
  local out="$DL/$1" want="$2" url="$3" have
  if [ ! -f "$out" ]; then
    curl -fsSL --retry 4 --retry-all-errors --connect-timeout 20 -o "$out.part" "$url" || die "download failed: $url"
    mv "$out.part" "$out"
  fi
  have="$(sha256sum "$out" | cut -d' ' -f1)"
  [ -n "$want" ] || die "no pinned checksum for $1 (got $have)"
  [ "$have" = "$want" ] || { rm -f "$out"; die "checksum mismatch for $1: expected $want, got $have"; }
}

fetch() {
  local b="${BOOST_VERSION//./_}" pids=() p rc=0
  get sdk.zip "$SDK_ZIP_SHA256" "https://github.com/ps5-payload-dev/sdk/releases/download/$SDK_ZIP_VERSION/ps5-payload-sdk.zip" & pids+=($!)
  get libtorrent.tar.gz "$LIBTORRENT_SHA256" "https://github.com/arvidn/libtorrent/releases/download/v$LIBTORRENT_VERSION/libtorrent-rasterbar-$LIBTORRENT_VERSION.tar.gz" & pids+=($!)
  get boost.tar.gz "$BOOST_SHA256" "https://archives.boost.io/release/$BOOST_VERSION/source/boost_$b.tar.gz" & pids+=($!)
  get openssl.tar.gz "$OPENSSL_SHA256" "https://github.com/openssl/openssl/releases/download/openssl-$OPENSSL_VERSION/openssl-$OPENSSL_VERSION.tar.gz" & pids+=($!)
  get httplib.h "$HTTPLIB_SHA256" "https://raw.githubusercontent.com/yhirose/cpp-httplib/v$HTTPLIB_VERSION/httplib.h" & pids+=($!)
  get json.hpp "$JSON_SHA256" "https://github.com/nlohmann/json/releases/download/v$JSON_VERSION/json.hpp" & pids+=($!)
  get miniz.zip "$MINIZ_SHA256" "https://github.com/richgel999/miniz/releases/download/$MINIZ_VERSION/miniz-$MINIZ_VERSION.zip" & pids+=($!)
  get doctest.tar.gz "$DOCTEST_SHA256" "https://github.com/doctest/doctest/releases/download/v$DOCTEST_VERSION/doctest-v$DOCTEST_VERSION.tar.gz" & pids+=($!)
  get cacert.pem "$CACERT_SHA256" "https://curl.se/ca/cacert-$CACERT_DATE.pem" & pids+=($!)
  if [ ! -d "$SRC/sdk/.git" ]; then git init -q "$SRC/sdk"; fi
  ( cd "$SRC/sdk" && { git cat-file -e "$SDK_COMMIT^{commit}" 2>/dev/null ||
      git fetch -q --depth 1 https://github.com/ps5-payload-dev/sdk "$SDK_COMMIT"; } && git checkout -q -f "$SDK_COMMIT" ) & pids+=($!)
  for p in "${pids[@]}"; do wait "$p" || rc=1; done
  [ "$rc" = 0 ] || die "some downloads failed"

  mkdir -p "$WORK/include"
  cp "$DL/httplib.h" "$DL/json.hpp" "$WORK/include/"
  if ! done_stamp unpack "$BOOST_SHA256 $LIBTORRENT_SHA256 $OPENSSL_SHA256 $MINIZ_SHA256 $DOCTEST_SHA256"; then
    rm -rf "$SRC"/{libtorrent-*,openssl-*,boost_*,miniz,doctest}
    tar xzf "$DL/libtorrent.tar.gz" -C "$SRC" & tar xzf "$DL/openssl.tar.gz" -C "$SRC" &
    tar xzf "$DL/boost.tar.gz" -C "$SRC" "boost_$b/boost" "boost_$b/LICENSE_1_0.txt" & mkdir -p "$SRC/doctest" && tar xzf "$DL/doctest.tar.gz" -C "$SRC/doctest" &
    unzip -q -o "$DL/miniz.zip" -d "$SRC/miniz" &
    wait
    find "$SRC/doctest" -path "*/doctest/doctest.h" | head -1 | xargs -I{} cp {} "$WORK/include/doctest.h"
    set_stamp unpack "$BOOST_SHA256 $LIBTORRENT_SHA256 $OPENSSL_SHA256 $MINIZ_SHA256 $DOCTEST_SHA256"
  fi
}

sdk() {
  done_stamp sdk "$SDK_ZIP_SHA256 $SDK_COMMIT" && return
  rm -rf "$SDK" && unzip -q "$DL/sdk.zip" -d "$WORK"
  make -C "$SRC/sdk" -j"$JOBS" DESTDIR="$SDK" install > "$WORK/sdk.log" 2>&1 || { tail -30 "$WORK/sdk.log"; die "SDK build failed"; }
  set_stamp sdk "$SDK_ZIP_SHA256 $SDK_COMMIT"
}

openssl() { # options follow pacbrew-repo's ps5-payload-openssl recipe, minus features we never use
  done_stamp openssl "$OPENSSL_SHA256 $SDK_COMMIT" && return
  ( export PS5_PAYLOAD_SDK="$SDK"; source "$SDK/toolchain/prospero.sh"
    rm -rf "$SRC/openssl-ps5" && cp -r "$SRC/openssl-$OPENSSL_VERSION" "$SRC/openssl-ps5" && cd "$SRC/openssl-ps5"
    ./Configure BSD-x86_64 no-tests no-apps no-docs no-shared no-legacy no-engine no-dso no-quic --prefix="$PS5" --libdir=lib --openssldir=/data/ProsperoTorrent
    make -j"$JOBS" build_sw && make install_sw ) > "$WORK/openssl.log" 2>&1 || { tail -30 "$WORK/openssl.log"; die "OpenSSL build failed"; }
  set_stamp openssl "$OPENSSL_SHA256 $SDK_COMMIT"
}

lt_src() { # target dir: pristine sources plus our patches
  rm -rf "$1" && cp -r "$SRC/libtorrent-rasterbar-$LIBTORRENT_VERSION" "$1"
  local p; for p in "$ROOT"/third_party/patches/libtorrent-*.patch; do [ -e "$p" ] && patch -s -d "$1" -p1 < "$p"; done; return 0
}
lt_key() { echo "$LIBTORRENT_SHA256 $BOOST_SHA256 $(cat "$ROOT"/third_party/patches/libtorrent-*.patch 2>/dev/null | sha256sum | cut -c1-16) v2"; }
LT_OPTS=(-G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DCMAKE_CXX_STANDARD=17 -Ddeprecated-functions=OFF -Dstreaming=OFF -Dwebtorrent=OFF -DBoost_NO_BOOST_CMAKE=ON)

libtorrent_host() {
  done_stamp lt-host "$(lt_key)" && return
  lt_src "$SRC/lt-host"
  { cmake -S "$SRC/lt-host" -B "$WORK/build-lt-host" "${LT_OPTS[@]}" -DCMAKE_C_COMPILER=clang-18 -DCMAKE_CXX_COMPILER=clang++-18 \
      -DBoost_INCLUDE_DIR="$SRC/boost_${BOOST_VERSION//./_}" -DCMAKE_INSTALL_PREFIX="$HOST" &&
    ninja -C "$WORK/build-lt-host" -j"$JOBS" install; } > "$WORK/lt-host.log" 2>&1 || { grep -m20 -E "error|Error" "$WORK/lt-host.log"; die "libtorrent (host) failed"; }
  set_stamp lt-host "$(lt_key)"
}

libtorrent_ps5() {
  done_stamp lt-ps5 "$(lt_key) $SDK_COMMIT" && return
  lt_src "$SRC/lt-ps5"
  { PS5_PAYLOAD_SDK="$SDK" cmake -S "$SRC/lt-ps5" -B "$WORK/build-lt-ps5" "${LT_OPTS[@]}" -DCMAKE_TOOLCHAIN_FILE="$SDK/toolchain/prospero.cmake" \
      -DBoost_INCLUDE_DIR="$SRC/boost_${BOOST_VERSION//./_}" -DCMAKE_INSTALL_PREFIX="$PS5" \
      -DOPENSSL_INCLUDE_DIR="$PS5/include" -DOPENSSL_SSL_LIBRARY="$PS5/lib/libssl.a" -DOPENSSL_CRYPTO_LIBRARY="$PS5/lib/libcrypto.a" &&
    PS5_PAYLOAD_SDK="$SDK" ninja -C "$WORK/build-lt-ps5" -j"$JOBS" -k 20 install; } > "$WORK/lt-ps5.log" 2>&1 || { grep -m30 -E "error|Error" "$WORK/lt-ps5.log"; die "libtorrent (PS5) failed"; }
  set_stamp lt-ps5 "$(lt_key) $SDK_COMMIT"
}

apt_pkgs() { sudo apt-get update && sudo apt-get install -y --no-install-recommends $(grep -v '^#' "$ROOT/scripts/apt-packages.txt"); }

case "${1:-all}" in
  apt) apt_pkgs ;;
  fetch) fetch ;;
  sdk) sdk ;;
  openssl) openssl ;;
  libtorrent-host) libtorrent_host ;;
  libtorrent-ps5) libtorrent_ps5 ;;
  all) fetch; sdk; openssl; libtorrent_host; libtorrent_ps5 ;;
  *) die "unknown step: $1" ;;
esac
