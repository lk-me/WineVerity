#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SRC_DIR="${ROOT_DIR}/tests/wine_native"
OUT_DIR="${1:-${ROOT_DIR}/build/wine_native_tests}"
shift || true
CC="${MINGW_CC:-i686-w64-mingw32-gcc}"

mkdir -p "${OUT_DIR}"

# R6: Accept optional specific local C test files (e.g. tests/wine_native/user32_menu_focus_test.c)
# so change-driven regression runs ONLY the selected Wine C tests rather than always running all.
SELECTED_TESTS=()
if [[ $# -gt 0 ]]; then
    for arg in "$@"; do
        SELECTED_TESTS+=("$(basename "${arg}")")
    done
else
    SELECTED_TESTS=("user32_menu_focus_test.c" "kernel32_doc_roundtrip_test.c")
fi

BUILT_EXES=()
echo "[1/2] Cross-compiling selected Wine-format C unit test(s) with ${CC}: ${SELECTED_TESTS[*]}"
for test_file in "${SELECTED_TESTS[@]}"; do
    case "${test_file}" in
        user32_menu_focus_test.c)
            "${CC}" -Wall -Wextra -Werror -O2 -I"${SRC_DIR}/include" \
                "${SRC_DIR}/user32_menu_focus_test.c" \
                -o "${OUT_DIR}/user32_menu_focus_test.exe" -luser32 -lgdi32
            BUILT_EXES+=("user32_menu_focus_test.exe")
            ;;
        kernel32_doc_roundtrip_test.c)
            "${CC}" -Wall -Wextra -Werror -O2 -I"${SRC_DIR}/include" \
                "${SRC_DIR}/kernel32_doc_roundtrip_test.c" \
                -o "${OUT_DIR}/kernel32_doc_roundtrip_test.exe" -luser32 -lkernel32
            BUILT_EXES+=("kernel32_doc_roundtrip_test.exe")
            ;;
        *)
            echo "ERROR: Unknown Wine-format C unit test '${test_file}'" >&2
            exit 2
            ;;
    esac
done

if [[ "${RUN_ON_WINE:-1}" == "1" ]]; then
    TMP_PREFIX="$(mktemp -d -t wv-wine-native-XXXXXX)"
    cleanup() {
        WINEPREFIX="${TMP_PREFIX}/prefix" wineserver -k >/dev/null 2>&1 || true
        sleep 0.2
        rm -rf "${TMP_PREFIX}" >/dev/null 2>&1 || true
    }
    trap cleanup EXIT
    export WINEPREFIX="${TMP_PREFIX}/prefix"
    export WINEDEBUG="-all"

    echo "[2/2] Running ${#BUILT_EXES[@]} selected Wine C unit test(s) on real Wine..."
    for exe in "${BUILT_EXES[@]}"; do
        echo "  -> EXECUTED_WINE_C_TEST=${exe}"
        xvfb-run -a wine "${OUT_DIR}/${exe}"
    done
fi

echo "SELECTED NATIVE WINE C UNIT TESTS PASSED (${BUILT_EXES[*]})!"
