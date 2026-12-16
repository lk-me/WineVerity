# WineVerity

**简体中文** | [English](README.en.md)

> 基于 **Qt5 与 C++17** 的跨架构 Wine Windows 应用自动化验证与跨环境对比测试框架  
> Cross-Architecture Automated Verification & Wine-vs-Windows Parity Testing Framework

**当前处于 v0.2 持续迭代阶段。** [架构与开发文档](docs/ARCHITECTURE.md)是实现与验收的权威依据；实时实现进展与构建验证记录见 [开发日志](docs/DEVLOG.md)。

---

## 核心特性

- **以 `.desktop` 为第一入口的通用静态解析**：免 root 解析 `.deb`、`.desktop`、`.sh`、`.exe`，沿 `Exec=` → 包内符号链接（自动拦截循环/越界/断链，绝不回退宿主机路径）→ 启动包装器反推程序目录与启动命令；兼容 **ExeHarbor 自包含容器**、**Deepin / Spark / UOS** 及自定义启动脚本，并执行纯 C++ 小端 PE32/PE32+ 与 Wine 注册表双源画像。
- **L1 用户态隔离沙箱**：通过 `bubblewrap (bwrap)` 内存根 + 选择性系统目录绑定 + 非特权 `/usr/bin` overlay 还原原入口路径，完整隔离 Prefix、`HOME`、`XDG_*` 与单任务 X11 Socket；默认测试后自动销毁临时沙箱，宿主机零污染。
- **双显示模式与测试强度**：
  - 后台隐藏模式（独立 `Xvfb -displayfd` + 随机 `xauth` + `openbox`）与前台可视化模式（嵌套 `Xephyr` + 透明 HUD 叠加层）。
  - **LOW（低强度）**支持完全离线零 AI 运行固定框架与 L0 基线；**HIGH（高强度）**在预检阶段强制校验多模态 AI 能力（M2）。
- **六大功能分类 × P0–P3 严重程度分层体系**：
  - Qt5 桌面工作台提供按功能分类展开、组内按 `P0 → P3` 排序的分层树表，支持严重程度、分类、状态、必测标志与搜索词联合筛选（筛选仅影响视图，绝不改写顶部统计分母）。
- **中英文实时热切换国际化（i18n）**：自动识别系统语言，支持在 Qt5 工作台右上角一键实时切换 **简体中文 / English**（无需重启），同时提供标准 Qt `.ts` 翻译源文件与 `--lang zh_CN|en_US` 启动参数。
- **可核查的证据归档与跨环境对比（Parity Diff）**：统一以 `result.json`、`events.jsonl`、`report.md`、`replay_bundle/` 归档，区分执行通过率、固定计划覆盖率与独立清理状态；内置零 OpenCV 依赖的纯 Qt **pHash + SSIM + 三联差异热力图** 跨记录对比引擎。

---

## 用例分级

在 `CAT_LIFECYCLE`（生命周期与稳定性）、`CAT_INTERACTION`（操作交互）、`CAT_NETWORK`（网络连接）、`CAT_RENDER`（页面渲染）、`CAT_SERVICE`（服务与进程）、`CAT_STRESS`（高频压力与异常恢复）六大分类内，每条用例均设置独立预设等级：

| 等级 | 分类 | 典型示例 |
| :--- | :--- | :--- |
| **P0** | **严重阻塞** | 应用无法启动、核心流程崩溃、保存后内容丢失 |
| **P1** | **影响使用** | 常用快捷键失效，需要改用菜单替代 |
| **P2** | **非常用功能问题** | 少用格式导出失败、低频选项无法保存 |
| **P3** | **图表等显示问题** | 图例、图标、文字轻微错位，数据与操作正常 |

---

## 环境依赖与构建

### 1. 安装构建与运行依赖（Debian / Ubuntu / Loongnix 等）

```bash
sudo apt update && sudo apt install -y \
  build-essential cmake pkg-config \
  qtbase5-dev qtbase5-dev-tools \
  libxcb1-dev libxcb-xtest0-dev libxcb-ewmh-dev libxcb-image0-dev \
  bubblewrap xvfb xserver-xephyr openbox xauth dpkg-deb wine
# 可选：用于构建独立 Win32 回归样本与双架构 Win32 探针
sudo apt install -y mingw-w64
```

### 2. 编译（核心库 + CLI + Qt5 桌面工作台）

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo -DWINEVERITY_BUILD_GUI=ON
cmake --build build -j"$(nproc)"
```

> 仅编译无头 CLI（不依赖 `Qt5Widgets`）：追加 `-DWINEVERITY_BUILD_GUI=OFF`。

### 3. 交叉编译 Win32 双架构探针与回归样本（可选）

```bash
./probes/win32-probe/build_probe.sh build/probes
./tests/fixtures/win32_gui/build_fixtures.sh build/fixtures
```

---

## 快速上手

### 图形工作台（Qt5 GUI）

```bash
# 按系统语言自动启动（支持右上角实时切换中/英文）
./build/src/gui/wineverity

# 显式指定英文或中文界面启动并直接静态分析目标 .deb
./build/src/gui/wineverity --lang en_US /path/to/app.deb
./build/src/gui/wineverity --lang zh_CN /path/to/app.deb
```

### 命令行工具（`wineverity-cli`）

```bash
# 1. 查看宿主架构、转译器、Wine 与沙箱能力指纹
./build/src/cli/wineverity-cli probe-host

# 2. 静态解析 .deb / .desktop / .sh / .exe（不执行包内任何脚本）
./build/src/cli/wineverity-cli analyze /path/to/app.deb

# 3. 后台隔离运行离线基础验证（默认使用 Xvfb，测试结束后自动清理临时沙箱）
./build/src/cli/wineverity-cli run /path/to/app.deb --json

# 4. 对比两次运行记录并生成独立 comparison_report.md 与三联差异热力图
./build/src/cli/wineverity-cli compare <report_dir_a> <report_dir_b> --out ./cmp_out
```

---

## 运行单元测试与端到端回归

```bash
# 1. 校验全部内置固定框架契约（v0.2 Schema）
python3 scripts/validate_profiles.py

# 2. 运行全部 5 套前后端 QtTest 单元测试（解析器 / 计划与报告 / 遥测与显示 / 跨记录对比 / Qt5 GUI 与国际化）
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure

# 3. 运行 PE32/PE32+ Win32 探针与样本真机冒烟验证
python3 tests/verify_probe_and_fixture.py

# 4. 运行 M1a 端到端验收回归（第 9.2 节 + A01–A10，需使用 build/m1a 或对应构建产物）
python3 tests/acceptance/run_m1a_acceptance.py
```

---

## 开发路线

- [x] **Phase 0** 完成 v0.2 架构开发文档、契约规范与[分级验收清单](docs/ARCHITECTURE.md#acceptance)。
- [x] **M1a** 实现核心库、`wineverity-cli`、ExeHarbor 布局解析、L1 `bwrap` 隔离、`Xvfb`/XCB、非 AI 固定测试、报告与清理（Debian 13 `x86_64` 已通过 9.2 与 A01–A10 全量验收）。
- [x] **M1b（进行中 · 核心已完成）** 已实现 Qt5 桌面工作台、六大分类/P0–P3 树表筛选、中英文热切换国际化、`Xephyr` 前台可视化驱动、`ImageDiff`/`ParityComparator` 双记录对比、Deepin/Spark 解析及 5 套前后端单元测试（B02/B03/B05）；待补齐 WPS 实包文档回读（B01）与跨架构实机转译记录。
- [ ] **M2** 接入 Win32 探针运行时集成、AI 网关（IP-1–IP-4 / IP-6）、VNC 人工接管、限时高频压测与动态用例沉淀。
- [ ] **M3** 实现 DirectVNC、QEMU、VirtualBox、VMware 的 Windows 复测与双平台差异报告（IP-5）。
- [ ] **M4** 完善 CI 自动化、六类应用实包模板与多架构打包发布。

---

## 文档导航

- [完整架构与自动化验证方案 (docs/ARCHITECTURE.md)](docs/ARCHITECTURE.md)
- [固定框架与用例契约规范 (docs/PROFILE_SPEC.md)](docs/PROFILE_SPEC.md)
- [开发日志与验收记录 (docs/DEVLOG.md)](docs/DEVLOG.md)
- [首轮架构评审记录 (docs/DESIGN_REVIEW.md)](docs/DESIGN_REVIEW.md)
- [Win32 双架构探针说明 (probes/win32-probe/README.md)](probes/win32-probe/README.md)
