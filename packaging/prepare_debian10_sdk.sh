#!/usr/bin/env bash
set -euo pipefail

# Provision a reusable, unprivileged Debian 10 (glibc 2.28 + Qt 5.11.3 + XCB 1.13)
# amd64 cross-compatibility SDK modeled after ExeHarbor's Debian 10 build scheme:
#   - $SDK_DIR/toolchain      : conda-forge GCC/G++ C++17 + sysroot_linux-64=2.28 + patchelf
#   - $SDK_DIR/buster-sysroot : official Debian 10 (buster) Qt 5.11.3 + XCB + X11/GL sysroot
#   - $SDK_DIR/bin/qt5-*      : wrapper scripts invoking Debian 10's moc/uic/rcc/lrelease

SDK_DIR="${1:-${WINEVERITY_DEBIAN10_SDK:-$HOME/.cache/wineverity/debian10-sdk}}"
SDK_STAMP="${SDK_DIR}/.ready-v1"
DEBIAN_MIRROR="${WINEVERITY_DEBIAN10_MIRROR:-https://archive.debian.org/debian}"

if [[ "${WINEVERITY_FORCE_SDK_REFRESH:-0}" != "1" && -f "${SDK_STAMP}" ]]; then
    printf 'Debian 10 SDK ready: %s\n' "${SDK_DIR}"
    exit 0
fi

mkdir -p "${SDK_DIR}/bin" "${SDK_DIR}/downloads/debs" "${SDK_DIR}/buster-sysroot"

# 1. Install micromamba locally inside SDK_DIR (unprivileged)
MICROMAMBA="${SDK_DIR}/bin/micromamba"
if [[ ! -x "${MICROMAMBA}" ]]; then
    echo "=== [SDK 1/4] Downloading micromamba (linux-64) ==="
    tmp_mm="$(mktemp -d)"
    trap 'rm -rf -- "${tmp_mm}"' EXIT
    if curl -fsSL --retry 3 -o "${tmp_mm}/micromamba" \
        "https://github.com/mamba-org/micromamba-releases/releases/latest/download/micromamba-linux-64"; then
        install -m 755 "${tmp_mm}/micromamba" "${MICROMAMBA}"
    else
        curl -fsSL --retry 3 "https://micro.mamba.pm/api/micromamba/linux-64/latest" \
            | tar -C "${tmp_mm}" -xj bin/micromamba
        install -m 755 "${tmp_mm}/bin/micromamba" "${MICROMAMBA}"
    fi
    rm -rf -- "${tmp_mm}"
    trap - EXIT
fi

# 2. Provision conda-forge C++17 toolchain targeting glibc 2.28 + patchelf
if [[ ! -x "${SDK_DIR}/toolchain/bin/x86_64-conda-linux-gnu-g++" || ! -x "${SDK_DIR}/toolchain/bin/patchelf" ]]; then
    echo "=== [SDK 2/4] Creating conda-forge glibc 2.28 C++17 toolchain ==="
    MAMBA_ROOT_PREFIX="${SDK_DIR}/mamba-root" \
        "${MICROMAMBA}" create -y -p "${SDK_DIR}/toolchain" \
        -c conda-forge --override-channels \
        gcc_linux-64 \
        gxx_linux-64 \
        binutils_linux-64 \
        "sysroot_linux-64=2.28" \
        patchelf \
        pkg-config
fi

# Verify toolchain glibc target <= 2.28
SYSROOT_LIBC="${SDK_DIR}/toolchain/x86_64-conda-linux-gnu/sysroot/lib64/libc.so.6"
if [[ ! -e "${SYSROOT_LIBC}" ]]; then
    SYSROOT_LIBC="${SDK_DIR}/toolchain/x86_64-conda-linux-gnu/sysroot/lib/libc.so.6"
fi
test -e "${SYSROOT_LIBC}"
test -f "${SDK_DIR}/toolchain/lib/libstdc++.so.6"
test -f "${SDK_DIR}/toolchain/lib/libgcc_s.so.1"

# 3. Download & extract official Debian 10 (buster) amd64 Qt 5.11.3 + XCB + X11/GL sysroot
echo "=== [SDK 3/4] Downloading & extracting Debian 10 (buster) Qt 5.11.3 + XCB sysroot ==="
python3 - "${SDK_DIR}" "${DEBIAN_MIRROR}" <<'PYEOF'
import gzip
import hashlib
import os
import subprocess
import sys
import urllib.request

sdk_dir = sys.argv[1]
mirror = sys.argv[2].rstrip("/")
dl_dir = os.path.join(sdk_dir, "downloads")
debs_dir = os.path.join(dl_dir, "debs")
sysroot = os.path.join(sdk_dir, "buster-sysroot")
pkg_index_gz = os.path.join(dl_dir, "Packages.gz")

PACKAGES = [
    # Qt 5.11.3 dev + runtime + tools
    "qtbase5-dev",
    "qtbase5-dev-tools",
    "qt5-qmake",
    "qt5-qmake-bin",
    "qtchooser",
    "libqt5core5a",
    "libqt5gui5",
    "libqt5widgets5",
    "libqt5network5",
    "libqt5concurrent5",
    "libqt5test5",
    "libqt5dbus5",
    "libqt5sql5",
    "libqt5xml5",
    "libqt5printsupport5",
    "qttools5-dev-tools",
    "qttools5-dev",
    # XCB dev + runtime (Debian 10 ABI)
    "libxcb1",
    "libxcb1-dev",
    "libxcb-xtest0",
    "libxcb-xtest0-dev",
    "libxcb-ewmh2",
    "libxcb-ewmh-dev",
    "libxcb-icccm4",
    "libxcb-icccm4-dev",
    "libxcb-image0",
    "libxcb-image0-dev",
    "libxcb-shm0",
    "libxcb-shm0-dev",
    "libxcb-util0",
    "libxcb-util0-dev",
    "libxcb-render0",
    "libxcb-render-util0",
    "libxcb-xfixes0",
    "libxcb-shape0",
    "libxcb-randr0",
    "libxcb-sync1",
    "libxcb-xkb1",
    "libxcb-xinerama0",
    "libxcb-xinput0",
    "libxcb-keysyms1",
    "libxcb-glx0",
    # X11 / OpenGL headers & libs required by Qt5Gui/Widgets CMake & linker
    "libxau6",
    "libxau-dev",
    "libxdmcp6",
    "libxdmcp-dev",
    "libbsd0",
    "x11proto-dev",
    "x11proto-core-dev",
    "x11proto-xext-dev",
    "libpthread-stubs0-dev",
    "libx11-6",
    "libx11-dev",
    "libxext6",
    "libxext-dev",
    "libxfixes3",
    "libxfixes-dev",
    "libgl1-mesa-dev",
    "libglvnd-dev",
    "libglvnd-core-dev",
    "libgl1",
    "libglx0",
    "libglx-mesa0",
    "libglapi-mesa",
    "libegl1",
    "libegl1-mesa-dev",
    "libgles2",
    "libgles2-mesa-dev",
    "libopengl0",
    "libglvnd0",
    "mesa-common-dev",
    "libdrm-dev",
    "libdrm2",
    # Non-libc runtime libraries needed by Qt5 tools (moc/uic/rcc/lrelease) & transitive link resolution
    "zlib1g",
    "zlib1g-dev",
    "libdouble-conversion1",
    "libpcre2-16-0",
    "libpcre2-8-0",
    "libpcre3",
    "libicu63",
    "libglib2.0-0",
    "libpng16-16",
    "libharfbuzz0b",
    "libfreetype6",
    "libfontconfig1",
    "libdbus-1-3",
    "libexpat1",
    "libuuid1",
    "libgraphite2-3",
    "libsystemd0",
    "liblzma5",
    "liblz4-1",
    "libgcrypt20",
    "libgpg-error0",
    "libclang1-7",
]

def curl_download(url, dest):
    tmp = dest + ".part"
    subprocess.run(
        ["curl", "-fsSL", "--retry", "5", "--retry-all-errors", "--retry-delay", "2", "-o", tmp, url],
        check=True,
    )
    os.replace(tmp, dest)

def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()

if not os.path.exists(pkg_index_gz):
    index_url = f"{mirror}/dists/buster/main/binary-amd64/Packages.gz"
    print(f"Fetching {index_url} ...")
    curl_download(index_url, pkg_index_gz)

# Parse Packages.gz
wanted = set(PACKAGES)
records = {}
with gzip.open(pkg_index_gz, "rt", encoding="utf-8", errors="replace") as f:
    cur = {}
    for line in f:
        line = line.rstrip("\n")
        if not line:
            pkg = cur.get("Package")
            if pkg in wanted:
                records[pkg] = cur
            cur = {}
        elif not line.startswith(" ") and ":" in line:
            k, v = line.split(":", 1)
            cur[k.strip()] = v.strip()
    if cur.get("Package") in wanted:
        records[cur["Package"]] = cur

# Optional packages that may differ in name are skipped only if explicitly optional
OPTIONAL = {"libclang1-7", "qttools5-dev", "qttools5-dev-tools"}
missing = [p for p in PACKAGES if p not in records and p not in OPTIONAL]
if missing:
    raise SystemExit(f"Missing required Debian 10 packages in Packages.gz: {missing}")

manifest_lines = []
for pkg in PACKAGES:
    rec = records.get(pkg)
    if not rec:
        continue
    rel = rec["Filename"]
    expected_sha = rec["SHA256"]
    ver = rec["Version"]
    url = f"{mirror}/{rel}"
    deb_path = os.path.join(debs_dir, os.path.basename(rel))
    if not os.path.exists(deb_path) or sha256_file(deb_path) != expected_sha:
        print(f"Downloading {pkg} ({ver}) ...")
        curl_download(url, deb_path)
        actual_sha = sha256_file(deb_path)
        if actual_sha != expected_sha:
            raise SystemExit(f"SHA256 mismatch for {pkg}: {actual_sha} != {expected_sha}")
    manifest_lines.append(f"{pkg}\t{ver}\t{url}\t{expected_sha}\n")

# Clean and unpack sysroot cleanly
subprocess.run(["rm", "-rf", sysroot], check=True)
os.makedirs(sysroot, exist_ok=True)
for pkg in PACKAGES:
    rec = records.get(pkg)
    if not rec:
        continue
    deb_path = os.path.join(debs_dir, os.path.basename(rec["Filename"]))
    subprocess.run(["dpkg-deb", "-x", deb_path, sysroot], check=True)

# Rewrite absolute symlinks inside sysroot into relative symlinks so cross-linking
# never escapes to the host /lib or /usr.
rewritten = 0
for dirpath, dirnames, filenames in os.walk(sysroot):
    for name in filenames + dirnames:
        full = os.path.join(dirpath, name)
        if not os.path.islink(full):
            continue
        target = os.readlink(full)
        if target.startswith("/"):
            new_abs = os.path.join(sysroot, target.lstrip("/"))
            rel_target = os.path.relpath(new_abs, dirpath)
            os.unlink(full)
            os.symlink(rel_target, full)
            rewritten += 1

with open(os.path.join(sdk_dir, "debian10-sysroot-packages.tsv"), "w", encoding="utf-8") as mf:
    mf.writelines(sorted(manifest_lines))

print(f"Extracted {len(manifest_lines)} Debian 10 packages into {sysroot} (rewrote {rewritten} absolute symlinks).")
PYEOF

# 4. Create Qt 5.11.3 host-runnable tool wrappers (moc/uic/rcc/lrelease) & Debian multiarch pkg-config wrapper
echo "=== [SDK 4/4] Creating Qt 5.11.3 tool wrappers & verifying moc/uic/rcc ==="
cat > "${SDK_DIR}/bin/pkg-config-debian10" <<EOF
#!/usr/bin/env bash
export PKG_CONFIG_SYSROOT_DIR=""
export PKG_CONFIG_LIBDIR="${SDK_DIR}/buster-sysroot/usr/lib/x86_64-linux-gnu/pkgconfig:${SDK_DIR}/buster-sysroot/usr/share/pkgconfig"
export PKG_CONFIG_PATH=""
exec "${SDK_DIR}/toolchain/bin/pkg-config" --dont-define-prefix "\$@"
EOF
chmod 0755 "${SDK_DIR}/bin/pkg-config-debian10"

BUSTER_LIB="${SDK_DIR}/buster-sysroot/usr/lib/x86_64-linux-gnu:${SDK_DIR}/buster-sysroot/lib/x86_64-linux-gnu:${SDK_DIR}/toolchain/lib"
for tool in moc uic rcc lrelease; do
    real_tool="${SDK_DIR}/buster-sysroot/usr/lib/qt5/bin/${tool}"
    if [[ -x "${real_tool}" ]]; then
        cat > "${SDK_DIR}/bin/qt5-${tool}" <<EOF
#!/usr/bin/env bash
export LD_LIBRARY_PATH="${BUSTER_LIB}\${LD_LIBRARY_PATH:+:\${LD_LIBRARY_PATH}}"
exec "${real_tool}" "\$@"
EOF
        chmod 0755 "${SDK_DIR}/bin/qt5-${tool}"
    fi
done

# Patch Debian 10 Qt5*Config.cmake files to use sysroot-relative paths & our qt5-* wrappers
python3 - "${SDK_DIR}" <<'PYEOF'
import glob
import os
import sys

sdk_dir = sys.argv[1]
sysroot = os.path.join(sdk_dir, "buster-sysroot")
cmake_root = os.path.join(sysroot, "usr", "lib", "x86_64-linux-gnu", "cmake")

# In Debian 10 Qt5CoreConfigExtras.cmake, imported tools point to /usr/lib/qt5/bin/{moc,rcc,...}
# and _qt5*_install_prefix points to /usr. Replace with sysroot paths / wrapper scripts!
replacements = [
    ('set(_qt5Core_install_prefix "/usr")', f'set(_qt5Core_install_prefix "{sysroot}/usr")'),
    ('set(_qt5Gui_install_prefix "/usr")', f'set(_qt5Gui_install_prefix "{sysroot}/usr")'),
    ('set(_qt5Widgets_install_prefix "/usr")', f'set(_qt5Widgets_install_prefix "{sysroot}/usr")'),
    ('set(_qt5Network_install_prefix "/usr")', f'set(_qt5Network_install_prefix "{sysroot}/usr")'),
    ('set(_qt5Concurrent_install_prefix "/usr")', f'set(_qt5Concurrent_install_prefix "{sysroot}/usr")'),
    ('set(_qt5Test_install_prefix "/usr")', f'set(_qt5Test_install_prefix "{sysroot}/usr")'),
    ('set(_qt5DBus_install_prefix "/usr")', f'set(_qt5DBus_install_prefix "{sysroot}/usr")'),
    ('set(_qt5Sql_install_prefix "/usr")', f'set(_qt5Sql_install_prefix "{sysroot}/usr")'),
    ('set(_qt5Xml_install_prefix "/usr")', f'set(_qt5Xml_install_prefix "{sysroot}/usr")'),
    ('set(_qt5PrintSupport_install_prefix "/usr")', f'set(_qt5PrintSupport_install_prefix "{sysroot}/usr")'),
    ('set(_qt5LinguistTools_install_prefix "/usr")', f'set(_qt5LinguistTools_install_prefix "{sysroot}/usr")'),
    ('/usr/lib/qt5/bin/moc', os.path.join(sdk_dir, 'bin', 'qt5-moc')),
    ('/usr/lib/qt5/bin/rcc', os.path.join(sdk_dir, 'bin', 'qt5-rcc')),
    ('/usr/lib/qt5/bin/uic', os.path.join(sdk_dir, 'bin', 'qt5-uic')),
    ('/usr/lib/qt5/bin/lrelease', os.path.join(sdk_dir, 'bin', 'qt5-lrelease')),
    ('lib/qt5/bin/moc', os.path.relpath(os.path.join(sdk_dir, 'bin', 'qt5-moc'), os.path.join(sysroot, 'usr'))),
    ('lib/qt5/bin/rcc', os.path.relpath(os.path.join(sdk_dir, 'bin', 'qt5-rcc'), os.path.join(sysroot, 'usr'))),
    ('lib/qt5/bin/uic', os.path.relpath(os.path.join(sdk_dir, 'bin', 'qt5-uic'), os.path.join(sysroot, 'usr'))),
    ('lib/qt5/bin/lrelease', os.path.relpath(os.path.join(sdk_dir, 'bin', 'qt5-lrelease'), os.path.join(sysroot, 'usr'))),
]

patched = 0
for path in glob.glob(os.path.join(cmake_root, "Qt5*", "*.cmake")):
    with open(path, "r", encoding="utf-8") as f:
        orig = f.read()
    text = orig
    for old, new in replacements:
        text = text.replace(old, new)
    # Also rewrite any bare "/usr/include" inside Qt5*Config*.cmake to sysroot/usr/include
    text = text.replace('"/usr/include"', f'"{sysroot}/usr/include"')
    text = text.replace('"/usr/include/x86_64-linux-gnu"', f'"{sysroot}/usr/include/x86_64-linux-gnu"')
    text = text.replace('"/usr/lib/x86_64-linux-gnu/', f'"{sysroot}/usr/lib/x86_64-linux-gnu/')
    if text != orig:
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        patched += 1

print(f"Patched {patched} Qt5 CMake config files in {cmake_root}.")

# Rewrite prefix=/usr in Debian 10 pkg-config .pc files to sysroot/usr so CMake FindPkgConfig
# never double-prepends PKG_CONFIG_SYSROOT_DIR.
pc_patched = 0
for pc_dir in (
    os.path.join(sysroot, "usr", "lib", "x86_64-linux-gnu", "pkgconfig"),
    os.path.join(sysroot, "usr", "share", "pkgconfig"),
):
    for path in glob.glob(os.path.join(pc_dir, "*.pc")):
        with open(path, "r", encoding="utf-8") as f:
            orig = f.read()
        text = orig.replace("prefix=/usr\n", f"prefix={sysroot}/usr\n")
        if text != orig:
            with open(path, "w", encoding="utf-8") as f:
                f.write(text)
            pc_patched += 1
print(f"Patched {pc_patched} pkg-config .pc files in {sysroot}.")
PYEOF

"${SDK_DIR}/bin/qt5-moc" -v
"${SDK_DIR}/toolchain/bin/x86_64-conda-linux-gnu-g++" --version | head -n 1
"${SDK_DIR}/toolchain/bin/patchelf" --version

date -Iseconds > "${SDK_STAMP}"
printf 'Debian 10 SDK provisioned successfully at: %s\n' "${SDK_DIR}"
