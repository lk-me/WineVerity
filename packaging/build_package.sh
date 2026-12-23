#!/usr/bin/env bash
set -euo pipefail
umask 022

# WineVerity build & packaging script.
# By default on amd64, builds against Debian 10 (buster, glibc <= 2.28, Qt 5.11.3)
# following ExeHarbor's Debian 10 compatibility scheme:
#   - conda-forge GCC/G++ C++17 + sysroot_linux-64=2.28 + patchelf
#   - official Debian 10 Qt 5.11.3 + XCB sysroot
#   - private /usr/lib/wineverity/cxx/{libstdc++.so.6,libgcc_s.so.1} with patchelf RPATH
#   - mandatory GLIBC <= 2.28 & Qt5-only ELF verification gate
#   - outputs: .deb (+ .sha256), portable .tar.gz (+ .sha256), executable WineVerity.desktop

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="$(sed -nE 's/^project\(WineVerity VERSION ([^ ]+) .*$/\1/p' "${ROOT_DIR}/CMakeLists.txt")"
test -n "${VERSION}"
ARCH="$(dpkg --print-architecture)"

TARGET_ABI=""
SDK_DIR="${WINEVERITY_DEBIAN10_SDK:-$HOME/.cache/wineverity/debian10-sdk}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --target)
            TARGET_ABI="${2:-}"
            shift 2
            ;;
        --debian10)
            TARGET_ABI="debian10"
            shift
            ;;
        --host-abi)
            TARGET_ABI="host"
            shift
            ;;
        --sdk)
            SDK_DIR="${2:-}"
            shift 2
            ;;
        -h|--help)
            cat <<EOF
Usage: ${0##*/} [--debian10 | --host-abi | --target <debian10|host>] [--sdk <DIR>]
Defaults to --debian10 (glibc <= 2.28, Qt 5.11.3) on amd64, and --host-abi on other architectures.
EOF
            exit 0
            ;;
        *)
            printf 'Unknown option: %s\n' "$1" >&2
            exit 2
            ;;
    esac
done

if [[ -z "${TARGET_ABI}" ]]; then
    if [[ "${ARCH}" == "amd64" ]]; then
        TARGET_ABI="debian10"
    else
        TARGET_ABI="host"
    fi
fi

if [[ "${TARGET_ABI}" != "debian10" && "${TARGET_ABI}" != "host" ]]; then
    printf 'Unsupported --target: %s (expected debian10 or host)\n' "${TARGET_ABI}" >&2
    exit 2
fi
if [[ "${TARGET_ABI}" == "debian10" && "${ARCH}" != "amd64" ]]; then
    printf 'Debian 10 cross-compat build currently targets amd64 (host is %s); use --host-abi.\n' "${ARCH}" >&2
    exit 2
fi

DIST_DIR="${ROOT_DIR}/dist"
STAGE_DEB="${ROOT_DIR}/build/pkg-stage-deb"
PORTABLE_NAME="wineverity-${VERSION}-linux-${ARCH}"
PORTABLE_DIR="${DIST_DIR}/${PORTABLE_NAME}"
DEB_OUT="${DIST_DIR}/wineverity_${VERSION}_${ARCH}.deb"
TAR_OUT="${DIST_DIR}/${PORTABLE_NAME}.tar.gz"
PRIVATE_DIR="/usr/lib/wineverity"

if [[ "${TARGET_ABI}" == "debian10" ]]; then
    BUILD_DIR="${ROOT_DIR}/build/debian10-release"
    echo "=== [0/7] Ensuring Debian 10 (glibc <= 2.28, Qt 5.11.3) SDK is ready ==="
    bash "${ROOT_DIR}/packaging/prepare_debian10_sdk.sh" "${SDK_DIR}"
    PATCHELF="${SDK_DIR}/toolchain/bin/patchelf"
    STRIP_BIN="${SDK_DIR}/toolchain/bin/x86_64-conda-linux-gnu-strip"
    test -x "${PATCHELF}"
    test -x "${STRIP_BIN}"
else
    BUILD_DIR="${ROOT_DIR}/build/release"
    STRIP_BIN="strip"
fi

echo "=== [1/7] Configuring & building WineVerity v${VERSION} (${ARCH}, target=${TARGET_ABI}) ==="
CMAKE_ARGS=(
    -S "${ROOT_DIR}"
    -B "${BUILD_DIR}"
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_INSTALL_PREFIX=/usr
    -DWINEVERITY_BUILD_GUI=ON
    -DWINEVERITY_ENABLE_XCB=ON
    -DBUILD_TESTING=OFF
)
if [[ "${TARGET_ABI}" == "debian10" ]]; then
    CMAKE_ARGS+=(
        -DCMAKE_TOOLCHAIN_FILE="${ROOT_DIR}/packaging/debian10_toolchain.cmake"
        -DWINEVERITY_DEBIAN10_SDK="${SDK_DIR}"
    )
fi
cmake "${CMAKE_ARGS[@]}"
cmake --build "${BUILD_DIR}" -j"$(nproc)"

echo "=== [2/7] Ensuring cross-compiled Win32 probes exist and are up to date ==="
if [[ ! -f "${ROOT_DIR}/build/fixtures/wv-win32-probe-x86.exe" \
      || ! -f "${ROOT_DIR}/build/fixtures/wv-win32-probe-x64.exe" \
      || "${ROOT_DIR}/src/probes/win32_probe/wv_win32_probe.c" -nt "${ROOT_DIR}/build/fixtures/wv-win32-probe-x86.exe" ]]; then
    if command -v i686-w64-mingw32-gcc >/dev/null 2>&1; then
        bash "${ROOT_DIR}/tests/fixtures/win32_gui/build_fixtures.sh"
    else
        echo "WARN: MinGW not installed; packaging without optional Win32 probes"
    fi
fi

echo "=== [3/7] Auto-generating Apple-style SVG & multi-size hicolor PNG icons ==="
if [[ "${TARGET_ABI}" == "debian10" ]]; then
    LD_LIBRARY_PATH="${SDK_DIR}/toolchain/lib${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}" \
        python3 "${ROOT_DIR}/scripts/generate_icons.py" \
        --out-dir "${ROOT_DIR}/assets/icons" \
        --qt-renderer "${BUILD_DIR}/src/gui/wineverity"
else
    python3 "${ROOT_DIR}/scripts/generate_icons.py" \
        --out-dir "${ROOT_DIR}/assets/icons" \
        --qt-renderer "${BUILD_DIR}/src/gui/wineverity"
fi

chmod 0755 "${ROOT_DIR}/packaging/wineverity.desktop"
if command -v desktop-file-validate >/dev/null 2>&1; then
    desktop-file-validate "${ROOT_DIR}/packaging/wineverity.desktop"
fi

echo "=== [4/7] Staging Debian package root & applying Debian 10 ABI compatibility ==="
rm -rf "${STAGE_DEB}" "${PORTABLE_DIR}"
mkdir -p "${STAGE_DEB}/DEBIAN" "${STAGE_DEB}/usr/share/doc/wineverity" "${DIST_DIR}"

DESTDIR="${STAGE_DEB}" cmake --install "${BUILD_DIR}"
chmod 0755 "${STAGE_DEB}/usr/share/applications/wineverity.desktop"

GUI_BIN="${STAGE_DEB}/usr/bin/wineverity"
CLI_BIN="${STAGE_DEB}/usr/bin/wineverity-cli"
DOCS_DIR="${STAGE_DEB}/usr/share/doc/wineverity"

# Verify Qt 5 only linkage (same gate as ExeHarbor scripts/package-debian)
readelf -d "${GUI_BIN}" | grep -Fq '[libQt5Widgets.so.5]'
for bin in "${GUI_BIN}" "${CLI_BIN}"; do
    readelf -d "${bin}" | grep -Fq '[libQt5Core.so.5]'
    if readelf -d "${bin}" | grep -Fq '[libQt6'; then
        printf '%s must link Qt 5 only (found Qt 6).\n' "${bin}" >&2
        exit 1
    fi
done

check_glibc() {
    local file=$1 highest
    highest=$(readelf --version-info "$file" |
        sed -nE 's/.*Name: GLIBC_([0-9.]+).*/\1/p' | sort -V | tail -1)
    if [[ -n $highest && $(printf '2.28\n%s\n' "$highest" | sort -V | tail -1) != 2.28 ]]; then
        printf 'FAIL: %s requires GLIBC_%s, newer than Debian 10 (2.28).\n' "$file" "$highest" >&2
        exit 1
    fi
    printf '  [OK] %-58s max GLIBC: %s\n' "${file##*/}" "${highest:-none}"
}

if [[ "${TARGET_ABI}" == "debian10" ]]; then
    CXX_DIR="${STAGE_DEB}${PRIVATE_DIR}/cxx"
    mkdir -p "${CXX_DIR}"
    for soname in libstdc++.so.6 libgcc_s.so.1; do
        install -m 755 "${SDK_DIR}/toolchain/lib/${soname}" "${CXX_DIR}/${soname}"
        "${PATCHELF}" --force-rpath --set-rpath '$ORIGIN' "${CXX_DIR}/${soname}"
    done
    for bin in "${GUI_BIN}" "${CLI_BIN}"; do
        "${PATCHELF}" --force-rpath --set-rpath "${PRIVATE_DIR}/cxx" "${bin}"
    done

    # Record toolchain provenance & licenses (matching ExeHarbor scripts/package-debian)
    mkdir -p "${DOCS_DIR}/runtime-licenses"
    if [[ -d "${SDK_DIR}/toolchain/conda-meta" ]] && command -v jq >/dev/null 2>&1; then
        for record in "${SDK_DIR}"/toolchain/conda-meta/*.json; do
            cache=$(jq -r '.link.source // empty' "$record")
            if [[ -n "$cache" && -d "$cache/info/licenses" ]]; then
                cp -a "$cache/info/licenses" "${DOCS_DIR}/runtime-licenses/${record##*/}"
            fi
            jq -r 'select(((.url // "")|startswith("https://")) and .sha256) | [.name, .version, .build, .url, .sha256] | @tsv' "$record"
        done | sort > "${DOCS_DIR}/runtime-packages.tsv"
    fi
    if [[ -f "${SDK_DIR}/debian10-sysroot-packages.tsv" ]]; then
        install -m 644 "${SDK_DIR}/debian10-sysroot-packages.tsv" "${DOCS_DIR}/debian10-sysroot-packages.tsv"
    fi

    echo "=== [5/7] Enforcing GLIBC <= 2.28 compatibility gate on all staged ELFs ==="
    for elf in "${GUI_BIN}" "${CLI_BIN}" "${CXX_DIR}/libstdc++.so.6" "${CXX_DIR}/libgcc_s.so.1"; do
        check_glibc "${elf}"
    done
else
    echo "=== [5/7] Skipping Debian 10 GLIBC gate (target=${TARGET_ABI}) ==="
fi

"${STRIP_BIN}" --strip-unneeded "${GUI_BIN}" "${CLI_BIN}"

INSTALLED_KB="$(du -sk "${STAGE_DEB}/usr" | awk '{print $1}')"
cat > "${STAGE_DEB}/DEBIAN/control" <<EOF
Package: wineverity
Version: ${VERSION}
Section: devel
Priority: optional
Architecture: ${ARCH}
Installed-Size: ${INSTALLED_KB}
Maintainer: WineVerity Project <dev@wineverity.local>
Depends: libc6 (>= 2.28), libstdc++6, libqt5core5a (>= 5.11) | libqt5core5t64, libqt5gui5 (>= 5.11) | libqt5gui5t64, libqt5widgets5 (>= 5.11) | libqt5widgets5t64, libqt5network5 (>= 5.11) | libqt5network5t64, libxcb1, libxcb-ewmh2, libxcb-icccm4, libxcb-image0, libxcb-xtest0, bubblewrap, xvfb, openbox, xclip, unzip, dpkg, desktop-file-utils, hicolor-icon-theme
Recommends: xserver-xephyr, x11vnc, tesseract-ocr, tesseract-ocr-chi-sim, ffmpeg, poppler-utils, wine
Homepage: https://github.com/lk-me/WineVerity
Description: Automated verification workbench for Windows apps under Wine
 WineVerity provides an Apple-styled Qt5 desktop workbench and headless CLI for
 static package analysis, isolated bwrap/Xvfb/Xephyr testing, bounded stress
 replay, product requirement coverage, Wine API diagnostic tracing, and
 cross-environment parity comparison. Built for Debian 10 (glibc >= 2.28) and newer.
EOF

cat > "${STAGE_DEB}/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database -q /usr/share/applications || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
fi
exit 0
EOF

cat > "${STAGE_DEB}/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database -q /usr/share/applications || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
fi
exit 0
EOF
chmod 0755 "${STAGE_DEB}/DEBIAN/postinst" "${STAGE_DEB}/DEBIAN/postrm"

(cd "${STAGE_DEB}" && find usr -type f -print0 | sort -z | xargs -0 md5sum > DEBIAN/md5sums)
dpkg-deb --root-owner-group -Zxz -z3 --threads-max=4 --build "${STAGE_DEB}" "${DEB_OUT}"
(cd "${DIST_DIR}" && sha256sum "${DEB_OUT##*/}" > "${DEB_OUT##*/}.sha256")

echo "=== [6/7] Building portable release bundle & executable WineVerity.desktop ==="
mkdir -p "${PORTABLE_DIR}"
cp -a "${STAGE_DEB}/usr/." "${PORTABLE_DIR}/"

if [[ "${TARGET_ABI}" == "debian10" ]]; then
    # Bundle Debian 10's small libxcb-xtest fallback in portable mode so systems
    # lacking libxcb-xtest0 can launch the portable bundle without root/apt.
    COMPAT_DIR="${PORTABLE_DIR}/lib/wineverity/compat"
    mkdir -p "${COMPAT_DIR}"
    for xcb_lib in libxcb-xtest.so.0 libxcb-ewmh.so.2 libxcb-icccm.so.4 libxcb-image.so.0 libxcb-shm.so.0 libxcb-util.so.0; do
        src_lib="${SDK_DIR}/buster-sysroot/usr/lib/x86_64-linux-gnu/${xcb_lib}"
        if [[ -e "${src_lib}" ]]; then
            real_lib="$(realpath -e "${src_lib}")"
            install -m 755 "${real_lib}" "${COMPAT_DIR}/${xcb_lib}"
            check_glibc "${COMPAT_DIR}/${xcb_lib}"
        fi
    done
    # Use RPATH for private cxx (always takes precedence over old system libstdc++6),
    # and relative path for compat fallback libraries.
    for bin in "${PORTABLE_DIR}/bin/wineverity" "${PORTABLE_DIR}/bin/wineverity-cli"; do
        "${PATCHELF}" --force-rpath --set-rpath '$ORIGIN/../lib/wineverity/cxx:$ORIGIN/../lib/wineverity/compat' "${bin}"
    done
fi

PORTABLE_DESKTOP="${DIST_DIR}/WineVerity.desktop"
cat > "${PORTABLE_DESKTOP}" <<EOF
[Desktop Entry]
Version=1.0
Type=Application
Name=WineVerity
Name[zh_CN]=WineVerity 自动化验证工作台
GenericName=Wine Application Verification Workbench
GenericName[zh_CN]=Wine 应用自动化验证工作台
Comment=Automated verification, fixed stress replay, and cross-environment parity diff for Wine applications
Comment[zh_CN]=面向 Wine 下 Windows 应用的自动化验证、离线固定压测与跨环境对比工作台
Exec="${PORTABLE_DIR}/bin/wineverity" %F
Icon=${PORTABLE_DIR}/share/pixmaps/wineverity.png
Path=${PORTABLE_DIR}
Terminal=false
Categories=Development;Qt;
Keywords=Wine;Verification;QA;Testing;Automation;Regression;
Keywords[zh_CN]=Wine;自动化测试;验证;回归;压测;
MimeType=application/vnd.debian.binary-package;
StartupNotify=true
StartupWMClass=wineverity
EOF
chmod 0755 "${PORTABLE_DESKTOP}"
if command -v desktop-file-validate >/dev/null 2>&1; then
    desktop-file-validate "${PORTABLE_DESKTOP}"
fi

cat > "${PORTABLE_DIR}/launch-wineverity.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec "${HERE}/bin/wineverity" "$@"
EOF
chmod 0755 "${PORTABLE_DIR}/launch-wineverity.sh"

tar -C "${DIST_DIR}" -czf "${TAR_OUT}" "${PORTABLE_NAME}"
(cd "${DIST_DIR}" && sha256sum "${TAR_OUT##*/}" > "${TAR_OUT##*/}.sha256")

echo "=== [7/7] Verifying packaged .deb & portable deliverables ==="
dpkg-deb -I "${DEB_OUT}"
(cd "${DIST_DIR}" && sha256sum -c "${DEB_OUT##*/}.sha256")

TMP_VERIFY="$(mktemp -d -t wv-pkg-verify-XXXXXX)"
trap 'rm -rf "${TMP_VERIFY}"' EXIT
dpkg-deb -x "${DEB_OUT}" "${TMP_VERIFY}"
if [[ "${TARGET_ABI}" == "debian10" ]]; then
    LD_LIBRARY_PATH="${TMP_VERIFY}${PRIVATE_DIR}/cxx" \
        QT_QPA_PLATFORM=offscreen "${TMP_VERIFY}/usr/bin/wineverity" --version
    LD_LIBRARY_PATH="${TMP_VERIFY}${PRIVATE_DIR}/cxx" \
        "${TMP_VERIFY}/usr/bin/wineverity-cli" --version
    LD_LIBRARY_PATH="${TMP_VERIFY}${PRIVATE_DIR}/cxx" \
        QT_QPA_PLATFORM=offscreen "${TMP_VERIFY}/usr/bin/wineverity" --export-icon 64 "${TMP_VERIFY}/icon_check.png"
    # Verify portable binary works directly using its relative $ORIGIN RPATH (no LD_LIBRARY_PATH!)
    QT_QPA_PLATFORM=offscreen "${PORTABLE_DIR}/bin/wineverity" --version
    "${PORTABLE_DIR}/bin/wineverity-cli" --version
else
    QT_QPA_PLATFORM=offscreen "${TMP_VERIFY}/usr/bin/wineverity" --version
    "${TMP_VERIFY}/usr/bin/wineverity-cli" --version
    QT_QPA_PLATFORM=offscreen "${TMP_VERIFY}/usr/bin/wineverity" --export-icon 64 "${TMP_VERIFY}/icon_check.png"
fi
test -s "${TMP_VERIFY}/icon_check.png"
test -x "${TMP_VERIFY}/usr/share/applications/wineverity.desktop"
test -f "${TMP_VERIFY}/usr/share/icons/hicolor/256x256/apps/wineverity.png"
test -f "${TMP_VERIFY}/usr/share/icons/hicolor/scalable/apps/wineverity.svg"
test -f "${TMP_VERIFY}/usr/share/wineverity/profiles/action_registry.json"

rm -rf "${STAGE_DEB}"
echo ""
echo "PACKAGE BUILD COMPLETE (target=${TARGET_ABI}):"
echo "  DEB      : ${DEB_OUT}"
echo "  SHA256   : ${DEB_OUT}.sha256"
echo "  TAR.GZ   : ${TAR_OUT}"
echo "  DESKTOP  : ${PORTABLE_DESKTOP} (executable, chmod 0755)"
echo "  PORTABLE : ${PORTABLE_DIR}"
