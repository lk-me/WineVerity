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
  - **LOW intensity** runs deterministic L0 baseline + fixed domain suites completely offline (Office document round-trip, Mock HTTP downloads, window resize, listening port scans, P3 visual match); **HIGH intensity** enforces live OpenAI-compatible / Ollama AI gateway preflight, Win32 control probing, Set-of-Mark (SoM) exploration, bounded stress bursts, and LOW-constrained dynamic case promotion.
- **L1 Sandbox + CoW OverlayFS Protection**: Uses SHA-256 read-only `PreparedPackage` cache for `.deb` rootfs and unprivileged `bwrap` Copy-on-Write OverlayFS for local non-deb Wine prefixes so original user prefixes stay 100% untouched on disk.
- **PrivacyGuard & Localhost VNC Login Takeover (M2)**: Redacts credentials, tokens, emails, phone numbers, and host home usernames before any AI request; blocks VLM calls immediately (`PRIVACY_BLOCKED`) on sensitive/password UIs; supports `127.0.0.1`-only `x11vnc` manual login takeover with ephemeral 8-char OTP passwords (never logged) and post-login window recovery.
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
  bubblewrap xvfb xserver-xephyr openbox xauth xclip x11vnc unzip dpkg-deb wine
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

# 4. Run AI-guided HIGH intensity verification (OpenAI-compatible / Ollama + Win32 probe + dynamic export)
./build/src/cli/wineverity-cli run /path/to/app.deb \
  --intensity high --ai \
  --ai-endpoint http://127.0.0.1:11434/v1 \
  --ai-model qwen2.5-vl:7b \
  --export-dynamic-profile ./discovered_low_profile.json \
  --login manual_takeover --json

# 5. Compare two archived runs (supports --cases scoped regression gate & diff heatmaps)
./build/src/cli/wineverity-cli compare <report_dir_a> <report_dir_b> --cases TC-UTL-004 --out ./cmp_out --json

# 6. Extract requirements & P0-P3 draft cases, sync doc/version updates, and evaluate plan coverage
./build/src/cli/wineverity-cli spec-extract docs/products/utility_fixture_spec.md --app utility_fixture --entry main --out requirements.json --json
./build/src/cli/wineverity-cli spec-sync requirements.json --doc docs/products/utility_fixture_spec_v2.md --out requirements.v2.json --json
./build/src/cli/wineverity-cli spec-check /path/to/app.deb --requirements requirements.json --json

# 7. Archive per-app versioned regression pack, manually approve baseline, and replay fixed stress offline
./build/src/cli/wineverity-cli archive-regression <report_dir> --repo ./regression_repo --json
./build/src/cli/wineverity-cli approve-baseline <archived_run_dir> --repo ./regression_repo --note "verified" --json
./build/src/cli/wineverity-cli replay-stress <archived_run_dir>/replay_bundle/stress_recipe.json /path/to/app.deb --json

# 8. Bounded diagnostic Wine API trace (+relay + RelayInclude + CLOCK_MONOTONIC_RAW) and change-driven regression selection
./build/src/cli/wineverity-cli run /path/to/app.deb --trace-wine-api --trace-modules user32,kernel32 --json
./build/src/cli/wineverity-cli replay-stress <approved_recipe.json> /path/to/app.deb --trace-wine-api --trace-modules user32 --json
./build/src/cli/wineverity-cli select-regression --repo ./regression_repo --changed-files dlls/user32/menu.c,dlls/kernel32/file.c --json
```

---

## Running Tests & Acceptance Regressions

```bash
# 1. Validate all built-in and app-specific inherited profile contracts against v0.2 schema
python3 scripts/validate_profiles.py

# 2. Run all 18 backend & frontend QtTest unit suites (including Round 4 F1–F5 and Round 5/6 R1–R9 counter-example suites)
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure

# 3. Cross-compile and execute upstream-format native Wine C unit tests on real Wine (optionally pass specific .c files)
./tests/wine_native/build_and_run_wine_tests.sh

# 4. Smoke-test PE32/PE32+ Win32 probes and fixture under isolated Xvfb + Wine
python3 tests/verify_probe_and_fixture.py

# 5. Run real Wine 10.0 end-to-end acceptance suites (M1a/M1c + M1b + M2 + Round 4 Phase 1 & Pilot Demo)
python3 tests/acceptance/run_m1a_acceptance.py
python3 tests/acceptance/run_m1b_domain_acceptance.py
python3 tests/acceptance/run_m2_acceptance.py
python3 tests/acceptance/run_round4_phase1_acceptance.py
python3 tests/acceptance/run_round4_pilot_demo.py
```

---

## Roadmap

- [x] **Phase 0**: v0.2 architecture specification, profile contracts, and acceptance matrix.
- [x] **M1a**: Core library, `wineverity-cli`, ExeHarbor analyzer, L1 `bwrap` isolation, `Xvfb`/XCB, offline fixed tests, atomic reporting & teardown (verified on Debian 13 `x86_64` across Section 9.2 + A01–A10).
- [x] **M1c**: Modular 9-component execution engine refactor + G1–G3, R1–R5, and T1–T9 review hardening (`ActionRegistry`, independent second-launch `BASE-02-REUSE`, menu identity checks, topological dependency ordering, cross-file archive validation, and XCB-free CLI builds).
- [x] **M1b**: Qt5 desktop workbench, 6-category/P0–P3 tree & view filters, live Zh-CN/En-US i18n, `Xephyr` visual driver, `ImageDiff` + `ParityComparator`, all 15 domain actions (B01 document round-trip, Mock HTTP/downloads, listening ports, resize, P3 `assert_visual_match`), `LifecycleStrategy` (GUI/TRAY/SERVICE/CLI), `PreparedPackage` SHA-256 read-only cache, `extends` profile inheritance (`APP_WPS_WRITER`), and non-destructive CoW OverlayFS real-WPS verification.
- [x] **M2**: Runtime Win32 control probe (`wv-win32-probe-{x86,x64}.exe` with shared sandbox `/tmp` wineserver socket), headless pixel-bitmap SoM annotator, `PrivacyGuard`, OpenAI-compatible/Ollama AI gateway (IP-1/IP-2/IP-3/IP-4/IP-6 + budgets/retries/cache), bounded stress testing, HIGH exploration with LOW-constrained dynamic profile export, localhost `x11vnc` manual takeover, and full CLI/GUI integration.
- [ ] **M3**: Windows parity replay via DirectVNC, QEMU, VirtualBox, and VMware with IP-5 diff analysis.
- [ ] **M4**: Full CLI/CI pipelines, community profile library, and multi-architecture (LoongArch64 / ARM64) packaging.

---

## Documentation

- [Architecture & Verification Specification (Chinese)](docs/ARCHITECTURE.md)
- [Profile JSON Contract Specification](docs/PROFILE_SPEC.md)
- [Engineering Devlog & Test Records](docs/DEVLOG.md)
- [Initial Design Review Notes](docs/DESIGN_REVIEW.md)
- [Dual-Arch Win32 Probe Guide](probes/win32-probe/README.md)
