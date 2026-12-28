# WineVerity

[简体中文](README.md) | **English**

> Cross-architecture automated verification and parity-testing workbench for Windows applications under Wine (**C++17 / Qt5**).

---

## Architecture

```mermaid
flowchart TB
    Input["Target Input (.deb / .desktop / .sh / .exe)"] --> Analyzer["Static Analysis\nPackageAnalyzer · PE32/PE32+ · Entry Resolver"]
    Analyzer --> Planner["Two-Stage Orchestration\nPlanCompiler · CapabilityReport · DynamicReplayPlanner"]

    subgraph Runtime["Isolated Runtime (L1 Sandbox & Display)"]
        Sandbox["bwrap User-Space Sandbox\nIsolated Prefix / CoW OverlayFS / Clean Teardown"]
        Display["Display & Input Drivers\nHeadless Xvfb / Visual Xephyr HUD / XCB"]
    end

    Planner --> Engine["Modular Execution Engine\nRunSession · CaseExecutor · StepExecutor · StateKeeper"]
    Engine --> Runtime

    subgraph Locate["Universal Discovery & Locator Chain"]
        Probe["Dual-Arch Win32 HMENU Probe (x64/x86)"]
        Anchor["Verified Pixel Memo + Recorded Anchor OCR / Geometry"]
        Vision["Offline OCR + PrivacyGuard Vision SoM (AI)"]
        Crawl["DeepUiCrawler & 3,500+ Case Authoring\nChrome Invariant · Disabled Detection · Foreign Window Guard"]
    end

    Engine --> Locate
    Engine --> Report["Reporting & Parity Diff\nresult.json · report.md / HTML / PDF · pHash+SSIM"]
    Report --> UI["Interfaces\nQt5 Desktop Workbench (wineverity) / Headless CLI (wineverity-cli)"]
```

- **Rootless Analysis & Isolation**: Inspects `.deb`/`.desktop`/`.sh`/`.exe` without root and executes inside an isolated `bwrap` sandbox + dedicated `Xvfb`/`Xephyr` display with zero host pollution.
- **App-Agnostic Discovery & Replay**: Combines dual-arch Win32 probing, adaptive OCR, and PrivacyGuard-redacted vision grounding for deep UI crawling and 3,500+ scale replay.
- **Auditable Reports & Diff**: Generates `result.json`, `events.jsonl`, `report.md` / HTML / PDF, and visual parity comparisons.

---

## Screenshots

### Light Workbench
![WineVerity Light Workbench](docs/images/workbench-light.png)

### Dark Workbench
![WineVerity Dark Workbench](docs/images/workbench-dark.png)

---

## Quick Start

```bash
# 1. Build (GUI + CLI)
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo -DWINEVERITY_BUILD_GUI=ON
cmake --build build -j"$(nproc)"

# 2. Launch Qt5 Desktop Workbench
./build/src/gui/wineverity --lang en_US

# 3. Run via CLI (offline baseline or AI deep crawl)
./build/src/cli/wineverity-cli run /path/to/app.deb
./build/src/cli/wineverity-cli run /path/to/app.exe --intensity high --ai --deep-ui-crawl
```

---

## Documentation

- [Architecture Specification (docs/ARCHITECTURE.md)](docs/ARCHITECTURE.md)
- [Profile & Case Schema (docs/PROFILE_SPEC.md)](docs/PROFILE_SPEC.md)
- [Development Log & Benchmarks (docs/DEVLOG.md)](docs/DEVLOG.md)
