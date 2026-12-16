#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_DIR="${1:-$SCRIPT_DIR/../../../build/fixtures}"
mkdir -p "$OUT_DIR"

build_arch() {
    local prefix="$1"
    local suffix="$2"
    local cc="${prefix}-gcc"
    local windres="${prefix}-windres"
    if ! command -v "$cc" >/dev/null 2>&1 || ! command -v "$windres" >/dev/null 2>&1; then
        echo "SKIP: $cc or $windres not found" >&2
        return 2
    fi
    local res_obj="$OUT_DIR/version-${suffix}.o"
    local exe_out="$OUT_DIR/wv-fixture-gui-${suffix}.exe"
    rm -f "$res_obj" "$exe_out"
    "$windres" "$SCRIPT_DIR/version.rc" -O coff -o "$res_obj"
    "$cc" -O2 -Wall -Wextra -Werror \
        -D__USE_MINGW_ANSI_STDIO=1 \
        -mwindows -static-libgcc \
        "$SCRIPT_DIR/fixture_app.c" "$res_obj" \
        -o "$exe_out" -lshell32 -lgdi32 -luser32
    rm -f "$res_obj"
    echo "BUILT: $exe_out ($(stat -c%s "$exe_out") bytes)"
}

built_any=0
for spec in "i686-w64-mingw32:x86" "x86_64-w64-mingw32:x64"; do
    prefix="${spec%%:*}"
    suffix="${spec##*:}"
    rc=0
    build_arch "$prefix" "$suffix" || rc=$?
    if [[ "$rc" -eq 0 ]]; then
        built_any=1
    elif [[ "$rc" -ne 2 ]]; then
        exit "$rc"
    fi
done

if [[ "$built_any" -eq 0 ]]; then
    echo "ERROR: no MinGW cross-compiler available to build fixtures" >&2
    exit 1
fi
