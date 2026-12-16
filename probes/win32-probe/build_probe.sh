#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_DIR="${1:-$SCRIPT_DIR/../../build/probes}"
mkdir -p "$OUT_DIR"

build_target() {
    local prefix="$1"
    local suffix="$2"
    local cc="${prefix}-gcc"
    if ! command -v "$cc" >/dev/null 2>&1; then
        echo "SKIP: $cc not found" >&2
        return 2
    fi
    local out="$OUT_DIR/wv-win32-probe-${suffix}.exe"
    rm -f "$out"
    "$cc" -O2 -Wall -Wextra -Werror \
        -D_WIN32_WINNT=0x0600 -D__USE_MINGW_ANSI_STDIO=1 \
        -mconsole -static-libgcc \
        "$SCRIPT_DIR/wv_win32_probe.c" \
        -o "$out" -lshell32 -luser32
    echo "BUILT: $out ($(stat -c%s "$out") bytes)"
}

built_any=0
for spec in "i686-w64-mingw32:x86" "x86_64-w64-mingw32:x64"; do
    prefix="${spec%%:*}"
    suffix="${spec##*:}"
    rc=0
    build_target "$prefix" "$suffix" || rc=$?
    if [[ "$rc" -eq 0 ]]; then
        built_any=1
    elif [[ "$rc" -ne 2 ]]; then
        exit "$rc"
    fi
done

if [[ "$built_any" -eq 0 ]]; then
    echo "ERROR: no MinGW-w64 cross compiler found" >&2
    exit 1
fi
