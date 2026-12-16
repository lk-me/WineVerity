# WineVerity

[简体中文](README.md) | **English**

> **Cross-Architecture Automated Verification & Wine-vs-Windows Parity Testing Framework (Qt5 / C++17)**

**Current status: v0.2 active engineering milestones.** The [Architecture & Engineering Specification](docs/ARCHITECTURE.md) defines the authoritative contracts and acceptance matrix; detailed implementation history and test logs are tracked in [docs/DEVLOG.md](docs/DEVLOG.md).

---

## Key Capabilities

- **Desktop-First Static Package Analysis**: Inspects `.deb`, `.desktop`, `.sh`, and `.exe` inputs without root privileges or executing package code. Resolves `.desktop` `Exec=` → in-package symlinks (strictly rejecting cycles, escapes, and broken links with zero host fallback) → launch wrapper scripts to recover app root, prefix templates, bundled Wine runtimes, and target commands. Supports **ExeHarbor self-contained containers**, **Deepin / Spark / UOS** packages, and custom launchers, backed by cross-arch little-endian PE32/PE32+ and Wine registry (`system.reg` / `user.reg`) inspection.
- **L1 User-Space Sandbox Isolation**: Uses `bubblewrap (bwrap)` with a clean memory root, selective read-only host mounts, and unprivileged `/usr/bin` read-only overlay to preserve original package entry paths while isolating writable `WINEPREFIX`, `HOME`, `XDG_*`, and a task-exclusive X11 socket. Temporary sandboxes are automatically deleted after test completion by default.
- **Dual Display Modes & Intensities**:
  - **Headless Background** (`Xvfb -displayfd` + private random `xauth` + `openbox`) and **Foreground Visual** (nested `Xephyr` + translucent HUD overlay).
  - **LOW intensity** runs deterministic L0 baseline + fixed profile suites completely offline (no AI API required); **HIGH intensity** enforces AI model preflight gating (M2).
- **6 Functional Categories × P0–P3 Severity Tree**:
  - The Qt5 desktop workbench organizes test cases by the 6 functional categories (`CAT_LIFECYCLE`, `CAT_INTERACTION`, `CAT_NETWORK`, `CAT_RENDER`, `CAT_SERVICE`, `CAT_STRESS`) sorted `P0 → P3`, with combined filtering by severity, category, status, required flag, and search query. View filters never mutate summary denominators.
- **Live Bilingual UI Internationalization (Zh-CN / En-US)**: Automatically detects system locale and allows instant in-place switching between **Simplified Chinese** and **English** from the toolbar without restarting, alongside standard Qt `.ts` translation catalogs and `--lang zh_CN|en_US`.
- **Verifiable Reports & Cross-Environment Parity Diff**: Archives atomic `result.json`, `events.jsonl`, `report.md`, and `replay_bundle/` separately from temporary sandboxes, keeping execution pass rate, fixed-plan coverage, and teardown `cleanup_status` distinct. Includes a zero-OpenCV pure Qt **pHash + SSIM + 3-panel Diff Heatmap** comparator.

---

## Case Severity Levels

Every unit test case declares both a functional category and a preset severity level (`P0`–`P3`):

| Level | Classification | Example Failure Impact |
| :--- | :--- | :--- |
| **P0** | **Blocker** | Application fails to launch, core workflow crashes, or saved document data is lost |
| **P1** | **Major Usability** | Common shortcut fails and requires falling back to menu navigation |
| **P2** | **Minor / Uncommon Feature** | Infrequently used export format fails or advanced preference fails to persist |
| **P3** | **Visual / Chart Alignment** | Minor chart legend, icon, or spacing offset with intact data and interaction |

---

## Build & Prerequisites

### 1. Install Dependencies (Debian / Ubuntu / Loongnix)

```bash
sudo apt update && sudo apt install -y \
  build-essential cmake pkg-config \
  qtbase5-dev qtbase5-dev-tools \
  libxcb1-dev libxcb-xtest0-dev libxcb-ewmh-dev libxcb-image0-dev \
  bubblewrap xvfb xserver-xephyr openbox xauth dpkg-deb wine
# Optional: cross-compilers for standalone Win32 fixtures & PE32/PE32+ probes
sudo apt install -y mingw-w64
```

### 2. Configure & Build (Core + CLI + Qt5 Workbench)

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo -DWINEVERITY_BUILD_GUI=ON
cmake --build build -j"$(nproc)"
```

> Headless CLI-only build (zero `Qt5Widgets` dependency): pass `-DWINEVERITY_BUILD_GUI=OFF`.

### 3. Build Dual-Arch Win32 Probes & Regression Fixtures (Optional)

```bash
./probes/win32-probe/build_probe.sh build/probes
./tests/fixtures/win32_gui/build_fixtures.sh build/fixtures
```

---

## Quick Start

### Qt5 Desktop Workbench (`wineverity`)

```bash
# Auto-detect system locale (switch Zh-CN / English anytime in the top-right bar)
./build/src/gui/wineverity

# Launch explicitly in English or Chinese and analyze a target .deb immediately
./build/src/gui/wineverity --lang en_US /path/to/app.deb
./build/src/gui/wineverity --lang zh_CN /path/to/app.deb
```

### Command-Line Interface (`wineverity-cli`)

```bash
# 1. Inspect host architecture, binary translator, Wine, and isolation capabilities
./build/src/cli/wineverity-cli probe-host

# 2. Statically analyze a .deb / .desktop / .sh / .exe without executing package scripts
./build/src/cli/wineverity-cli analyze /path/to/app.deb

# 3. Run isolated headless verification (Xvfb by default, auto-cleans sandbox afterwards)
./build/src/cli/wineverity-cli run /path/to/app.deb --json

# 4. Compare two archived runs and generate an independent comparison_report.md + diff heatmaps
./build/src/cli/wineverity-cli compare <report_dir_a> <report_dir_b> --out ./cmp_out
```

---

## Running Tests & Acceptance Regressions

```bash
# 1. Validate all built-in profile contracts against v0.2 schema
python3 scripts/validate_profiles.py

# 2. Run all 5 backend & frontend QtTest unit suites (analyzer, plan/report, telemetry/display, parity, GUI + i18n)
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure

# 3. Smoke-test PE32/PE32+ Win32 probes and fixture under isolated Xvfb + Wine
python3 tests/verify_probe_and_fixture.py

# 4. Run full M1a end-to-end acceptance suite (Section 9.2 + A01–A10)
python3 tests/acceptance/run_m1a_acceptance.py
```

---

## Roadmap

- [x] **Phase 0**: v0.2 architecture specification, profile contracts, and acceptance matrix.
- [x] **M1a**: Core library, `wineverity-cli`, ExeHarbor analyzer, L1 `bwrap` isolation, `Xvfb`/XCB, offline fixed tests, atomic reporting & teardown (verified on Debian 13 `x86_64` across Section 9.2 + A01–A10).
- [x] **M1b (in progress · core complete)**: Qt5 desktop workbench, 6-category/P0–P3 tree & view filters, live Zh-CN/En-US i18n, `Xephyr` visual driver, `ImageDiff` + `ParityComparator`, Deepin/Spark analysis, and 5 backend/frontend unit test suites (covering B02/B03/B05). Remaining: real WPS document round-trip (B01) and cross-arch translated run records.
- [ ] **M2**: Runtime Win32 probe integration, AI gateway (IP-1–IP-4, IP-6), VNC manual takeover, bounded stress testing, and dynamic case promotion.
- [ ] **M3**: Windows parity replay via DirectVNC, QEMU, VirtualBox, and VMware with IP-5 diff analysis.
- [ ] **M4**: Full CLI/CI pipelines, community profile library, and multi-architecture packaging.

---

## Documentation

- [Architecture & Verification Specification (Chinese)](docs/ARCHITECTURE.md)
- [Profile JSON Contract Specification](docs/PROFILE_SPEC.md)
- [Engineering Devlog & Test Records](docs/DEVLOG.md)
- [Initial Design Review Notes](docs/DESIGN_REVIEW.md)
- [Dual-Arch Win32 Probe Guide](probes/win32-probe/README.md)
