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
  - **LOW（低强度）**支持完全离线零 AI 运行固定框架、L0 基线与全领域动作（Office 文档回读、Mock HTTP 下载、窗口缩放、服务端口扫描、P3 视觉基准匹配）；**HIGH（高强度）**在预检阶段强制校验 OpenAI 兼容 / Ollama 多模态 AI 网关可达性，驱动 Win32 控件探针、SoM 标注探索、限时高频压测与动态用例沉淀。
- **L1 用户态隔离与 CoW OverlayFS**：`.deb` 包采用只读 SHA-256 缓存根树（`PreparedPackage`）+ 独立可写容器目录；非 `.deb` 本地启动脚本 / 前缀目录在内核支持时自动使用非特权 `bwrap` Copy-on-Write OverlayFS 挂载，确保宿主机原始 Wine 前缀零修改且退出后自动全量销毁。
- **隐私脱敏与人工 VNC 登录接管（M2）**：`PrivacyGuard` 在任何文本或图像发送给 AI 之前自动脱敏路径用户名、令牌、密钥与密码框，检测到登录/支付/密码控件立即阻断外发（`PRIVACY_BLOCKED`）；启用 `--login manual_takeover` 时拉起仅监听 `127.0.0.1` 的临时 `x11vnc` + 8 位一次性随机密码（绝不落盘到日志），登录后自动销毁并重新绑定主窗口。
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
  bubblewrap xvfb xserver-xephyr openbox xauth xclip x11vnc unzip dpkg-deb wine
# 可选：用于构建独立 Win32 回归样本与双架构 Win32 控件探针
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

# 4. 启用 AI HIGH 高强度模式（OpenAI 兼容 / Ollama 网关 + Win32 探针 + 动态用例导出）
./build/src/cli/wineverity-cli run /path/to/app.deb \
  --intensity high --ai \
  --ai-endpoint http://127.0.0.1:11434/v1 \
  --ai-model qwen2.5-vl:7b \
  --export-dynamic-profile ./discovered_low_profile.json \
  --login manual_takeover --json

# 5. 对比两次运行记录并生成独立 comparison_report.md 与三联差异热力图（支持 --cases 定向回归门禁）
./build/src/cli/wineverity-cli compare <report_dir_a> <report_dir_b> --cases TC-UTL-004 --out ./cmp_out --json

# 6. 从产品说明提取需求规格与 P0-P3 草稿用例、同步文档/版本变更，并校验计划覆盖
./build/src/cli/wineverity-cli spec-extract docs/products/utility_fixture_spec.md --app utility_fixture --entry main --out requirements.json --json
./build/src/cli/wineverity-cli spec-sync requirements.json --doc docs/products/utility_fixture_spec_v2.md --out requirements.v2.json --json
./build/src/cli/wineverity-cli spec-check /path/to/app.deb --requirements requirements.json --json

# 7. 按应用版本化归档回归包、显式审批基线（拒绝 FAIL/诊断/损坏压测）与离线固定压力回放（无需 AI）
./build/src/cli/wineverity-cli archive-regression <report_dir> --repo ./regression_repo --json
./build/src/cli/wineverity-cli approve-baseline <archived_run_dir> --repo ./regression_repo --note "verified" --json
./build/src/cli/wineverity-cli replay-stress <archived_run_dir>/replay_bundle/stress_recipe.json /path/to/app.deb --json

# 8. 限量诊断 Wine API 追踪 (+relay + RelayInclude + CLOCK_MONOTONIC_RAW) 与变更驱动快速回归选测
./build/src/cli/wineverity-cli run /path/to/app.deb --trace-wine-api --trace-modules user32,kernel32 --json
./build/src/cli/wineverity-cli replay-stress <approved_recipe.json> /path/to/app.deb --trace-wine-api --trace-modules user32 --json
./build/src/cli/wineverity-cli select-regression --repo ./regression_repo --changed-files dlls/user32/menu.c,dlls/kernel32/file.c --json
```

---

## 运行单元测试与端到端回归

```bash
# 1. 校验全部内置固定框架与应用级继承模板契约（v0.2 Schema）
python3 scripts/validate_profiles.py

# 2. 运行全部 18 套前后端 QtTest 单元测试（含第四轮 F1–F5 & T3/T4/T7、第五/六轮 R1–R9 反例套、产品规格、回归包、Wine API 索引与 Qt5 GUI）
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure

# 3. 交叉编译并在真实 Wine 上执行原生 Wine 格式 C 单元测试（支持追加具体文件名以仅运行选中的测试）
./tests/wine_native/build_and_run_wine_tests.sh

# 4. 运行真实 Wine 10.0 第四/五/六轮闭环试点验收（双控件工具样本 + 办公样本；非真实 WPS / 非原生 Windows）
python3 tests/acceptance/run_round4_phase1_acceptance.py
python3 tests/acceptance/run_round4_pilot_demo.py

# 5. 运行 PE32/PE32+ Win32 探针与样本真机冒烟验证
python3 tests/verify_probe_and_fixture.py

# 6. 运行真实 Wine 10.0 端到端验收回归（M1a/M1c + M1b 领域闭环 + M2 高强度 AI 与控件探针）
python3 tests/acceptance/run_m1a_acceptance.py
python3 tests/acceptance/run_m1b_domain_acceptance.py
python3 tests/acceptance/run_m2_acceptance.py
```

---

## 开发路线

- [x] **Phase 0** 完成 v0.2 架构开发文档、契约规范与[分级验收清单](docs/ARCHITECTURE.md#acceptance)。
- [x] **M1a** 实现核心库、`wineverity-cli`、ExeHarbor 布局解析、L1 `bwrap` 隔离、`Xvfb`/XCB、非 AI 固定测试、报告与清理（Debian 13 `x86_64` 已通过 9.2 与 A01–A10 全量验收）。
- [x] **M1c** 执行引擎 9 模块拆分与 G1–G3、R1–R5、T1–T9 三轮复核闭环（含 `ActionRegistry`、二次启动独立闭环、菜单身份校验、阶段内拓扑排序、归档跨文件一致性与无 XCB 构建）。
- [x] **M1b** 完成 Qt5 桌面工作台、六大分类/P0–P3 树表筛选、中英文热切换国际化、`Xephyr` 前台可视化、`ImageDiff`/`ParityComparator`、全部 15 项领域动作（B01 文档读写回读、Mock HTTP/下载、服务端口、缩放、P3 `assert_visual_match`）、`LifecycleStrategy`（GUI/TRAY/SERVICE/CLI）、`PreparedPackage` 只读缓存、`extends` 继承（`APP_WPS_WRITER`）与 CoW OverlayFS 实包非破坏隔离验证。
- [x] **M2** 完成 Win32 控件探针运行时集成（`wv-win32-probe-{x86,x64}.exe` + 沙箱共享 `/tmp` wineserver socket）、纯像素无字体依赖 SoM 标注、`PrivacyGuard`、OpenAI 兼容/Ollama AI 网关（IP-1/IP-2/IP-3/IP-4/IP-6 + 预算/重试/缓存）、限时高频压测、HIGH 探索与 `LOW` 约束动态用例沉淀、本地 `127.0.0.1` `x11vnc` 人工登录接管及 CLI/GUI 完整接线。
- [ ] **M3** 实现 DirectVNC、QEMU、VirtualBox、VMware 的 Windows 复测与双平台差异报告（IP-5）。
- [ ] **M4** 完善 CI 自动化、六类应用实包模板与跨架构（LoongArch64 / ARM64）打包发布。

---

## 文档导航

- [完整架构与自动化验证方案 (docs/ARCHITECTURE.md)](docs/ARCHITECTURE.md)
- [固定框架与用例契约规范 (docs/PROFILE_SPEC.md)](docs/PROFILE_SPEC.md)
- [开发日志与验收记录 (docs/DEVLOG.md)](docs/DEVLOG.md)
- [首轮架构评审记录 (docs/DESIGN_REVIEW.md)](docs/DESIGN_REVIEW.md)
- [Win32 双架构探针说明 (probes/win32-probe/README.md)](probes/win32-probe/README.md)
