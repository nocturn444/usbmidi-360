#!/usr/bin/env bash
# Builds usbmidi-360's Xbox 360 console package on Linux:
#   - xsdk GCC toolchain (powerpc-xsdk-elf)
#   - libxsdk.a
#   - default.xex + usbmidi_360.xex (CMake + Ninja, USBMIDI_TARGET=CONSOLE)
#   - package_manifest.txt (compatible with tools/deploy/install_ftp.py)
#
# Usage:
#   tools/ci/build_console.sh --tools-only
#   tools/ci/build_console.sh [dist_dir]
#
# Default dist_dir: dist/usbmidi-360
# Environment (optional):
#   CI_CACHE   where xsdk-gcc lives (default ~/.cache/usbmidi-360-ci)
#   JOBS       parallel jobs (default: nproc)
set -euo pipefail

TOOLS_ONLY=0
if [[ ${1:-} == --tools-only && $# -eq 1 ]]; then
    TOOLS_ONLY=1
elif [[ $# -gt 1 || ${1:-} == -* ]]; then
    echo "usage: $0 [dist_dir] | $0 --tools-only" >&2
    exit 2
fi

ROOT=$(cd -- "$(dirname -- "$0")/../.." && pwd)
if [[ $TOOLS_ONLY == 0 ]]; then
    RAW_OUT=${1:-$ROOT/dist/usbmidi-360}
    mkdir -p "$RAW_OUT"
    OUT_DIR=$(cd -- "$RAW_OUT" && pwd)
fi

CI_CACHE=${CI_CACHE:-$HOME/.cache/usbmidi-360-ci}
JOBS=${JOBS:-$(nproc)}

XSDK_URL=https://github.com/xenosworks/xsdk.git
XSDK_COMMIT=$(grep -E '^[0-9a-fA-F]{40}$' "$ROOT/XSDK_VERSION" | head -n 1 | tr -d '[:space:]')
if [[ -z $XSDK_COMMIT ]]; then
    XSDK_COMMIT=$(sed -n 2p "$ROOT/XSDK_VERSION" | tr -d '[:space:]')
fi
[[ -n $XSDK_COMMIT ]] || { echo "could not read commit from $ROOT/XSDK_VERSION" >&2; exit 1; }

XSDK=$CI_CACHE/xsdk
TOOLCHAIN=$CI_CACHE/xsdk-gcc
BUILD=$ROOT/build/ci
mkdir -p "$CI_CACHE" "$BUILD"

step() { echo; echo "== $* ($(date -u +%H:%M:%S))"; }

checkout() {
    local url=$1 dir=$2 commit=$3
    if [[ ! -d $dir/.git ]]; then
        rm -rf "$dir"
        git init -q "$dir"
        git -C "$dir" remote add origin "$url"
    fi
    if [[ $(git -C "$dir" rev-parse -q --verify HEAD 2>/dev/null || true) != "$commit" ]]; then
        git -C "$dir" fetch -q --depth 1 origin "$commit"
        git -C "$dir" checkout -q --force "$commit"
    fi
}

step "xsdk $XSDK_COMMIT"
checkout "$XSDK_URL" "$XSDK" "$XSDK_COMMIT"

step "xsdk toolchain (GCC for powerpc-xsdk-elf) in $TOOLCHAIN"
TOOLCHAIN_HASH=$(git -C "$XSDK" rev-parse HEAD:tools/toolchain 2>/dev/null || echo "$XSDK_COMMIT")
STAMP=$TOOLCHAIN/.built-for-$TOOLCHAIN_HASH
if [[ -x $TOOLCHAIN/bin/powerpc-xsdk-elf-gcc && ( -f $STAMP || -f $TOOLCHAIN/.built-for-2c4599b31066efcf67be099673287fbec786ef14 ) ]]; then
    touch "$STAMP"
    echo "cached: $("$TOOLCHAIN/bin/powerpc-xsdk-elf-gcc" --version | head -1)"
else
    WORK=$CI_CACHE/xsdk-gcc-work
    if ! (cd "$XSDK" && PREFIX="$TOOLCHAIN" WORK="$WORK" JOBS="$JOBS" bash tools/toolchain/build.sh); then
        echo "toolchain build failed; last lines of each log:" >&2
        for f in "$WORK"/logs/*; do [[ -f $f ]] || continue; echo "--- $f" >&2; tail -n 40 "$f" >&2; done
        exit 1
    fi
    rm -rf "$WORK"
    touch "$STAMP"
fi

step "xsdk (libxsdk.a)"
make -C "$XSDK" -j"$JOBS" TOOLCHAIN="$TOOLCHAIN/bin/powerpc-xsdk-elf-" >"$BUILD/xsdk_make.log" 2>&1 \
    || { tail -n 60 "$BUILD/xsdk_make.log" >&2; exit 1; }
tail -n 3 "$BUILD/xsdk_make.log"

if [[ $TOOLS_ONLY == 1 ]]; then
    step "tools ready in $CI_CACHE"
    exit 0
fi

step "usbmidi_monitor.xex + usbmidi_360.xex (USBMIDI_TARGET=CONSOLE)"
XEX_BUILD=$BUILD/console
cmake -S "$ROOT" -B "$XEX_BUILD" -G Ninja \
    -DUSBMIDI_TARGET=CONSOLE \
    -DCMAKE_TOOLCHAIN_FILE="$XSDK/cmake/xsdk.cmake" \
    -DXSDK_TOOLCHAIN="$TOOLCHAIN" \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build "$XEX_BUILD" --target usbmidi_monitor -j "$JOBS"
cmake --build "$XEX_BUILD" --target usbmidi_360_xex -j "$JOBS"

XEX=$XEX_BUILD/usbmidi_monitor.xex
if [[ ! -f $XEX ]]; then
    XEX=$(find "$XEX_BUILD" -maxdepth 3 -name usbmidi_monitor.xex | head -n 1 || true)
fi
[[ -f ${XEX:-} ]] || { echo "no usbmidi_monitor.xex after the build" >&2; exit 1; }

PLUGIN_XEX=$XEX_BUILD/usbmidi_360.xex
if [[ ! -f $PLUGIN_XEX ]]; then
    PLUGIN_XEX=$(find "$XEX_BUILD" -maxdepth 3 -name usbmidi_360.xex | head -n 1 || true)
fi
[[ -f ${PLUGIN_XEX:-} ]] || { echo "no usbmidi_360.xex after the build" >&2; exit 1; }

PLUGIN_SIZE=$(stat -c%s "$PLUGIN_XEX")
echo "usbmidi_360.xex size: $PLUGIN_SIZE bytes"
if (( PLUGIN_SIZE >= 262144 )); then
    echo "usbmidi_360.xex too large ($PLUGIN_SIZE >= 262144 bytes; must stay clear of 0x91480000)" >&2
    exit 1
fi

step "package ($OUT_DIR)"
cp -f "$XEX" "$OUT_DIR/default.xex"
cp -f "$PLUGIN_XEX" "$OUT_DIR/usbmidi_360.xex"
python3 - "$OUT_DIR" <<'PY'
import sys, zlib
from pathlib import Path

out = Path(sys.argv[1])
lines = [
    "# usbmidi-360 package v1",
    "# name=USB-MIDI 360",
    "# identity=usbmidi-360",
    "# save_dir=save",
]
files = sorted(
    (p for p in out.rglob("*") if p.is_file() and p.name not in ("package_manifest.txt", "default.log")),
    key=lambda p: p.relative_to(out).as_posix().lower(),
)
for p in files:
    rel = p.relative_to(out).as_posix()
    crc = 0
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            crc = zlib.crc32(chunk, crc)
    lines.append(f"{p.stat().st_size} {crc & 0xFFFFFFFF:08X} {rel}")
(out / "package_manifest.txt").write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
print(f"wrote {len(files)} entries to {out / 'package_manifest.txt'}")
PY

step "done"
echo "folder: $OUT_DIR"
sha256sum "$OUT_DIR/default.xex" "$OUT_DIR/usbmidi_360.xex"
if [[ -n ${GITHUB_OUTPUT:-} ]]; then
    echo "folder=$OUT_DIR" >>"$GITHUB_OUTPUT"
fi
