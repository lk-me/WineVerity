# WineVerity

**简体中文** | [English](README.en.md)

> 基于 **C++17 / Qt5** 的跨架构 Wine Windows 应用自动化验证与对比测试工作台。

---

## 系统架构

```mermaid
flowchart TB
    Input["输入目标 (.deb / .desktop / .sh / .exe)"] --> Analyzer["静态解析层\nPackageAnalyzer · PE32/PE32+ · Entry 解析"]
    Analyzer --> Planner["两段编排层\nPlanCompiler · CapabilityReport · DynamicReplayPlanner"]

    subgraph Runtime["隔离执行层（L1 Sandbox & Display）"]
        Sandbox["bwrap 用户态隔离沙箱\n独立 Prefix / CoW OverlayFS / 零残留回收"]
        Display["显示与输入驱动\nXvfb 后台 / Xephyr 可视 HUD / XCB"]
    end

    Planner --> Engine["模块化测试引擎\nRunSession · CaseExecutor · StepExecutor · StateKeeper"]
    Engine --> Runtime

    subgraph Locate["通用定位与发现链（跨应用无特判）"]
        Probe["双架构 Win32 HMENU 探针 (x64/x86)"]
        Anchor["像素缓存 + 记录锚点 OCR / 几何校验"]
        Vision["离线 OCR + 隐私脱敏 Vision SoM (AI)"]
        Crawl["DeepUiCrawler 深度菜单遍历 & 3,500+ 用例编录\n窗口框架不变式 · 禁用态感知 · 异进程外窗清理"]
    end

    Engine --> Locate
    Engine --> Report["归档与对比层\nresult.json · report.md / HTML / PDF · pHash+SSIM Diff"]
    Report --> UI["交互入口\nQt5 桌面工作台 (wineverity) / 无头命令行 (wineverity-cli)"]
```

- **静态解析与隔离运行**：免 root 解析 `.deb`/`.desktop`/`.sh`/`.exe`，在 `bwrap` 隔离沙箱与独立 `Xvfb`/`Xephyr` 中运行，退出自动销毁零污染。
- **通用 UI 发现与定位**：双架构 Win32 探针 + 行能量带自适应 OCR + 隐私脱敏 AI 视觉，支持登录后深度爬取菜单与 3,500+ 全量回测。
- **多维报告与对比**：自动输出 `result.json`、`events.jsonl`、`report.md` / HTML / PDF，并支持跨版本/跨环境画面差异对比与回归归档。

---

## 使用截图

### 浅色桌面工作台
![WineVerity 浅色桌面工作台](docs/images/workbench-light.png)

### 深色桌面工作台
![WineVerity 深色桌面工作台](docs/images/workbench-dark.png)

---

## 快速开始

```bash
# 1. 编译（GUI + CLI）
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo -DWINEVERITY_BUILD_GUI=ON
cmake --build build -j"$(nproc)"

# 2. 启动 Qt5 桌面工作台
./build/src/gui/wineverity

# 3. 命令行执行离线 / AI 深度测试
./build/src/cli/wineverity-cli run /path/to/app.deb
./build/src/cli/wineverity-cli run /path/to/app.exe --intensity high --ai --deep-ui-crawl
```

---

## 详细文档

- [完整架构设计 (docs/ARCHITECTURE.md)](docs/ARCHITECTURE.md)
- [模板与用例契约规范 (docs/PROFILE_SPEC.md)](docs/PROFILE_SPEC.md)
- [开发日志与实测记录 (docs/DEVLOG.md)](docs/DEVLOG.md)
