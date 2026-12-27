# WineVerity 开发记录（DEVLOG）

本文档持续记录 WineVerity 的阶段进展、架构决策、代码实现、构建验证与提交历史。所有实现严格以 [docs/ARCHITECTURE.md](ARCHITECTURE.md)（v0.2 开发基线）为准。

---

## 2026-12-16

### 阶段 0：仓库初始化与 v0.2 固定框架契约库对齐
- **仓库与基线**：初始化 Git 仓库（分支 `main`，远端 `git@github.com:lk-me/WineVerity.git`，协议 `Apache-2.0`），合入 v0.2 架构与开发文档（[docs/ARCHITECTURE.md](ARCHITECTURE.md)、[docs/DESIGN_REVIEW.md](DESIGN_REVIEW.md)、[README.md](../README.md)）。
- **固定测试框架契约（v0.2）**：
  - 编写 [docs/PROFILE_SPEC.md](PROFILE_SPEC.md) 及校验工具 [scripts/validate_profiles.py](../scripts/validate_profiles.py)。
  - 编写 7 份严格符合 v0.2 契约的内置模板：`profiles/baseline_l0.json` 与 `profiles/{office,browser_net,service_daemon,utility_tool,im_collab,media_graphics}.json`。
  - 全部用例显式声明六大功能分类（含 `CAT_RENDER`）、`severity`（`P0`–`P3`）、`required`（布尔）、`source`、`depends_on`、`platforms`、`requires`、`preconditions`、带唯一 `id` 的有序 `steps[]` 及可验证 `assert_*` 断言；压力配置 `stress_profile` 严格限定在 `HIGH` + `CAT_STRESS`。
- **宿主机编译环境检查（Debian 13 trixie `x86_64`）**：
  - 已就绪：`g++ 14.2.0`、`cmake 4.4.4`、`i686-w64-mingw32-gcc`、`x86_64-w64-mingw32-gcc`、`dpkg-deb`、`7z`、`bwrap`、`Xvfb`、`Xephyr`、`openbox`、`wine`。
  - 待安装系统开发包：`qtbase5-dev`、`qtbase5-dev-tools`、`libxcb-xtest0-dev`、`libxcb-ewmh-dev`、`libxcb-image0-dev`、`libvncserver-dev`、`x11vnc`。
  - **推进策略**：先交付并实机验证无需 `qtbase5-dev` 的核心基础资产（v0.2 契约库、独立可构建 Win32 回归样本与 ExeHarbor 布局测试包生成器、PE32/PE32+ 双架构 Win32 窗口/进程探针），待宿主机安装 Qt5 开发包后立即构建并验证 M1a Qt5 核心库、CLI 与 A01–A10 验收回归。

### M1a 准备：独立 Win32 回归样本与 ExeHarbor 布局测试包生成器
- **实现文件**：
  - `tests/fixtures/win32_gui/fixture_app.c` + `version.rc` + `build_fixtures.sh`：独立 C Win32 GUI 测试样本，内嵌完整 `VS_VERSION_INFO` 版本资源；支持正常启动记录与参数落盘、延迟就绪（`--delay-ms`）、闪屏退出（`--splash-exit`）、纯白屏（`--blank-white`）、登录弹窗（`--login-dialog`）、拒绝优雅退出（`--refuse-close`）、高 CPU 保持响应（`--high-cpu`）及可控内存增长（`--leak-mb`），直接覆盖 v0.2 第 9.2 节与 A01–A05、A10 验收场景。
  - `tests/fixtures/build_test_deb.py`：独立生成符合 ExeHarbor 自包含容器规范的 5 种测试 `.deb` 布局（`default`、`custom-abs`、`home-release`、`multi-entry`、`symlink-loop`），并写入最小 `system.reg` `Uninstall` 条目用于 PE + 注册表双源静态解析验证。
- **构建验证**：
  - 使用 `i686-w64-mingw32-gcc` 与 `x86_64-w64-mingw32-gcc`（`-O2 -Wall -Wextra -Werror`）双架构交叉编译通过（`wv-fixture-gui-x86.exe`、`wv-fixture-gui-x64.exe`）。
  - 5 种 `.deb` 布局均通过 `dpkg-deb --build` 生成并通过 `dpkg-deb -c` 核验包内软链与目录布局。

### Win32 双架构探针与 Xvfb/Wine 真机闭环验证
- **实现文件**：
  - `probes/win32-probe/wv_win32_probe.c` + `build_probe.sh` + `README.md`：纯 C 零依赖 Win32 感知探针，通过 MinGW-w64 同时编译 **PE32 (`i386`)** 与 **PE32+ (`amd64`)** 双位宽可执行文件。
  - 支持 `--self-test`、`--list-processes`、`--list-windows [--pid N] [--all]`、`--ping-window <hex_hwnd> [--timeout-ms N]`、`--close-window <hex_hwnd>`，全部输出严格 UTF-8 JSON。
  - 关键安全与稳定性保障：使用 `SendMessageTimeoutW(WM_GETTEXT, SMTO_ABORTIFHUNG, 200ms)` 防止跨进程取文本挂死；对 `ES_PASSWORD` 密码框强制标记 `sensitive: true` 且跳过文本读取；编译开启 `-Wall -Wextra -Werror -D__USE_MINGW_ANSI_STDIO=1`。
  - `tests/verify_probe_and_fixture.py`：在独立动态 `Xvfb -displayfd` 与临时 `WINEPREFIX` 下执行端到端冒烟回归。
- **实机验证结果（Debian 13 `x86_64` + 系统 Wine + Xvfb）**：
  - `wv-win32-probe-x64.exe` / `wv-win32-probe-x86.exe` 双位宽 `--self-test` 通过（`1280x800`）；
  - 正常 GUI 样本 `ExeHarbor P0 Windows fixture` 控件枚举、Unicode 空格参数记录、ANR 心跳探测、优雅关闭（退出码 `0`）全通过；
  - `--login-dialog` 密码框隐私保护校验（`role=password_edit`、`sensitive=true`、`text=""`）与非法参数拒绝校验全通过；临时沙箱零残留回收。

### M1a-1：CMake 工程骨架、`ArchProbe` 与 `.desktop` 驱动的 `PackageAnalyzer`
- **实现文件**：
  - `CMakeLists.txt`、`src/core/CMakeLists.txt`、`src/cli/CMakeLists.txt`：构建无 Widgets 依赖的 `libwineverity-core` 与 `wineverity-cli`，开启 C++17、`-Wall -Wextra` 与 QtTest。
  - `src/core/model/types.{h,cpp}`：落地 v0.2 全套核心枚举与数据结构（六大功能分类、`P0`–`P3`、`CaseStatus`/`RunStatus`/`CleanupStatus`/`Verdict`、`AppManifest`、`CandidateEntry`、`HostEnvironment`）。
  - `src/core/arch/arch_probe.{h,cpp}`：采集宿主 OS/内核/CPU/内存/架构/转译器/GPU/Wine 及外部工具可用性，并执行 `bwrap --unshare-pid` 用户命名空间隔离预检（规避 `/proc` 虚拟文件 `atEnd()` 陷阱，统一用 `readAll()` 读取）。
  - `src/core/analyzer/{pe_inspector,registry_inspector,desktop_parser,package_analyzer}.{h,cpp}`：
    - 纯 C++ 小端无溢出 PE32/PE32+、IAT 导入表与 `RT_VERSION` (`VS_VERSION_INFO`) 解析；
    - Wine `system.reg` / `user.reg` `Uninstall` 双源元数据提取；
    - 严格 Freedesktop `Exec` 分词与 `%f`/`%F`/`%u`/`%U` 参数展开（禁止 shell 求值，拦截未知字段代码，验证 A02 含空格中文文件名参数边界）；
    - 解包根内逐跳符号链接追踪（`lstat`+`readlink`，拦截循环、断链、越界且禁止回退宿主机同名路径，验证 A03）；兼容 ExeHarbor 全部三种容器释放模式及多入口包。
  - `src/cli/main.cpp`：实现 `wineverity-cli --version`、`probe-host`、`analyze`。
  - `tests/unit/test_analyzer.cpp`：覆盖 A01–A03 解析与 `ArchProbe` 单元测试。
- **验证结果**：`cmake --build build/m1a` 零警告通过，`ctest` 100% 通过，`wineverity-cli probe-host` 与 `analyze` 实测输出完整结构化 JSON。

### M1a-2：`PlanCompiler`、`ResultAggregator` 与 `ReportWriter`
- **实现文件**：
  - `src/core/plan/plan_compiler.{h,cpp}`：加载 `profiles/` 模板库、自动分类打分、v0.2 强契约校验（拦截缺失/未知 `severity`、废弃 `priority`、未绑定 `target_ref`/`token_ref`、三色 DFS 依赖环检测、缺少断言、LOW 下禁跑压测与 HIGH 关闭 AI 预检阻断）。
  - `src/core/report/result_aggregator.{h,cpp}`：严格按 v0.2 第 7.2 节聚合六大功能分类表与 P0–P3 用例等级表、分别统计固定计划与动态新增通过率/覆盖率（`N/A` 不入适用分母，分母为 0 显式返回 `N/A`）、唯一 `defect_id` 去重统计及 `FAIL > INCOMPLETE > CONDITIONAL_PASS > PASS` 结论判定。
  - `src/core/report/report_writer.{h,cpp}`：唯一 `run_id` 生成、实时追加 `events.jsonl`、原子写入 `result.json` 与标准 `report.md`、生成并校验 `replay_bundle/`（含清理后可读性与源包缺失/SHA-256 摘要不符阻断）。
  - `tests/unit/test_plan_and_report.cpp`：覆盖 A07（含 8/8=100%, 8/10=80%, INCOMPLETE 与全跳过场景）、A08、A09 及 B06 跨等级单缺陷去重。
- **验证结果**：`ctest` 2/2 套件全绿通过（`test_analyzer`、`test_plan_and_report`），核心库零编译警告。

### M1a-3：`L1Sandbox`、`XvfbDisplayDriver` 与 `TelemetryMonitor`
- **实现文件**：
  - `src/core/sandbox/l1_sandbox.{h,cpp}`：用户态 `bwrap` 隔离预检（不可用即 `ISOLATION_UNAVAILABLE`，不降级宿主机）、`dpkg-deb -x` 独享 `rootfs`、按 ExeHarbor 默认绝对根/自定义绝对根/HOME-XDG 三种布局精准绑定只读包树与任务独享可写 `containers/` 与 `HOME`/`XDG_*`；仅只读绑定本任务独占的 `/tmp/.X11-unix/X<disp>` 与 `XAUTHORITY` 物理隔绝宿主机 `:0`；注入 `WV_TASK_RUN_ID` 实现跨包装器退出的精确进程归属与幂等清理。
  - `src/drivers/display/{display_driver.h,xvfb_display_driver.{h,cpp}}`：基于 `Xvfb -displayfd` + 私有随机 `xauth` + `-nolisten tcp` + `openbox` + `libxcb`/`xcb-ewmh`/`xcb-xtest`/`xcb-image` 实现窗口列表枚举、真像素截屏、纯白/纯黑空白帧判定、EWMH `_NET_WM_PING` 探测、`WM_DELETE_WINDOW` 优雅关闭与安全按键释放。
  - `src/core/monitor/telemetry_monitor.{h,cpp}`：扫描 `/proc/<pid>/environ` 按 `WV_TASK_RUN_ID` 分组区分业务进程、Wine 基础设施进程与包装器，分别采集 RSS 与 `smaps_rollup` PSS（缺 PSS 时保留 `null` 不以 RSS 替补）、单核 100% CPU% 与 `State: Z` 僵尸进程数；提供分段线性回归内存趋势评估与安全任务级进程回收。
  - `tests/unit/test_telemetry_and_display.cpp`：覆盖 A04 白屏/黑屏像素判定、A06 幂等清理、A10 内存三种趋势（样本不足/稳态/疑似增长）与真机 Xvfb 启动截屏验证。
- **验证结果**：`ctest` 3/3 套件全绿通过，零编译警告。

### M1a-4：`TestRunner` 十步生命周期编排引擎与 `wineverity-cli run`
- **实现文件**：
  - `src/core/engine/{display_driver_base.cpp,test_runner.{h,cpp}}`：实现完整十步状态机（`解析 → 预检 → 准备环境 → 启动 → 等待就绪 → 执行 → 正常退出检查 → 保存证据 → 回收资源 → 发布结果`）。
  - `src/core/sandbox/l1_sandbox.cpp` 增强：采用 `bwrap` 内存根 + 选择性宿主机系统目录 `--ro-bind` + 非特权 `--ro-overlay /usr/bin`（不支持时自动平滑降级），100% 保留 `.desktop` 原入口路径且同时支持 `/opt/exeharbor-apps`、自定义绝对根（如 `/data/wv-apps`）与 `$HOME`/XDG 三种容器释放模式，宿主机零污染。
  - `src/drivers/display/xvfb_display_driver.cpp` 与 `src/core/monitor/telemetry_monitor.cpp` 增强：当 EWMH 窗口管理器就绪时严格信任 `_NET_CLIENT_LIST`，并自动过滤 Wine 首次初始化配置窗口（`wineboot`/`rundll32`/`Wine` 配置提示窗）与闪屏窗口，避免误判首屏就绪。
  - `src/cli/main.cpp`：实现 `wineverity-cli run` 全部参数选项、信号取消钩子（`SIGINT`/`SIGTERM`）与 `--json` 输出。
- **首次端到端真机实测（`wv-fixture-gui_default_1.0.0_amd64.deb`）**：
  - `verdict=PASS`，固定计划执行通过率 `9/9 (100.0%)`，覆盖率 `9/9 (100.0%)`；
  - 遥测：模板释放 `207 ms`、首次就绪 `3802 ms`、复用 Prefix 二次就绪 `649 ms`、按回车优雅退出 `140 ms`、峰值 PSS `13.9 MiB` / RSS `25.0 MiB`、回收前残留 `0` / 僵尸 `0`、`cleanup_status=OK`。

### M1a-5：端到端总验收回归（第 9.2 节 + A01–A10）全绿通过
- **新增与修复**：
  - `tests/acceptance/run_m1a_acceptance.py`：自动化编排 M1a 全量总验收门禁（契约校验 + 3 套 QtTest + 12 轮真机隔离沙箱运行）。
  - `src/core/engine/test_runner.cpp` & `src/core/monitor/telemetry_monitor.cpp`：修复阻塞轮询循环中未刷新 `QProcess::waitForFinished(1)` 导致闪屏退出（`--splash-exit`）无法瞬间触发 `SPLASH_EXITED_BEFORE_READY` 的缺陷；补充 Wine 首次初始化后台辅助进程（`control.exe`/`iexplore.exe`/`winebrowser.exe`）归类至 `WineInfra`，并独立记录 `sawSplashWindow`。
- **M1a 验收实测结果（Debian 13 trixie `x86_64` · GCC 14.2.0 · Qt 5.15.15 · Wine 10.0）**：
  - `scripts/validate_profiles.py`：7 份模板、30 条用例 100% 通过 v0.2 契约强校验。
  - `ctest`：3/3 QtTest 套件（`test_analyzer`、`test_plan_and_report`、`test_telemetry_and_display`）100% 通过，覆盖 A07、A08、A09、A10 及 B06 去重统计。
  - **A01 + 9.2**：`default`（首启 `3810ms` / 二启 `647ms`）、`custom-abs` `/data/wv-apps`（`3824ms` / `652ms`）、`home-release`（`3823ms` / `649ms`）均通过原入口释放、模板零修改、复用 Prefix 写入精确 2 行 `started`，默认清理宿主机零污染。
  - **A02**：多入口未指定时正确 `BLOCKED / LAUNCH_PLAN_REQUIRED`；指定 `--entry` + `%F` 含空格中文参数（`测试 文档 一.docx`、`表格 报告 二.xlsx`）参数边界精确保留。
  - **A03**：包内软链环精确阻断 `INVALID_ENTRY_SYMLINK_LOOP`、`HIGH` 无 AI 精确阻断 `AI_MODEL_REQUIRED_FOR_HIGH`，且产出可读报告。
  - **A04**：延迟超时（`READY_TIMEOUT`）、闪屏退出（`SPLASH_EXITED_BEFORE_READY`）、纯白屏（`BLANK_WINDOW_NOT_READY` + 截图证据）准确区分。
  - **A05**：拒绝优雅关闭精确记录 `BASE-06=FAIL (GRACEFUL_EXIT_TIMEOUT)` 与回收前残留数，框架强制清理成功后 `cleanup_status=OK` 且不覆盖 `BASE-06` 失败结论。
  - **A06**：12 轮运行生成独立 `run_id` 与隔离报告目录，互不覆盖。
- **里程碑结论**：**M1a（离线后台执行闭环）全部验收达标**；下一阶段进入 **M1b（Qt5 Widgets 树表与 P0–P3 筛选、`Xephyr` 前台可视化 + HUD、WPS 本地文档重开回读、Deepin/Spark 实包验证与双 Wine 记录对比）**。

### M1b-1：跨记录对比引擎、`Xephyr` 前台驱动、Deepin/Spark 解析与后端单元测试（B02 / B03 / B05）
- **实现文件**：
  - `src/core/parity/image_diff.{h,cpp}`：零外部视觉库依赖的纯 Qt `QImage` 图像比对（64-bit 感知哈希 pHash / 汉明距离、标准 Wang SSIM、像素差异占比与三联并排差异高亮热力图生成，分辨率不一致时显式标为 `RESOLUTION_MISMATCH` 不可比）。
  - `src/core/parity/parity_comparator.{h,cpp}`：按 `case_id` 对齐两份运行记录，先校验源包 SHA-256、入口 ID、模板版本与指标口径的可比性，再定位首个功能分歧并输出独立 `comparison_report.md`、`comparison_result.json` 与 `diff_images/`（绝不覆盖原始报告，单侧失败不盲目归因为 Wine 缺陷）。
  - `src/drivers/display/xephyr_display_driver.{h,cpp}`：前台可视化嵌套 `Xephyr` 显示驱动（支持 `-parent <winId>` 嵌入 Qt 画布或独立嵌套窗口，复用 XCB/EWMH/XTest 全套接口）。
  - `src/core/engine/test_runner.{h,cpp}` & `src/cli/main.cpp`：新增线程安全实时阶段/用例/截帧 HUD 回调、`disableProcessTelemetry` 视觉驱动能力边界支持（B02）及 `wineverity-cli compare` / `--display xephyr` 命令。
  - `src/core/analyzer/package_analyzer.cpp`：补齐 Deepin/Spark `info.json` 与 `run.sh` (`BOTTLENAME`/`EXEC_PATH`/`files.7z`) 静态解析。
  - `tests/unit/test_parity_and_compare.cpp`：覆盖 B02（模拟视觉驱动能力边界与缺测指标保 `null`）、B03（对齐分歧与替换数据不可比）、B05（图表图例偏移与三联差异图）及 Deepin/Spark 实包解析。
- **验证结果**：`ctest` 4/4 后端单元测试零警告全绿通过（总耗时 1.37s）。

### M1b-2：Qt5 Widgets 桌面工作台、中英文热切换国际化与前端 GUI 单元测试
- **实现文件**：
  - `src/gui/i18n/i18n.{h,cpp}` & `translations/wineverity_{zh_CN,en_US}.ts`：中英文国际化框架（自动探测系统 `QLocale`，支持右上角一键实时热切换 简体中文 / English 无需重启，可选联动 `QTranslator`/`.qm` 且无外部 `.qm` 时零依赖完整可用）。
  - `src/gui/models/case_tree_model.{h,cpp}`：`CaseTreeModel`（六大功能分类分组、组内按 `P0 → P3` 排序、彩色严重程度与状态渲染）与 `CaseFilterProxyModel`（严重程度 / 分类 / 状态 / 仅看必测 / 搜索词联合筛选，严格保证视图筛选绝不改写顶部统计分母）。
  - `src/gui/widgets/hud_preview_widget.{h,cpp}`：实时可视化监控画布 + 透明 HUD 叠加层 + 实时事件流与 L0 遥测汇总栏。
  - `src/gui/widgets/parity_compare_widget.{h,cpp}`：双运行记录对比视图（一键执行 `ParityComparator`、展示功能/视觉可比性与首个分歧、点击用例预览三联视觉差异热力图）。
  - `src/gui/main_window.{h,cpp}` & `src/gui/main.cpp` & `src/gui/CMakeLists.txt`：完整四标签桌面工作台，支持异步后台执行、安全取消、HIGH 强度必选 AI 联动校验、默认删除临时沙箱选项及一键导出标准 Markdown 报告。
  - `tests/gui/test_gui_workbench.cpp`：QtTest 前端 GUI 单元测试，覆盖中英文热切换、`.deb` 静态分析与树表筛选不改分母、HIGH 无 AI 强阻断校验、以及对比组件渲染。
- **验证结果**：
  - `cmake -DWINEVERITY_BUILD_GUI=ON` 全栈零警告编译通过；
  - `ldd wineverity-cli` 确认 CLI 不链接 `Qt5Widgets`；
  - `ctest` **5/5 前后端单元测试全部通过**（`test_analyzer`、`test_plan_and_report`、`test_telemetry_and_display`、`test_parity_and_compare`、`test_gui_workbench`，耗时 2.72s）。

### M1b-3：中英文双语 README 与文档同步
- 完善中文 [README.md](../README.md) 并新增完整英文版 [README.en.md](../README.en.md)，补充双向语言切换链接、Debian/Ubuntu/Loongnix 构建依赖、CLI/GUI 快速上手、国际化启动与热切换用法、以及全部 5 套前后端 QtTest 与端到端验收回归指南。

### M1c：G1–G3 契约与归档加固、R1–R5 复核修复与执行引擎模块化拆分
- **G1–G3 基础设施**：
  - 新增 `profiles/action_registry.json` 与 `src/core/plan/action_registry.{h,cpp}`，与 `PlanCompiler` 及 `scripts/validate_profiles.py` 同步强校验 36 个动作契约（参数类型/范围、引用绑定顺序、真实 `is_assertion`）；扩展 `IDisplayDriver` / `XvfbDisplayDriver` 支持严格修饰键序的 `sendKeyCombo`、`activeWindow`、`captureRegion` 与 `listOverrideRedirectPopups`。
  - `ResultAggregator::reconcileWithFrozenPlan()` 固定覆盖率分母并对齐早停未执行用例（G2）；`ReportWriter::publish()` 采用同文件系统 staging + `.published` 最后落盘 + 失败回滚，并支持 `IReportStorage` 注入校验（G3）。
- **执行引擎模块化拆分（原 1,555 行 `test_runner.cpp` → 9 个职责单一模块，`test_runner.cpp` 精简至 ~258 行纯阶段编排）**：
  - `src/core/engine/step_result.h`：统一 `StepOutcome` / `StepResult`；
  - `src/core/engine/run_session.{h,cpp}`：单次 `run_id` 独占资源、冻结 `ActionRegistry`、单调时钟预算与幂等资源回收（并修复 `L1Sandbox` 部分初始化失败后目录泄漏）；
  - `src/core/engine/run_recorder.{h,cpp}`：事件序号、`events.jsonl` 写入、截图落盘、I/O 错误追踪、用例终态去重回调与强制清理前证据归档；
  - `src/core/engine/run_finalizer.{h,cpp}`：幂等 `finish()`、至多一次发布与清理、G3 发布失败结论重算；
  - `src/core/engine/step_executor.{h,cpp}`：按 `ActionRegistry` 统一分发全部 19 个已实现 M1 动作，维护用例级隔离的 `StepExecutionContext`；
  - `src/core/engine/gui_lifecycle.{h,cpp}`：沙箱准备、原入口校验、启动、就绪/尺寸校验（R1）、登录窗识别（R2）、优雅退出与二次启动（R4）；
  - `src/core/engine/ui_actions.{h,cpp}`：截帧、非白屏、热键、锚定弹窗菜单校验（R2）与统一 `assert_window_responsive`（`BASE-05` 与领域用例共享）；
  - `src/core/engine/telemetry_actions.{h,cpp}`：进程快照、稳态等待、存活、内存/CPU 采样与 OOM 断言；
  - `src/core/engine/case_executor.{h,cpp}`：统一适用性预检（R3）、取消/依赖/登录前置门禁（R2/R4）、能力与动作实现预检、用例执行与缺陷落库；
  - `src/core/report/archive_validator.{h,cpp}`：共享归档完整性校验器（R5），由 `ReportWriter::verifyArchivedReplay()` 与 `ParityComparator::compareRuns()` 共同调用，CLI 新增 `compare --allow-legacy-unmarked` 显式旧版兼容开关；
  - `src/gui/main_window.{h,cpp}`：增加运行代次 `m_activeRunGen` 过滤过期异步回调与 `closeEvent` / 析构期安全取消等待收尾。
- **验证结果（Debian 13 trixie `x86_64` · GCC 14.2.0 · Qt 5.15.15 · Wine 10.0）**：
  - `python3 -B scripts/validate_profiles.py`：7 份模板、30 条用例、36 个动作契约 100% 通过。
  - `build/m1c`（Debug + GUI + XCB）：**7/7 CTest 全部通过**（`test_analyzer`、`test_plan_and_report`、`test_telemetry_and_display`、`test_parity_and_compare`、`test_m1c_g1_g3`、`test_m1c_review_r1_r5` [10/10]、`test_gui_workbench` [10/10]），零编译警告。
  - `build/fixtures`（MinGW 交叉编译含 `--corner-indicator`）+ `build/m1a` + `python3 -B tests/acceptance/run_m1a_acceptance.py`：**6/6 单元测试 + 9.2 + A01–A10 + R1–R5 真实 Wine 端到端回归全部通过**（R1 `s3_custom`/`800x600` 失败、R2 `--corner-indicator` 拒绝误报且 `--login-dialog` `BLOCKED/LOGIN_REQUIRED` 零缺陷、R3 `WINDOWS` 用例 `N/A` 零截图覆盖率 `8/8 (100.0%)`、R5 裸 `result.json` `compare` 非零退出且完整发布包正常比对）。

### M1c 第三轮复核修复（T1–T9 全闭环）
保留现有执行引擎模块化架构，按三个批次先写失败复现测试再完成修复并验证：
- **第一批（T1–T3）**：
  - **T1（二次启动真实闭环）**：`--verify-second-launch` 在冻结计划阶段自动挂载独立用例 `BASE-02-REUSE`（依赖 `BASE-06`），复用 `GuiLifecycle` / `UiActions` 同一套候选窗、尺寸、非白屏、响应与优雅退出判据并记录 `attempt=1/2`；二次启动退出码 42 / 无窗口 / 白屏 / 尺寸不足 / 拒绝关闭 / 退出超时 / 取消均不再静默通过，且不重复计数 `BASE-02` / `BASE-06`。
  - **T2（GUI 首次导入开始按钮状态）**：在 `MainWindow` 统一 `validateStartPreconditions()` 与 `updateStartButtonState()`，分析成功/失败、路径编辑、切换入口/模板/策略/强度/AI 及任务结束均实时刷新按钮启用状态；离屏 QtTest 直接检查实际开始按钮并模拟鼠标点击触发单次运行。
  - **T3（对比器按用例与步骤校验规则等价性）**：`ParityComparator::compareRuns()` 新增 `diffCaseContract()` 按用例与步骤比对动作、断言、参数及关联阈值；规则变更的用例标记 `rule_comparable=false` / `NON_COMPARABLE`、列出具体变更字段并排除出首次产品回归分歧，同时保留其余契约一致用例的正常可比性与真实回归检出。
- **第二批（T4–T7）**：
  - **T4（菜单身份校验与提示窗过滤）**：扩展 `PopupWindowInfo` 与 `XvfbDisplayDriver::listOverrideRedirectPopups()` 采集 `_NET_WM_PID`、`WM_TRANSIENT_FOR`、`_NET_WM_WINDOW_TYPE` 与标题；排除 `tooltip`/`notification`/`splash`/`dnd` 与跨进程/跨父窗弹窗；`action_registry.json` 与 `utility_tool.json` 支持声明 `expected_menu_names` / `expected_menu_items`（`string_array` 类型校验），`UiActions::assertMenuState()` 结合驱动元数据或高亮归一化裁剪 OCR 核验菜单身份，精确区分 `File`（`PASS`）、`Format`（`FAIL/WRONG_MENU_OPENED`）、无身份信号（`BLOCKED/MENU_IDENTITY_UNVERIFIABLE`、0 缺陷），并在失败/受阻留证后自动 `Escape` 收尾不污染后续用例；`fixture_app.c` 独立新增 `--format-menu`。
  - **T5（窗口成长截图更新与多窗候选重评估）**：`GuiLifecycle` 抽离 `selectBestWindowCandidate()` 每次轮询综合评估入口归属、窗口角色（排除辅助工具面板）、非空白与断言尺寸，不再锁定首个小工具窗；`assert_window_ready` 始终保存满足断言时的当前帧并置为 `BASE-02` 主证据，`s2`/`s3` 分别记录 `first_window_map_ms` 与 `first_ready_ms`；`fixture_app.c` 新增 `--grow-after-ms`。
  - **T6（阶段内稳定拓扑排序与跨阶段逆依赖拒绝）**：`PlanCompiler::validateCases()` 在编译期拒绝跨阶段逆向依赖与循环依赖；`PlanCompiler::sortStageCasesTopologically()` 采用最小堆稳定 Kahn 拓扑排序，独立用例保持模板原相对顺序。
  - **T7（归档跨文件一致性与回放强制摘要校验）**：`ArchiveValidator::validateReportDir()` 交叉校验 `replay_recipe.json`、`baseline_metrics.json`、`payload_locator.json` 与 `result.json` 的 `run_id`/`entry_id`/计划用例/遥测/载荷元信息（混用记 `ARCHIVE_CROSS_FILE_MISMATCH`）；`ReportWriter::verifyArchivedReplay()` 强制要求 64 位十六进制 SHA-256（缺失记 `SOURCE_PAYLOAD_HASH_MISSING`）。
- **第三批（T8–T9）**：
  - **T8（遥测去静默截断、真实预热与持续 CPU 窗口）**：移除 `telemetry_actions.cpp` 3s/2s/1s 静默截断；`baseline_l0.json` 调整为 `BASE-04` 11s/500ms（5s 预热后 `>=10` 样本）、`BASE-05` 16s/1s（满足 15s 持续高负载窗口）；`TelemetryMonitor::evaluateSustainedHighCpu()` 仅对连续达标高 CPU 告警（消除单点峰值误报）；事件显式记录 `duration_source`（`plan`/`override`）并分别输出 `process_alive` 与 `trend_determinable`。
  - **T9（安装规则与无 XCB 构建）**：根 `CMakeLists.txt` 补齐 `share/wineverity/profiles/*.json`（含 `action_registry.json`）安装规则；`src/drivers/CMakeLists.txt` 与 `XvfbDisplayDriver`/`XephyrDisplayDriver` 按 `WINEVERITY_ENABLE_XCB` 条件链接与编译桩实现，关闭 XCB 后无直接 `xcb` 依赖且非显示类 CLI 命令（`--version`/`probe-host`/`analyze`/`compare`）全部可用。
- **全量验证结果（Debian 13 trixie `x86_64` · GCC 14.2.0 · Qt 5.15.15 · Wine 10.0 · Xvfb · Openbox · bwrap）**：
  - 模板契约校验：`python3 -B scripts/validate_profiles.py` 通过（7 文件、30 用例、36 动作）。
  - Debug 全量单元测试（`build/m1c` + GUI + XCB）：**8/8 CTest 全部通过**（含新增 `test_m1c_review_round3` 覆盖 T1、T3–T8 及 `test_gui_workbench` T2 离屏 GUI 实测点击）。
  - 真实 Wine 端到端验收（重编 `build/fixtures` + `build/m1a` + `python3 -B tests/acceptance/run_m1a_acceptance.py`）：**7/7 单元测试 + 9.2 + A01–A10 + R1–R5 + T1–T8 全部通过**（含实机 Wine 下二次启动退出 42 判 `FAIL`、阈值变更对比排除回归、`--format-menu` 判 `WRONG_MENU_OPENED`、`--grow-after-ms 1200` 产出 `912x676` `s3_custom` 截图、逆序依赖 `9/9 PASS`、混用归档判 `ARCHIVE_CROSS_FILE_MISMATCH`、默认计划遥测产出 `memory_trend=stable` 与 16s CPU 窗口）。
  - 部署与无 XCB 验证：`-DWINEVERITY_BUILD_GUI=OFF -DWINEVERITY_ENABLE_XCB=OFF -DBUILD_TESTING=OFF` 零警告编过、`readelf -d` 无直接 `xcb` 依赖、`--version`/`probe-host`/`analyze`/`compare` 全通；`cmake --install` 正确安装全部 8 份 `share/wineverity/profiles/*.json`，隔离目录运行验证通过。
  - 未实机验证项：真实桌面前台 `Xephyr` 交互、WPS 等大型商业安装包、LoongArch64/ARM64 宿主机及 Windows 原生后端仍待后续阶段验证。

---

### M1b 真实应用闭环（领域动作、多生命周期、只读解包缓存、模板继承与 CoW OverlayFS）
- **核心能力实现**：
  - **15 项领域动作 + P3 视觉基准断言**：在 `profiles/action_registry.json`（38 项契约动作，37 项已实现，仅 M3 `vm_restore_snapshot` 预留 `implemented: false`）与 `ActionRegistry`/`validate_profiles.py` 中补齐 `double`/`int_array` 参数校验，新增并注册：
    - `src/core/engine/document_actions.{h,cpp}`：`save_document_to_task_dir`、`close_and_reopen_document`、`assert_document_contains_token`（OOXML `.docx`/`.xlsx`/`.pptx`、ODF、RTF、UTF-16/UTF-8 解码与可选 UI 剪贴板回读）、`export_secondary_format`、`assert_file_nonempty`（校验 `%PDF-` / ZIP 魔数与路径穿越拦截）；
    - `src/core/engine/mock_http_server.{h,cpp}` & `src/core/engine/network_actions.{h,cpp}`：独立线程 POSIX `127.0.0.1:0` Mock HTTP/1.1 服务、`start_mock_http_server`、`assert_mock_http_hit`、`trigger_mock_download`、`assert_download_sha256`、`scan_task_listening_ports`（`::readlink` `/proc/<pid>/fd` + `readAll()` `/proc/net/{tcp,tcp6,unix}`）；
    - `src/core/engine/ui_actions.{h,cpp}` & `XvfbDisplayDriver`：`click`、`assert_visible`、`assert_visual_match`（G5/B05 SSIM/diffRatio/pHash 与 `_diff.png` 三联热力图，`REFERENCE_IMAGE_MISSING` 缺失保护）、`type_text`、`type_unique_token`（`xclip` 剪贴板 UTF-8 粘贴 + `waitForBytesWritten` 同步）、`resize_window`（窗口坐标边界钳制 + 越界 `captureRegion` 回退，修复 X11 `BadMatch`）；
  - **多生命周期策略与多窗过渡**：新增 `src/core/engine/lifecycle_strategy.{h,cpp}` 统一分发 `GUI`/`TRAY`/`SERVICE`/`CLI` 就绪、响应与退出策略；`GuiLifecycle::ensureLiveMainWindow()` 支持商业应用闪屏/欢迎壳关闭后重绑定真实主窗（记录 `WINDOW_REBOUND`，不掩盖现有窗口 ANR）。
  - **只读解包缓存与 CoW OverlayFS**：新增 `src/core/sandbox/prepared_package.{h,cpp}` 实现按 SHA-256 复用的只读 `.deb` 根树缓存；`L1Sandbox` 对非 `.deb` 本地启动脚本/目录在内核支持时自动使用 `bwrap` 非特权 Copy-on-Write OverlayFS 挂载（保护宿主机原始 Wine 前缀零写入），并在清理阶段递归恢复 OverlayFS `0000` `work/` 目录权限以确保 `CleanupStatus::Ok` 零残留；支持显式 `WINE`/`WINE_BUILD` 路径只读挂载。
  - **应用级 Profile 继承（`extends`）**：`PlanCompiler` 与 `scripts/validate_profiles.py` 递归加载 `profiles/apps/**/*.json`，新增 [profiles/apps/wps/writer.json](../profiles/apps/wps/writer.json)（`APP_WPS_WRITER` 继承 `PROFILE_OFFICE` 并给予 `+15` 特异度加分）。
- **验证结果**：
  - `tests/unit/test_m1b_domain_actions.cpp`：10/10 全部通过。
  - 真实 Wine 10.0 验收 `tests/acceptance/run_m1b_domain_acceptance.py`：**5/5 全部通过**（Office B01 中文 UTF-8 `.docx` 回读 + PDF 导出、反造假 `--corrupt-save` `DOCUMENT_TOKEN_MISMATCH` 与 B04 `--corrupt-pdf` P2 故障隔离、Browser Mock HTTP + 8192B 下载 SHA-256、Media XCB `960x600 -> 1280x800` 缩放、Service Winsock2 监听端口 `/proc` 检出）。
  - 真实商业软件 **WPS Office 12.1.0.30321** 非破坏隔离验证（原 4.0 GB 前缀 `prefix-wps-x86` 经 CoW OverlayFS 保护，前后 `stat` `mtime_ns`/`size` 100% 一致）：
    - `wineverity-cli analyze` 完整解析实包 `wps.exe` PE32 资源与导入表（`Zhuhai Kingsoft Office Software Co.,Ltd` / `WPS Office 12,1,0,30321` / `i386` / `gui`）；OOXML 文本抽取正确读取实包生成的 `test-edit.docx`、`et-edit.xlsx`、`wpp-edit.pptx` 中文内容；
    - 系统 Wine 10.0 下 L1 隔离实跑：`BASE-01`~`BASE-04` 通过（7.77s 拉起 `900x480` 窗、6 个业务进程、Peak RSS `2356.8 MiB`），随后如实检出 Wine 10.0 下 WPS 窗口无响应（`BASE-05 FAIL WINDOW_UNRESPONSIVE_ANR`）且 `CLEANUP: OK` 零残留；本地 Wine 11.16 源码构建目录因隔离内引用外部源树返回 `exit=139`，引擎如实判 `BASE-02 FAIL PROCESS_EXITED_BEFORE_READY` 且 `CLEANUP: OK`。

---

### M2：Win32 控件探针、隐私脱敏、AI 网关、限时压测、HIGH 探索与 VNC 人工接管
- **核心模块实现**：
  - **Win32 控件树探针与无字体 SoM 标注**：新增 `src/probes/win32_probe/wv_win32_probe.c`（由 `build_fixtures.sh` 交叉编译为 `wv-win32-probe-{x86,x64}.exe`，检测到 `ES_PASSWORD` 先行屏蔽绝不调用 `GetWindowTextW` 读取密码）与 `src/core/probe/control_probe.{h,cpp}`（自动暂存至 `taskFilesDir` 并在 `L1Sandbox` 共享任务级 `/tmp` 绑定下直连运行中 `wineserver` socket，叠加 C++ 二次敏感/破坏性分类）；新增 `src/core/probe/som_annotator.{h,cpp}`，采用纯像素 5×7 位图绘制 `[REDACTED]` 与 `[1]..[N]` 编号徽章，零 `QFont`/`QGuiApplication` 依赖，确保无头 `QCoreApplication` CLI 安全运行。
  - **隐私红线与 AI 网关（IP-1 / IP-2 / IP-3 / IP-4 / IP-6）**：新增 `src/core/ai/privacy_guard.{h,cpp}`（自动脱敏密码、Bearer/API Key、邮箱、手机号、宿主机 `/home/<user>` 与 `C:\users\<user>` 路径及敏感 JSON 键，登录/密码/支付界面直接阻断外发 `PRIVACY_BLOCKED`）；新增 `src/core/ai/ai_gateway.{h,cpp}`（`Qt5::Network` 实现 OpenAI 兼容 / Ollama `HttpAiTransport`，支持健康预检、调用预算、<=2 次 Schema 重试、作用域缓存与失败只读诊断）。
  - **限时高频压测与动态探索沉淀**：新增 `src/core/engine/stress_actions.{h,cpp}`（`stress_hotkey_burst` 与 `stress_approved_controls`，严禁在 `LOW` 模式运行，遵守 `stress_profile` 与失焦/敏感窗即停冷却）；新增 `src/core/engine/high_explorer.{h,cpp}`（Stage 3b 生成独立计数的 `TC-AI-EXP-*` 动态用例、调用 IP-4 视觉复核、自动落盘强制 `LOW` 约束的 `replay_bundle/dynamic_cases.json` 与 `--export-dynamic-profile` 导出）。
  - **本地 VNC 人工登录接管**：新增 `src/core/engine/vnc_takeover.{h,cpp}`，仅监听 `127.0.0.1` 的临时 `x11vnc` + 预置 `0600` 8 位一次性随机密码（绝不写入日志，结束后销毁），支持暂停/恢复、失效窗口句柄清理与登录后主窗重验证。
  - **CLI / GUI / 报告全链路接线**：扩展 `src/cli/main.cpp`（`--ai-*`、`--login`、`--vnc-timeout-ms`、`--export-dynamic-profile`）、`src/gui/main_window.{h,cpp}`（中英文 AI 配置对话框 + `QueuedConnection` 非死锁 VNC 接管弹窗）、`src/core/report/report_writer.cpp`（Markdown 第 7/8 节：AI 探索与视觉复核摘要、IP-6 故障诊断）、以及根 `CMakeLists.txt` 可选安装 `share/wineverity/probes/wv-win32-probe-{x86,x64}.exe`。
- **全量验证结果（Debian 13 trixie `x86_64` · GCC 14.2.0 · Qt 5.15.15 · Wine 10.0 · bwrap 0.11.0）**：
  - 模板契约校验：`python3 -B scripts/validate_profiles.py` 通过（8 文件、30 用例、38 动作）。
  - Debug 全量前后端单元测试（`build/m1c` + GUI + XCB）：**10/10 CTest 全部通过**（含新增 `test_m1b_domain_actions` [10/10]、`test_m2_probe_ai_takeover` [9/9]、`test_gui_workbench` 新增 M2 AI 配置与 HIGH 启动测试，耗时 154.7s）。
  - 4 套真实 Wine 10.0 端到端回归全部连续通过且零 `/tmp/wv-sandbox-*` 残留：
    1. `tests/verify_probe_and_fixture.py`：PASS；
    2. `tests/acceptance/run_m1a_acceptance.py`（9/9 CTest + 9.2 + A01–A10 + R1–R5 + T1–T8）：ALL PASSED；
    3. `tests/acceptance/run_m1b_domain_acceptance.py`（B01/B04/Browser/Media/Service）：ALL 5/5 PASSED；
    4. `tests/acceptance/run_m2_acceptance.py`（HIGH 不可达阻断、真实 Win32 探针 3 控 1 批 + `stress_approved_controls` + IP-1/IP-2/IP-4 + `LOW` 导出、`--login-dialog` `PRIVACY_BLOCKED` 0 次 VLM 外发、Office HIGH `stress_hotkey_burst`）：ALL 4/4 PASSED。
  - 无 XCB 裁剪与部署验证：`-DWINEVERITY_BUILD_GUI=OFF -DWINEVERITY_ENABLE_XCB=OFF -DBUILD_TESTING=OFF` 零警告编过、`readelf -d` 无直接 `xcb` 依赖、`cmake --install` 完整安装全部 8 份模板（含 `apps/wps/writer.json`）及双架构 Win32 探针。
  - 待后续阶段验证项：M3 Windows 原生/VM 复测后端（DirectVNC/QEMU/VirtualBox/VMware 与 IP-5）、真机前台 `Xephyr` 桌面交互、以及 LoongArch64/ARM64 跨架构实机转译验证。

---

### 2026-12-17：第四轮复核四阶段全部落地（F1–F5 & T3/T4/T7 修复 + 产品规格 + 按应用回归包/离线固定压力回放 + Wine API 反向索引与原生 C 测试闭环）

- **第一阶段 · 8 项缺陷反例先行修复（F1–F5、T3、T4、T7）**：
  - **F1（零负载压测）**：`src/core/engine/stress_actions.cpp` 完整记录 `planned_count`、`min_required_count`、`dispatched_count`、`effective_response_count`、`actual_rate_hz`、`actual_duration_ms`、`stop_reason`、`recovered_responsive`、`recovery_ms`；零负载（`STRESS_ZERO_LOAD`）或低于最低负载门槛（`STRESS_LOAD_INSUFFICIENT`）拒绝判通过，保留已证实崩溃/恢复失败。
  - **F2（动态探索 ID 碰撞丢失失败）**：`high_explorer.cpp` 对每次提案严格递增分配唯一 `TC-AI-EXP-NNN`；`run_recorder.cpp` 检测意外 `case_id` 冲突并显式告警保留（`DUPLICATE_CASE_ID_CONFLICT`），绝不静默覆盖失败。
  - **F3（AI 断言替换与导出 LOW 失败）**：`high_explorer.cpp` 原样执行 `assert_window_responsive` / `assert_visible` 且拒绝未知动作；`TestCaseSpec::toJson()` 序列化补齐 `steps[].id/action`，打通 HIGH 发现 → 导出 → 关 AI → LOW 重新编译执行闭环。
  - **F4（文档未重开仍通过）**：`document_actions.cpp` 与 `office.json` / `apps/wps/writer.json` 默认启用 `verify_ui_readback=true`，结合关闭态变化检查 + 剪贴板哨兵 `Ctrl+A`/`Ctrl+C` 回读，区分 `DOCUMENT_NOT_REOPENED_IN_UI` / `UI_READBACK_TOKEN_MISMATCH` / `UI_READBACK_UNAVAILABLE`；Win32 样本 `fixture_app.c` 补齐 `Ctrl+A`、`[closed]` 标题、`--no-reopen` 与 `--profile-menu` 反例开关。
  - **F5（错误模板与登录前置条件）**：`plan_compiler.cpp` 拒绝未知显式模板（`UNKNOWN_PROFILE`）、缺失父模板（`MISSING_PARENT_PROFILE`）与继承环（`PROFILE_INHERITANCE_CYCLE`）；`gui_lifecycle.cpp` 与 `case_executor.cpp` 按正向证据判定 `OFFLINE_OR_LOGGED_IN` / `NEW_DOC_OPENED`，登录框活跃且 `login_strategy=skip` 时对非登录前用例实现 0 业务输入、0 误报缺陷。
  - **T3（运行时覆盖进入冻结契约）**：`RunSession::applyRuntimeOverridesToFrozenPlan()` 将 `--ready-timeout-ms` 等覆盖值物化到 `plan.thresholds`、`steps[].params` 与 `plan.effective_overrides`，`ParityComparator` 逐项比对并标为 `NON_COMPARABLE` 且不计入 `first_divergence_case_id`。
  - **T4（菜单整词匹配）**：`ui_actions.cpp` 英文按完整词/短语匹配、中文按边界别名匹配，拒绝 `Pro[file]` 与 `Re[new] membership` 误认。
  - **T7（归档声明证据逐项校验）**：`ArchiveValidator` 区分 `reportReadable` / `evidenceComplete` / `comparable`，缺失任意已声明事件/截图/遥测文件时返回 `ARCHIVE_EVIDENCE_MISSING`。
- **第二阶段 · 产品说明阅读、版本识别与 P0–P3 用例生成（`src/core/spec/requirements_spec.*`）**：
  - 实现本地文档解析（`spec-extract`）、内容 SHA-256 指纹、版本范围核对、文档/版本变化增量标 `pending_review`、`doc_specified`/`windows_verified`/`inferred_unconfirmed` 分列约束、`confirmed`/`pending_review`/`conflict` 审核状态、P0–P3 草稿用例生成以及计划覆盖度核查（`spec-check` 与报告渲染）。
  - 为试点应用建立 `profiles/apps/utility_fixture/main/requirements.json` 与 `profiles/apps/wps/writer/requirements.json`（与表格/演示分档且不污染 Profile 自动发现）。
- **第三阶段 · 按应用版本化回归包与离线固定压力回放（`src/core/regression/regression_pack.*`）**：
  - 每次运行自动在 `replay_bundle/` 输出 `regression_manifest.json`，含压测时自动输出基于语义目标的 `stress_recipe.json` 与 `stress_result.json`。
  - 实现 `archive-regression`（按 `<app_id>/<entry_id>/<app_build>/<run_id>` 追加归档、绝不自动覆盖已审批基线）、`approve-baseline`（拒绝未完成/零负载/诊断追踪跑）与独立离线模式 `FixedStressReplay`（`replay-stress`，不改动 `LOW`/`HIGH` 契约、支持控件位置变化后按语义重定位、禁止新增 AI 动作）。
- **第四阶段 · Wine API 反向索引、原生格式 Wine C 测试与变更驱动选测（`src/core/wine_trace/wine_call_index.*` + `tests/wine_native/`）**：
  - 正常跑与限量诊断追踪跑（`--trace-wine-api --trace-modules ...`）严格分离：正常跑写 `not_collected` 零伪造；诊断跑启用 `+relay,+timestamp` 解析脱敏归属并输出 `wine_calls.jsonl` 与 `wine_tests.json`，对比时以 `DIAGNOSTIC_TRACE_TIMING_EXCLUDED` 排除时延，且未经原生 Windows 实测对照严禁标为 `confirmed_wine_compat_bug`。
  - 新增符合上游 Wine `include/wine/test.h` 格式、零应用依赖的 `user32_menu_focus_test.c`（17/17 PASS）与 `kernel32_doc_roundtrip_test.c`（21/21 PASS），以及 `select-regression` 变更驱动快速选测命令。
- **端到端验证**：
  - 新增 4 套 QtTest 单元测试（`test_round4_f1_f5_t3_t4_t7`、`test_phase2_requirements_spec`、`test_phase3_regression_pack`、`test_phase4_wine_index`），全部通过；
  - 新增真实 Wine 10.0 验收脚本 `tests/acceptance/run_round4_phase1_acceptance.py`（7/7 PASS）与双试点闭环演示 `tests/acceptance/run_round4_pilot_demo.py`（7/7 PASS：工具类菜单压测 + 办公/WPS 文档读写压测，完成规格检查 → 归档审批 → 诊断追踪 → 变更选测 → 原生 Wine C 测试 → 离线历史配方回放 → 新旧对比零分歧）。

---

### 2026-12-17（第五轮复核修复 · R1–R9 全部落地与真实 Wine 10.0 全闭环验收）

按第五轮复核清单先补充失败复现反例套（`tests/unit/test_round5_r1_r4.cpp`、`tests/unit/test_round5_r5_r9.cpp`），逐项验证先红后绿并完成全部修复与真实 Wine 10.0 端到端闭环：

- **P0 修复（R1–R4）**：
  - **R1（基线审批硬校验与原子切换）**：`src/core/regression/regression_pack.cpp` `approveBaseline()` 严拒 `FAIL`/`INCOMPLETE`/`CONDITIONAL_PASS`、诊断追踪跑及缺失/损坏/空数组/未达负载/恢复失败的压测产物，通过后晋升 `candidate_stress_recipe -> approved_fixed_recipe` 并以临时文件 + `std::rename` 原子更新指针与索引，失败时原基线指针/索引零改动。
  - **R2（固定压测可比性与回归拦截门禁）**：`compileFixedStressPlan()` 完整冻结并保留源运行的 `required`、`depends_on`、`requires`、`stress_profile`、`timeout_ms` 与实际生效的 `target_descriptors`；`ParityComparator` 新增 `--cases <csv>` 定向比较与 `regression_gate_passed`，任一目标缺失或 `NON_COMPARABLE` 均阻断放行，注入卡死稳定归类 `DIVERGED_B_FAIL`。
  - **R3（单调时钟限速限次与响应分离）**：`src/core/engine/stress_actions.cpp` 统一引入单调时钟 `StressPacer`，按绝对时隙调度并严格受 `planned_count` / `duration_ms` 双上限约束、落后跳过过期时隙（1 Hz × 1 s 严格派发 1 次，实机双按钮工具 36/36、办公 45/45 零失控）；分离焦点完好计数（`focus_intact_count`）与可观察响应探针（`observed_feedback_probes` / `responsive_feedback_probes`）。
  - **R4（文档关闭失效与错文件校验）**：`src/core/engine/document_actions.cpp` 在 `Ctrl+W` 后增加主动剪贴板哨兵探针核验旧内容确实离开编辑区（`DOCUMENT_CLOSE_NOT_VERIFIED` / `CLOSE_STATE_UNOBSERVABLE`），并在 `Ctrl+O` 后校验目标文件名（`WRONG_DOCUMENT_REOPENED`），彻底拦截 `--no-close --no-reopen` 旧编辑区残留与 `--wrong-reopen`。
- **P1 修复（R5–R9）**：
  - **R5（离线回放护栏与多控件均衡重定位）**：分离 `candidate_stress_recipe` 与 `approved_fixed_recipe`，启动前严格校验 `allow_offline_replay`、`audit_status`、`recipe_sha256`、`app_id` 与 `entry_id`（不匹配或禁用时 0 派发阻断，显式验证新版提供 `--allow-target-override`）；保存全部语义目标及顺序，逐一唯一重定位并统计 `per_target_counts`（缺失或歧义直接阻塞）。
  - **R6（逐模块覆盖核算与动态消费选测）**：`src/core/wine_trace/wine_call_index.cpp` 按模块逐一计算 `uncovered_modules` 与 `candidate_only_modules`（混合变更 `user32+dwrite` 稳定触发 `escalation_required=true`），配方严格解析自当前 `approved_baseline.json` 指针（`selected_approved_baselines`）；试点脚本直接消费 `select-regression` 输出，取消硬编码。
  - **R7（Wine `+relay` 时钟对齐与调用栈配对）**：`L1Sandbox` 在诊断模式下经沙箱只读覆盖 `user.reg` 注入 Wine 官方 `RelayInclude`（不改动只读模板目录，将 ~909 MB 启动噪音压至 ~0.6–3.6 MB 且 `log_truncated=false`）；`StepExecutor`/`RunRecorder` 统一使用与 Wine 10.0 `+timestamp` 同源的 `CLOCK_MONOTONIC_RAW`；`WineCallIndex` 用每线程调用栈配对 `Call`/`Ret`（缺返回留 `unknown_no_ret`），移除未命中时回填全部用例逻辑，严格区分 `has_candidate_native_test` 与 `minimal_repro_extracted`，并验证固定压测配方诊断模式准确归属 `TC-UTL-002`、`TC-UTL-004`、`TC-OFF-001`、`TC-OFF-003`。
  - **R8（产品规格严格身份绑定与变更同步）**：`RequirementsSpecManager::discoverForEntry()` 强制校验应用+入口（支持显式 `app_aliases`/`entry_aliases`，阻止 `acme-calculator` 借通用模板带入他品说明）；新增真实源码文档 `docs/products/{utility_fixture_spec,wps_writer_help}.md` 及对应 SHA-256 与 CMake 安装规则；顶层版本冲突或来源文件漂移强制受影响条款进入 `pending_review`（`confirmed_covered=0`）；接入 `wineverity-cli spec-sync` 并在计划与报告中分列 `planned_linked_ids` / `executed_passed_ids`。
  - **R9（稳定语义动态用例 ID 与强制语义重定位）**：`HighIntensityExplorer` 按动作+语义目标+断言哈希生成稳定 `TC-AI-{CLK,KEY,RESP,VIS}-<hex6>`（保留同轮重复提案 `-2/-3` 去重保护 F2），所有已执行动态契约原子写入 `replay_bundle/dynamic_cases.json` 供 `ParityComparator` 比对；`UiActions::click()` 对声明语义目标的点击强制经控件探针唯一重定位并检验点击后响应，目标丢失/探针不可用时 0 点击阻塞、绝不回退旧坐标。
- **全量验证结果（Debian 13 trixie `x86_64` · GCC 14.2.0 · Qt 5.15.15 · Wine 10.0 · Xvfb · bwrap）**：
  - 声明验证边界：实机运行基于 Wine 10.0、Xvfb、x86 Win32 双控件工具/办公样本与本地模拟 AI 服务；Qt 模拟驱动单测另行独立覆盖；**未验证**真实商业 WPS 闭环、真实云端大模型、原生 Windows 基线或跨架构（LoongArch64/ARM64）运行。
  - `python3 scripts/validate_profiles.py`：8 份模板、30 条用例、38 个动作契约全部通过。
  - `build/m1c`（GUI + XCB + 全部前后端单元测试）：**16/16 CTest 100% 通过**（含新增 `test_round5_r1_r4` [6/6]、`test_round5_r5_r9` [7/7] 与 `test_gui_workbench`，耗时 114.54s）。
  - `build/cli-noxcb`（无 GUI / 无 XCB）：零警告编译通过，`readelf -d` 确认无 `libxcb` 与 `Qt5Widgets` 直接依赖；`cmake --install` 完整安装全部模板、`requirements.json`、`docs/products/*.md` 与双架构 Win32 探针。
  - 真实 Wine 10.0 端到端全套验收零残留通过（`/tmp/wv-sandbox-*` 与 `/tmp/wv-wine-native-*` 均为空）：
    1. `tests/acceptance/run_round4_pilot_demo.py`：**7/7 PASS**（R8 审阅/同步同一规格 → 双按钮工具 `36/36` [`Ping Action` 18/18 + `Second Action` 18/18] 与办公 `45/45` 归档审批 + R1 拒绝 `--profile-menu` FAIL 审批 → R7 `CLOCK_MONOTONIC_RAW` 诊断归属 `TC-UTL-002`/`TC-UTL-004`/`TC-OFF-001`/`TC-OFF-003` → R6 混合 `user32+dwrite` 告警并动态选测 → 原生 Wine C 测试 0 失败 → 离线固定压测含双按钮位移重定位 `MATCH_PASS`/`rule_comparable=True`/`gate_passed=True` → 注入 `WV_FIXTURE_HANG_AFTER_CLICKS=18` 卡死捕获 `DIVERGED_B_FAIL` 且 `regression_gate_passed=False` 拦截放行）；
    2. `tests/acceptance/run_round4_phase1_acceptance.py`：**7/7 PASS**（含 R4 `--no-close --no-reopen` / `--wrong-reopen` 与 R9 `--shift-buttons` 离线 LOW 语义重定位）；
    3. `tests/verify_probe_and_fixture.py`：PASS；
    4. `tests/acceptance/run_m2_acceptance.py`：**4/4 PASS**；
    5. `tests/acceptance/run_m1b_domain_acceptance.py`：**5/5 PASS**。

---

### 2026-12-17（第六轮复核修复 · R1–R9 深度反例闭环与真实 Wine 10.0 全量复验）

按第六轮复核清单分两批先补失败反例套（`tests/unit/test_round6_batch1.cpp` [4/4 先红]、`tests/unit/test_round6_batch2.cpp` [5/5 先红]），逐项修复并复验全绿：

- **第一批 P0（R1、R2、R4、R5 · 防止误放行与错派发）**：
  - **R1（同运行全证据交叉校验与事务回滚）**：`src/core/regression/regression_pack.cpp` `approveBaseline()` 在改动任何文件前先核验 `regression_manifest.json`、`result.json`、冻结 `plan`、`stress_recipe.json`、`stress_result.json` 与 `regression_index.json` 可读且同属同一 `run_id` 与应用/入口/版本；核对配方 `source_run_id` 与规范 SHA-256，从冻结计划独立重算总预算及逐目标配额/下限（拒绝自报降低门槛或缺失 `per_target_counts`）；提交前校验全部备份可读，任一写入失败自动全量回滚。
  - **R2（全选中目标均需 `MATCH_PASS` + 保留筛选参数）**：`src/core/parity/parity_comparator.{h,cpp}` 单列 `common_fail_cases`，要求选中目标集合非空、完整可比且逐项 `MATCH_PASS` 才允许 `regression_gate_passed=true`（`MATCH_PASS` 与 `MATCH_FAIL` 并存时阻断放行）；`StressRecipeStep` 与 `compileFixedStressPlan()` 完整保留 `target_name`/`target_role`/`target_class` 筛选参数以维持可比性。
  - **R4（剪贴板哨兵未更新不得充当关闭证明）**：`src/core/engine/document_actions.cpp` 区分 `sentinel_unchanged`/`copy_failed`/`stale_token_detected`/`replaced_without_token`，剪贴板未更新时绝不视为关闭证据，须凭独立的标题/画面关闭态变化或非旧标记替换确认关闭（明确未关闭判 `FAIL/DOCUMENT_CLOSE_NOT_VERIFIED`，证据不足判 `BLOCKED/CLOSE_STATE_UNOBSERVABLE`）；并在关闭探针按键（`Ctrl+A`/`Ctrl+C`）之后重新采集可比基线帧与标题，避免选区高亮冒充重开信号。
  - **R5（强制身份/版本/摘要校验与预算覆盖预检）**：`loadAndAuditStressRecipe()` 强制校验非空 `app_id`、`entry_id`、`app_build` 及 64 位合法十六进制 `recipe_sha256`（缺字段或跨版本未显式 `--allow-target-override` 均 0 派发阻塞）；`stress_approved_controls` 与 `loadAndAuditStressRecipe()` / `approveBaseline()` 禁止 `planned_count < target_count` 留出零配额目标（返回 `STRESS_BUDGET_INSUFFICIENT_FOR_TARGETS`）。
- **第二批 P1（R3、R6、R7、R8、R9 · 压测口径、变更选测、调用归属、规格同步与点击业务效果）**：
  - **R3（起点间距防突发补发与观察窗口速率口径）**：`src/core/engine/stress_actions.cpp` `StressPacer` 按实际发送起点记录间隔（`min/max/avg_interval_ms`），超时时隙跳过并对下次派发施加 85% 最小起点间隔约束（10 Hz 下首帧延迟 190 ms 不再触发 6 ms 密集补发）；区分 `driver_active_ms`、`actual_duration_ms` 与 `observation_window_ms`，单次派发标明 `has_adjacent_interval=false` 并按完整观察窗口计算有效速率（1 Hz × 1 s 耗时 62 ms 不再畸变为 16.13 Hz）。
  - **R6（选测前复用配方审计、跨模块重命名双路径与精准执行 C 测试）**：`src/core/wine_trace/wine_call_index.cpp` `selectRegressionForChangedFiles()` 复用 `RegressionPack::loadAndAuditStressRecipe()` 校验已审批配方，截断/空步骤/摘要不符配方绝不入选并去重触发升级；`collectChangedFilesFromGit()` 改用 `git -c core.quotepath=false diff --name-status -M` 同时返回重命名/复制的新旧路径；`tests/wine_native/build_and_run_wine_tests.sh` 支持按参数精准编译并仅执行选中的本地 Wine C 测试。
  - **R7（按触发 API 精确归属业务步骤与未对齐时钟保候选）**：`parseWineRelayLog()` 在 `!monotonicClockAligned` 或非 `business` 进程角色时一律保留 `evidence_status="candidate"`；`buildWineTestsDocument()` 先按 `triggerApiPrefixes` 过滤记录再提取 `linked_case_ids`/`linked_step_ids`/`linked_requirement_ids` 并输出 `matched_call_links` 元组（杜绝同模块 `GetTickCount` 串入文件读写测试）；试点演示将办公固定压测（`TC-OFF-005`）诊断追踪纳入常规验收。
  - **R8（全字段增量同步、显式规格身份核对与正确 PDF 映射）**：`src/core/spec/requirements_spec.{h,cpp}` `detectDocOrVersionChanges()` 覆盖前置条件、适用版本、优先级、分类、操作、预期断言与禁止动作全字段对比，新条款自动追加并进入 `pending_review`；`evaluatePlanCoverage()` 对显式 `--requirements` 同样核验产品与入口身份（`product_identity_matched=false` 时 0 条 `confirmed_covered_ids`）；修正 `run_round4_pilot_demo.py` 中 PDF 需求映射为 `TC-OFF-003` 并补充 `--corrupt-pdf` 真实 Wine 复测确认失败项不进入 `executed_passed_ids`。
  - **R9（区分点击送达与业务生效、跳过探测记录未知）**：`profiles/action_registry.json` 与 `src/core/engine/ui_actions.cpp` 为 `click` 增加 `expect_title_change`/`expected_title_regex`/`require_observable_effect` 可选断言及 `effect_verification_scope`；跳过 `window_ping` 时输出 `post_click_ping_status="unknown_skipped"` 与 `post_click_responsive=null`（不再默认写 `true`）；`HighIntensityExplorer` 在 HIGH 探索点击产生可观察标题/画面变化时自动向导出的 LOW 用例写入业务断言（无业务变化者单列 `dispatch_only_unverified_cases`），离线 LOW 回放 `--noop-ping` 样本稳定拦截 `CLICK_NO_OBSERVABLE_EFFECT`。
- **全量验证结果（Debian 13 trixie `x86_64` · GCC 14.2.0 · Qt 5.15.15 · Wine 10.0 · Xvfb · bwrap）**：
  - 验证边界声明：实机运行基于 Wine 10.0、Xvfb、x86 Win32 样本与本地模拟 AI 服务；**未验证**真实商业 WPS、真实云端模型、原生 Windows 或跨架构运行。
  - `python3 scripts/validate_profiles.py`：8 份模板、30 条用例、38 个动作校验通过。
  - `build/m1c`（GUI + XCB）：**18/18 CTest 100% 通过**（含新增 `test_round6_batch1`、`test_round6_batch2`，耗时 140.47s）。
  - `build/cli-noxcb`（无 GUI / 无 XCB）：零警告编过，`readelf -d` 确认无 `xcb` 与 `Qt5Widgets` 直接依赖；`cmake --install` 产物完整；`/tmp` 零残留。
  - 真实 Wine 10.0 全套验收（23/23 + 探针冒烟全绿）：
    1. `tests/acceptance/run_round4_phase1_acceptance.py`：**7/7 PASS**（新增 `--no-close --no-reopen --drop-first-copy` 与 `--shift-buttons --noop-ping` 真实 Wine 反例拦截）；
    2. `tests/acceptance/run_round4_pilot_demo.py`：**7/7 PASS**（新增 R8 `--corrupt-pdf` 排除、R1 审批前后指针核对、R2 混合 `MATCH_PASS`+`MATCH_FAIL` 拦门禁、R5 缺字段跨应用零派发、R7 办公压测 `TC-OFF-005` 诊断、R6 单模块 `user32` 精准仅跑单测 + 多模块选测 + 注入卡死 `DIVERGED_B_FAIL` 正反对照）；
    3. `tests/acceptance/run_m2_acceptance.py`：**4/4 PASS**；
    4. `tests/acceptance/run_m1b_domain_acceptance.py`：**5/5 PASS**；
    5. `tests/verify_probe_and_fixture.py`：**PASS**。

---

### 2026-12-17（UI v0.2.0 苹果特效工作台、自动图标生成与桌面打包发布）

- **苹果 macOS 特效 UI 升级（`src/gui/theme/` + `src/gui/widgets/`）**：
  - `src/gui/theme/apple_theme.{h,cpp}`：实现 macOS Sonoma/Sequoia 风格浅色/深色（`Light` / `Dark`）双外观热切换，支持圆角毛玻璃高光卡片（`AppleCard` + `QGraphicsDropShadowEffect` 柔和阴影）、半透明侧边栏胶囊导航（`AppleNavButton`）、苹果蓝/红主操作胶囊按钮、超细悬浮滚动条与苹果 HIG 适配分级色板（同步修复深色模式树表分组头配色）。
  - `src/gui/widgets/apple_widgets.{h,cpp}`：实现自定义绘制半透明磨砂顶部工具栏（`AppleGlassHeader`，含三色信号灯实时运行脉冲动画与品牌图标）、平滑 `OutCubic` 淡入切页容器（`AppleAnimatedStack`）。
  - `src/gui/widgets/regression_spec_widget.{h,cpp}` & `parity_compare_widget.{h,cpp}`：将第四–六轮产品规格提取/覆盖度核查、按应用归档与基线审批、离线固定压测回放、Wine `+relay` 诊断追踪开关与变更驱动选测，以及 `--cases` 对比门禁（`regression_gate_passed` / `common_fail_cases`）完整接入 GUI 工作台。
- **自动图标生成（`src/gui/theme/app_icon.{h,cpp}` + `scripts/generate_icons.py`）**：
  - 基于纯 Qt5 `QPainter` 与矢量 SVG 自动生成苹果圆角矩形（Squircle）蓝紫渐变玻璃盾牌对勾图标；支持 `wineverity --export-icon <size> <path>` 无头导出，`scripts/generate_icons.py` 自动产出 `assets/icons/wineverity.svg`、`assets/icons/wineverity.png` 及全套 `hicolor/{16..512}/apps/wineverity.png`。
- **可执行 `.desktop` 文件与自动化打包（`packaging/wineverity.desktop` + `packaging/build_package.sh`）**：
  - `CMakeLists.txt` 增补 `.desktop` 与 `hicolor`/pixmaps 图标安装规则；
  - `packaging/build_package.sh` 一键完成 Release 构建、图标自动生成、`desktop-file-validate` 零提示校验、生成 Debian 安装包 `dist/wineverity_0.2.0_amd64.deb`（含 `postinst`/`postrm` 刷新桌面与图标缓存）、便携包 `dist/wineverity-0.2.0-linux-amd64.tar.gz` 与可直接双击运行的可执行 `dist/WineVerity.desktop`（`chmod 0755`）。
- **验证**：`test_gui_workbench` **13/13 PASS**（Xvfb + offscreen 双通过，含新增苹果主题/图标/选测单测）；在 Xvfb 下实拍浅色/深色窗口并肉眼复核无截断无错位；解压 `.deb` 复测 `wineverity --version`、`wineverity-cli --version` 与便携包启动均通过。

---

### 2026-12-17（默认 Debian 10 `glibc <= 2.28` / Qt 5.11.3 兼容编译链与 Debian 11 虚拟机部署）

- **参考方案**：对齐 `/home/mecry/文档/问题记录/exe自安装Wine容器/scripts/package-debian` 与 `scripts/debian-package.md`，在 `amd64` 架构默认以 Debian 10（`buster`，`glibc <= 2.28`，Qt 5.11.3）作为编译与打包基线。
- **源码 Qt 5.11.3 / glibc 2.28 兼容修复**：
  - 新增 `src/core/util/qt_compat.h`（统一 `wv::kSkipEmptyParts` 与 `wv::toQSet`），替换 7 处 `Qt::SkipEmptyParts` 与 1 处 `QSet` 迭代器构造；
  - 补齐 Qt 5.11 下必需的 `<QHash>`、`<QDateTime>`、`<QVariant>` 头文件，并在 `src/core/CMakeLists.txt` 显式链接 `Threads::Threads`（解决 glibc 2.28 下 `libpthread` 独立分库链接）。
- **Debian 10 工具链、预设与打包门禁**：
  - 新增 `packaging/prepare_debian10_sdk.sh`：免 `root` 在 `~/.cache/wineverity/debian10-sdk` 准备 `conda-forge` C++17 工具链（`gcc/g++`、`sysroot_linux-64=2.28`、`patchelf`、`pkg-config`）与官方 `archive.debian.org` Debian 10 Qt 5.11.3 + XCB 1.13 sysroot（SHA-256 校验、相对符号链接改写、`qt5-moc`/`pkg-config-debian10` 隔离包装）；
  - 新增 `packaging/debian10_toolchain.cmake`、`CMakePresets.json`（默认 `debian10-release`）与 `packaging/DEBIAN10_BUILD.md`；
  - 升级 `packaging/build_package.sh`：默认执行 Debian 10 编译，随 `.deb` 打包 `/usr/lib/wineverity/cxx/{libstdc++.so.6,libgcc_s.so.1}` 并通过 `patchelf --force-rpath` 设置 `RPATH`，强制执行纯 Qt 5 链接校验与全部 ELF `GLIBC <= 2.28` 门禁，导出 `runtime-packages.tsv`、`debian10-sysroot-packages.tsv`、`DEBIAN/md5sums` 及 `.sha256`；便携包同步附带 Debian 10 轻量 XCB 兼容库以支持免 `root` 即开即用。
- **验证与部署**：
  - ELF 门禁校验：`wineverity`、`wineverity-cli`、`libstdc++.so.6` 最高仅要求 **`GLIBC_2.17`**，`libgcc_s.so.1` 为 **`GLIBC_2.14`**，便携包 `libxcb-*` 最高 `GLIBC_2.14`；
  - 宿主机全量 CTest 回归：**18/18 PASS**；
  - 拷贝并实机验证于本机 Debian 11 虚拟机（`exe-harbor-debian11`，`GLIBC 2.31` + `Qt 5.15.2`）：`.deb` / `.tar.gz` SHA-256 通过、`ldd` 零缺失库、`wineverity-cli probe-host` 通过、`Xvfb` 真实 X11 GUI 启动存活通过，并已生成可直接双击的 `/home/loongson/桌面/WineVerity.desktop`。

---

### 2026-12-18（第七轮架构重构：A1–A5、F1–F13、U1–U12 与 DeepSeek / 主动视觉探测实机闭环）

- **架构设计先行（`docs/ARCHITECTURE.md` 第 11 章，commit `aca90f5`）**：
  - 完整定义 A1 状态模型与 `StateKeeper`、A2 Schema `0.3`（动作派发与业务验证分离、三层分母 `planned`/`applicable`/`selected`、`< 50 ms` 无证据防假 PASS 守卫与旧 0.2 只读兼容重算）、A3 两段编排与 `CapabilityReport`、A4 四级 `LocatorChain`、A5 四类失败归因与滑动窗熔断，以及 9 项口径与 R1/R5 `--accept-partial-scope` / 双计划 SHA-256 修订。
- **第零批（`0ce1542`）**：
  - 新增 `src/core/engine/failure_attributor.{h,cpp}`、`run_health_monitor.{h,cpp}`、`state_keeper.{h,cpp}`、`src/core/report/run_result_loader.{h,cpp}`；
  - 升级 `types.{h,cpp}`、`result_aggregator.{h,cpp}`、`report_writer.{h,cpp}`、`regression_pack.{h,cpp}`、`parity_comparator.{h,cpp}` 与 GUI 7 状态筛选/主指标摘要条；新增 `tests/unit/test_review7_batch0.cpp`。
- **第一批（`126012b` + `6921e5f`）**：
  - 完成 F1–F5、F8 与 A3 两段编排及 `CapabilityProbe`（`src/core/probe/capability_probe.{h,cpp}`）；
  - 更新 DeepSeek 官方预设为 `deepseek-flash`（默认）与 `deepseek-v4-pro`（`src/core/ai/ai_gateway.cpp`），废除模型名猜测，改为纯像素 5×7 点阵 64×64 PNG 随机 4 位数字主动视觉探测（无头 `QCoreApplication` CLI 安全，遇敏感屏自动延后）；报告区分 `ai_parsed_case_count` 与 `doc_derived_case_count`，并在启用视觉时头部声明 `截图已经过 PrivacyGuard 脱敏，并上传给 <模型名>`；
  - 新增 `tests/unit/test_review7_batch1.cpp` 与 `fixture_app.c` 实机测试开关（`--splash`、`--self-close-hotkey`、`--crash-after-clicks`、`--unicode-edit`、`--no-new-doc`）。
- **第二批（`74d43f1` + `0a2d792`）**：
  - 实现 A4 四级 `LocatorChain`（`src/core/probe/locator_chain.{h,cpp}`：`win32_control_tree` → 逐级核验动态置信度的 `keytips_accelerator`（带 Office 版本/语言前缀校验）→ `offline_ocr`（保留 R9 歧义拦截）→ PrivacyGuard 门控 `vision_som`）；
  - 完成 F6（无参考基线图时渲染用例记 `BLOCKED / REFERENCE_IMAGE_MISSING`）、F9（`PreparedPackage::restoreXattrsFromDeb` 安全还原 `user.WINEREPARSE` + `--use-installed-opt` + 缺失时归因 `ENV_BLOCKED` 且 0 应用 P0 缺陷）、F10（`resolvedReadyTimeoutMs` 遵守 `office.json` 120s/3s 并区分 `READY_TIMEOUT_NO_WINDOW` / `READY_TIMEOUT_UNSTABLE_WINDOW`）、F11（`ArchProbe::resolveEffectiveWine` 区分 `effective_wine` 与 `system_wine`）、F12/F13（三来源分桶表与 `steady_baseline`/`active_operation` 两阶段遥测）；新增 `tests/unit/test_review7_batch2.cpp`。
- **第三批（`1ce14a7` + `77b73d3`）**：
  - 抽取 `RunDocument`（`src/gui/models/run_document.{h,cpp}`）统一实时运行与历史 0.2/0.3 报告只读加载；
  - 修复 U1–U12：`940×620` 最小尺寸、可折叠任务配置卡（非首屏与运行态自动收起）、嵌入式高分抗锯齿 PNG 图标（`src/gui/resources/icons.qrc` + `Q_INIT_RESOURCE`，零 `libqt5svg5` 依赖）替代损坏 CSS 三角与 `1.5px` 小数边框、移除假红黄绿信号灯、树表底部增加选中用例详情/证据面板、顶部“打开报告...”与“最近运行”下拉、中英文热切换保留已加载历史报告行；
  - 扩充 `tests/gui/test_gui_workbench.cpp`（20/20 PASS），覆盖 3 分辨率（`1280×800`、`1366×768`、`1920×1080`）× 浅/深色 × 中/英文共 12 组合全 6 页按钮无截断检查与历史 `ae6e3c0b` 只读重算校验。
- **实机加固与验证（`f19276e`、`9e2f17d`、`4da0367`）**：
  - 针对真实 Office 2024 实测暴露问题补齐：`control_probe.cpp` 保护原生 Win32 控件树不被跳过、`display_driver_base.cpp` 剪贴板粘贴后等待 500ms 避免过早杀死 `xclip`、`arch_probe.cpp` 反向解析 Wine 11 `lib/wine/x86_64-unix/wine-preloader` 至 `bin/wine`、`document_actions.cpp` 适配 Microsoft Office `F12`/`Ctrl+F12` 与 `.xlsx` 映射、`gui_lifecycle.cpp`/`test_runner.cpp` 排除 `winedbg` 崩溃框并清理残留进程后再重启、`cli/main.cpp` 在 `--ai-provider` 匹配已存服务商时自动保留 API Key。
  - **跨版本 Wine 中文长文本基准（27 字 / 124 字混排）**：
    - `xclip_paste_verified`：Wine 5.0.3（1008ms / 1018ms）、Wine 10.0（990ms / 990ms）、Wine 11.16（1033ms / 1060ms）全部 **100% 精准回读且 R4 哨兵完好**；
    - `xtest_keysym_batched`：Wine 5/10/11 长文本耗时 2864–2899ms，但 Wine `winex11.drv` 均丢弃 `keyc2vkey==0` 的 CJK keysym，实证 `xclip_paste_verified` 为唯一可靠默认通路。
  - **本地回归与打包门禁**：CTest **22/22 PASS**、`run_round4_phase1_acceptance.py` **7/7 PASS**、`run_round4_pilot_demo.py` **7/7 PASS**（R1–R9 零削弱）、`cli-noxcb` 编译通过、Debian 10 打包门禁通过（`max GLIBC 2.17`，`tesseract-ocr` / `tesseract-ocr-chi-sim` 保持在 `Recommends:`）。
  - **Debian 11 (`exe-harbor-debian11`) 真实应用门禁（2026-12-19 复核更正见下节）**：
    - > **【2026-12-19 口径更正】** 本节 2026-12-18 记录中以下三项数字受"无动作 PASS"、F6 渲染缺基线未阻断与分母不一致影响，已全部作废并以 2026-12-19 复测统一表为准：
      > 1. `microsoft-office-2024` Excel HIGH（`fec67e63`）原记 `44/179 (24.6%)` / 有效验证 `43/179` 中含 38 条 `dispatch=NOT_RUN` 假 PASS，按"至少 1 次 DISPATCHED 交互 + 至少 1 条业务断言 VERIFIED"重算后真实口径为 **实际执行 `6/179 (3.4%)`、有效验证 `5/179 (2.8%)`，未通过 40% 门禁**；
      > 2. 原记 `deepseek-flash` `9/12 (75.0%)` / `6/12 (50.0%)` 因未展开文档清单分母仅为 `12`（不可与 `173/179` 对比），统一分母 `173` 后真实有效验证为 **`8/173 (4.6%)`，未通过 40% 门禁**；
      > 3. 原记 Excel/Word LOW `TC-OFF-004` 凭画面非空 `PASS` 实为 F6 未生效，`exeharbor-bundle` 缺失 `user.WINEREPARSE` 已进一步精确定位为 ExeHarbor 打包缺陷（`PACKAGE`）而非单纯宿主环境问题。
    - Debian 11 实拍 12 组合 GUI 截图（3 分辨率 × 浅/深 × 中/英）与加载真实历史 0.2 报告 `ae6e3c0b`（重算 `8/179 (4.5%)`、`INCOMPLETE_LOW_COVERAGE`）全部目视验收无截断无错位。

---

### 2026-12-19（第七轮复核跟进 12 项闭环修复与真实应用门禁复测）

针对 Debian 11 虚拟机 `review7_gate_*` 与 WPS 实跑报告复核提出的 12 项问题，严格按“先写失败测试（RED）→ 最小清晰实现（GREEN）→ 静态自查 → 真实应用门禁复测”闭环修复，不削弱任何 R1–R9 拦截断言：

1. **禁止“无动作 PASS”语义规则（替代 50 ms 时间阈值）**：
   - `src/core/model/types.{h,cpp}`、`src/core/engine/case_executor.cpp`、`src/core/report/result_aggregator.{h,cpp}`、`src/core/report/run_result_loader.cpp`：将步骤断言拆分为健康断言（`health`）与业务断言（`business`），强制功能类用例必须至少存在 1 次 `DISPATCHED` 交互且至少 1 条业务断言 `VERIFIED` 才可判 `PASS`，否则记 `DISPATCHED_UNVERIFIED`（`NO_DISPATCHED_ACTION` / `NO_BUSINESS_ASSERTION`）。
   - 历史 Excel HIGH 报告 `fec67e63`（179 条）回放：`TC-DOC-FILE-6244A6`、`TC-DOC-HOME_CELL-D1EAD9` 等 38 条 `dispatch=NOT_RUN` 用例全部降级，修正后为 `PASS=5, FAIL=1, BLOCKED=18, DISPATCHED_UNVERIFIED=96, NOT_SUPPORTED=59`，**实际执行率 `6/179 (3.4%)`、有效验证率 `5/179 (2.8%)`**。
2. **F6 渲染校验真正生效（`TC-OFF-004`）**：
   - `profiles/office.json`、`profiles/action_registry.json`、`src/core/engine/ui_actions.cpp`：`TC-OFF-004` 先通过 `open_sample_document_and_compare_render` 校验 `sample_document` 与 `reference_image` 均存在（前置校验，失败时不误发 `Ctrl+O`），缺样本文档记 `BLOCKED / RENDER_SAMPLE_MISSING`，缺基线图记 `BLOCKED / REFERENCE_IMAGE_MISSING`，禁止凭画面非空 `PASS`。
3. **崩溃检测（`APP_CRASH`）、`AeDebug` 完整回溯与全屏 root 证据截图**：
   - `src/core/sandbox/l1_sandbox.cpp`：在 L1 沙箱 `system.reg`（64 位 + `Wow6432Node`）配置 `AeDebug`（`Auto=1`，重定向 `winedbg --auto %ld %ld >> Z:\...\logs\winedbg_backtrace.log 2>&1`）并在 `user.reg` 写入 `[Software\Wine\WineDbg] "ShowCrashDialog"=dword:00000000`，消除 `winedbg` 模态弹窗阻塞。
   - `src/core/engine/state_keeper.{h,cpp}`、`document_actions.cpp`、`case_executor.cpp`、`test_runner.cpp`、`run_recorder.{h,cpp}`：
     - 检测到 `winedbg` 窗口/进程或崩溃回溯时立即判 `FAIL / APP_CRASH`（不再误报 `DOCUMENT_SAVE_FAILED`）；
     - 新增 `StateKeeper::hasCompleteWineBacktrace()` 与 `waitForCompleteWineBacktrace()`，等待 `winedbg --auto` 将完整 `Backtrace:` 与 `Modules:` 刷盘（避免在 1 行 `"starting debugger..."` 存根处提前返回而被重启杀掉 `winedbg.exe`）；
     - 重启（`tryControlledRelaunch`）时轮转 `winedbg_backtrace.log` 并推进 `RunSession::wineLogRelaunchOffset`，防止重启后用例（如 `TC-OFF-004`）被旧 `wine_stderr.log` 串扰误判为崩溃；
     - 步骤失败/阻塞证据改用全屏 root 捕获（`captureRootEvidenceFrame()`），消除叠加弹窗在 `captureWindow` 下的黑块问题。
   - **实机捕获的 Wine 11.16 真实崩溃根因**：
     - **Excel `TC-OFF-001` 保存崩溃（`mo24_excel_save_f12_repro_v2` / `7982d273`，34 帧完整 DWARF-4 回溯，12,395 字节）**：`Unhandled exception: page fault on read access to 0x00000000 in wow64 32-bit code (0x705f35e9)`，`=>0 IShellFolder_Release(This=NULL)` ← `FileDialog_constructor+0xe9(..., type=ITEMDLG_TYPE_SAVE)`（`dlls/comdlg32/itemdlg.c:4811`，`movl (%eax), %edx`，`EAX=00000000`）← `CDLGCF_CreateInstance` ← `CoCreateInstanceEx` ← `appvisvsubsystems32` ← `mso` ← `excel`；Word 保存亦触发完全相同的 `comdlg32/itemdlg.c:4811` 空指针崩溃；
     - **Word MSAA 可访问性崩溃（`mo24_word_low` / `mo24_word_high_*`，41 帧完整回溯）**：`Unhandled exception: unimplemented function oleacc.dll.CreateStdAccessibleProxyW called in wow64 32-bit code`（`winword -> wwlib -> mso40uiwin32client -> oleacc!AccessibleObjectFromWindow -> comctl32 -> riched20 -> oleacc!CreateStdAccessibleProxyW`）。
4. **归因修正与保存提示退出处理**：
   - `src/core/engine/failure_attributor.cpp`：`CLICK_TARGET_NOT_FOUND` 归 `FRAMEWORK`（不计 `APP`）；依赖链 `PRECONDITION_NOT_MET` 归 `NONE`；新增 `FailureAttribution::Package` 与 `FailureAttribution::Config`；精确识别 DeepSeek `http=401` / `authentication_error` 为 `CONFIG`。
   - `src/core/engine/state_keeper.cpp`、`gui_lifecycle.cpp`、`test_runner.cpp`：进程存活且无 `winedbg` 与退出码时记 `SESSION_UNOBSERVABLE` 并保留现场（0 应用 P0）；收紧崩溃日志关键词避免 `err:ole:validate_size buffer overflow` 误判；多窗口 SDI（如 Excel `工作簿2 - Excel` 遮挡 `工作簿1 - Excel`）支持活动窗口重绑定；`GRACEFUL_EXIT_TIMEOUT` 先检测“是否保存更改”对话框并经 `StateKeeper` 截图后选择不保存（记录 `EXPECTED_TEST_DIALOG`）。
5. **熔断范围收窄与 `dc4d80c1` 回放**：
   - `src/core/engine/run_health_monitor.cpp`：仅统计会话/框架异常（`SESSION_UNOBSERVABLE`、`APP_SESSION_LOST`、窗口激活失败、空白截屏、`CLICK_TARGET_NOT_FOUND` 等），明确排除 `DISPATCHED_UNVERIFIED` 与 `NOT_SUPPORTED`。
   - 历史 Word HIGH 报告 `dc4d80c1` 回放：**0 次熔断触发**（原报告曾因 45 条 `NO_BUSINESS_ASSERTION` 误触发熔断导致 32 条用例被短路）。
6. **用例生成器业务断言强制附着**：
   - `src/core/ai/app_case_author.cpp`、`src/core/plan/plan_compiler.cpp`：为 AI 与文档派生用例自动附着真实业务断言（状态变化、新窗口/对话框、ROI 视觉变化或产物文件），无法附着者在 Stage-2 编排期即标为 `NOT_SUPPORTED / NO_BUSINESS_ASSERTION_DESIGN`。
7. **AI 预检失败（401 / 超时 / 断网）**：
   - `src/core/engine/test_runner.cpp`、`report_writer.cpp`：预检失败直接结束为 `PREFLIGHT_BLOCKED`（401 归因 `CONFIG`，超时/DNS 失败归因 `ENV`），`0` 展开用例、`0` 缺陷，不再展开为 11 条 `BLOCKED`。
8. **F11 实际 Wine 路径与版本**：
   - `src/core/arch/arch_probe.cpp`、`src/core/engine/gui_lifecycle.cpp`：`effective_wine_path` 强制解析为真实绝对可执行文件路径且 `effective_wine_version` 非空（实机确认输出 `/opt/exeharbor-apps/.../wine` + `wine-11.16`，不再出现空版本或误报宿主 `wine-5.0.3`）。
9. **F9 ExeHarbor `PACKAGE` 缺陷、`tmpfs`/`ext4` 排查与 `postinst` 建议**：
   - `src/core/sandbox/l1_sandbox.cpp`、`prepared_package.{h,cpp}`：沙箱基准目录创建前实测 `lsetxattr("user.wv_probe")`，若 `/tmp` 为不支持 `user.*` xattr 的 `tmpfs`（如 Linux 5.10 默认 tmpfs）则自动迁至 `ext4` 上的 `~/.cache/WineVerity/sandboxes`。
   - Debian 11 实机核查：VM 上 `/`（`/dev/sda1`）为 `ext4`，`/tmp` 与 `~/.cache` 均支持 `user.*` xattr；框架内恢复失败的根因在于 **`exeharbor-bundle-...deb` 本身与已安装 `/opt` 模板中均缺失 12 个 0 字节 `*?` Wine reparse 存根（含 `AppvIsvSubsystems32.dll?`、`C2R32.dll?`）的 `user.WINEREPARSE` 扩展属性**（`dpkg-deb`/GNU tar 打包丢失），且其 `DEBIAN/postinst` 没有任何 `setfattr` 恢复命令（对比正常启动的 `microsoft-office-2024` 包是将上述 DLL 物化为标准 POSIX 相对符号链接）。框架现已单独归类为 **`PACKAGE`（`WINE_REPARSE_XATTR_MISSING`）**，0 应用缺陷，并在报告中给出 `postinst` 恢复 `setfattr -h -n user.WINEREPARSE`（或改为 POSIX 相对软链）的明确建议。
10. **控件探测时机与重试**：
    - `src/core/probe/capability_probe.{h,cpp}`、`test_runner.cpp`：等待应用稳定处于 `AppState::Document` 后再执行控件树探测，最多重试 3 次并保留可交互控件最多的快照（Excel 实机稳定稳定于 `12` 个，Word 稳定于 `5` 个，消除 `2` 与 `41` 抖动）。
11. **GUI 1280 宽度筛选栏优化**：
    - `src/gui/main_window.cpp`、`src/gui/i18n/i18n.cpp`：收紧严重度/分类/状态下拉框最大宽度并保证搜索框最小宽度 `>= 175px`，修复 1280px 宽度下搜索框被裁成“搜···”及状态框过宽问题；在 `test_gui_workbench`（20/20 PASS）与 Debian 11 VM 实拍 `1280×800` × 浅/深 × 中/英 4 组合截图目视确认零截断。
12. **全量回归与真实应用门禁复测（统一分母、含失败与预检阻断、40% 门禁如实判定）**：
    - **本地回归门禁全部通过**：CTest **23/23 PASS**（新增 `tests/unit/test_review7_followup.cpp` 13/13 PASS，覆盖项 1–10 及回溯等待/防旧日志串扰回归；`test_gui_workbench` 20/20 PASS）、`run_round4_phase1_acceptance.py` **7/7 PASS**、`run_round4_pilot_demo.py` **7/7 PASS**（R1–R9 零削弱 + F6 正反例双验证）、`build/cli-noxcb` 编译通过、Debian 10 打包门禁通过（`max GLIBC 2.17`，`tesseract-ocr` / `tesseract-ocr-chi-sim` 仅在 `Recommends:`）。
    - **Debian 11 (`exe-harbor-debian11`) 真实应用门禁全量汇总（共 18 次运行，同组保持同一分母，门禁阈值 ≥ 40% 有效验证率）**：

| 组别（统一分母） | 运行名称（Run ID 尾缀） | 结论 (`verdict`) | 实际执行率 | 有效验证率 | P/F/B/U/NS/EB | 缺陷归因 | 40% 门禁判定 | 备注 |
| :--- | :--- | :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| LOW (`10`) | `mo24_excel_low` (`1305780a`) | `FAIL` | `7/10 (70.0%)` | `5/10 (50.0%)` | `5/2/3/0/0/0` | `APP:2` | **通过（≥40%）** | 修复 SDI 前，`TC-OFF-001` 失败 |
| LOW (`10`) | `mo24_excel_low_sdi` (`619f98f4`) | `FAIL` | `7/10 (70.0%)` | `5/10 (50.0%)` | `5/2/3/0/0/0` | `APP:2` | **通过（≥40%）** | 修复 SDI 后，0 `SESSION_UNOBSERVABLE` |
| LOW (`10`) | `mo24_excel_low_bt` (`5b7e1a1a`) | `FAIL` | `7/10 (70.0%)` | `5/10 (50.0%)` | `5/2/3/0/0/0` | `APP:2` | **通过（≥40%）** | 新版防串扰验证，`TC-OFF-004=RENDER_SAMPLE_MISSING` |
| LOW (`10`) | `mo24_excel_save_f12_repro` (`0f59dd79`) | `FAIL` | `8/10 (80.0%)` | `6/10 (60.0%)` | `6/2/2/0/0/0` | `APP:2` | **通过（≥40%）** | F12 另存首测（暴露回溯截断与旧日志串扰，已修） |
| LOW (`10`) | `mo24_excel_save_f12_repro_v2` (`7982d273`) | `FAIL` | `7/10 (70.0%)` | `6/10 (60.0%)` | `6/1/3/0/0/0` | `APP:1` | **通过（≥40%）** | **34 帧 Excel `comdlg32` 完整回溯**，`BASE-06` PASS |
| LOW (`10`) | `mo24_word_low` (`55c61d32`) | `FAIL` | `7/10 (70.0%)` | `4/10 (40.0%)` | `4/3/3/0/0/0` | `APP:3` | **通过（=40%）** | 41 帧 Word `oleacc` 完整回溯 |
| LOW (`10`) | `ehb_excel_low` (`00ed4eb4`) | `ENV_BLOCKED` | `1/10 (10.0%)` | `1/10 (10.0%)` | `1/0/8/0/0/1` | `APP:0, PKG:1` | **未通过** | ExeHarbor `PACKAGE` 缺 `user.WINEREPARSE` |
| LOW (`10`) | `ehb_word_low` (`54a92179`) | `ENV_BLOCKED` | `1/10 (10.0%)` | `1/10 (10.0%)` | `1/0/8/0/0/1` | `APP:0, PKG:1` | **未通过** | ExeHarbor `PACKAGE` 缺 `user.WINEREPARSE` |
| 预检 (`0`) | `mo24_excel_preflight_401` (`2e3979e5`) | `PREFLIGHT_BLOCKED` | `N/A` | `N/A` | `0/0/0/0/0/0` | `CONFIG` (0 缺陷) | **预检阻断（预期）** | 401 鉴权失败，0 展开用例 |
| 预检 (`0`) | `mo24_word_high_flash` (`aeee2f82`) | `PREFLIGHT_BLOCKED` | `N/A` | `N/A` | `0/0/0/0/0/0` | `ENV` (0 缺陷) | **预检阻断（网络）** | DNS 解析偶发失败，0 展开用例 |
| Excel HIGH (`173`) | `mo24_excel_high_v4pro` (`159ca8dd`) | `FAIL` | `7/173 (4.0%)` | `5/173 (2.9%)` | `5/2/165/0/1/0` | `APP:2` | **未通过（<40%）** | 修复 SDI 前，`v4-pro` 无视觉 |
| Excel HIGH (`173`) | `mo24_excel_high_flash` (`208b1b47`) | `FAIL` | `7/173 (4.0%)` | `5/173 (2.9%)` | `5/2/165/0/1/0` | `APP:2` | **未通过（<40%）** | 修复 SDI 前，`flash` 视觉探测通过（991ms） |
| Excel HIGH (`173`) | `mo24_excel_high_v4pro_sdi` (`90b99596`) | `FAIL` | `11/173 (6.4%)` | `5/173 (2.9%)` | `5/6/161/0/1/0` | `APP:6` | **未通过（<40%）** | 修复 SDI 后，受限于无视觉且 `TC-DOC-FILE-1D250D` 失活 |
| Excel HIGH (`173`) | `mo24_excel_high_flash_sdi` (`e550e760`) | `FAIL` | `33/173 (19.1%)` | `8/173 (4.6%)` | `8/25/139/0/1/0` | `APP:25` | **未通过（<40%）** | 0 假 PASS；后续因连续 `CLICK_TARGET_NOT_FOUND` 熔断 |
| Excel HIGH (`173`) | `ehb_excel_high_v4pro` (`3ba91b07`) | `ENV_BLOCKED` | `1/173 (0.6%)` | `1/173 (0.6%)` | `1/0/111/0/60/1` | `APP:0, PKG:1` | **未通过（<40%）** | ExeHarbor `PACKAGE` 阻断 |
| Word HIGH (`168`) | `mo24_word_high_v4pro` (`e8c69290`) | `FAIL` | `18/168 (10.7%)` | `5/168 (3.0%)` | `5/13/149/0/1/0` | `APP:13` | **未通过（<40%）** | Wine 11.16 `oleacc` + `comdlg32` 7 份回溯导致提前退出 |
| Word HIGH (`168`) | `mo24_word_high_flash_retry` (`e3887d3a`) | `FAIL` | `17/168 (10.1%)` | `3/168 (1.8%)` | `3/14/150/0/1/0` | `APP:14` | **未通过（<40%）** | Wine 11.16 连续触发 `APP_CRASH` 耗尽 2 次重启额度 |
| Word HIGH (`168`) | `ehb_word_high_v4pro` (`f30cfbc2`) | `ENV_BLOCKED` | `1/168 (0.6%)` | `1/168 (0.6%)` | `1/0/105/0/61/1` | `APP:0, PKG:1` | **未通过（<40%）** | ExeHarbor `PACKAGE` 阻断 |

    - **诚实结论**：LOW 组 `microsoft-office-2024`（Excel 50%–60%、Word 40%）达到 40% 门禁，但 **Excel HIGH（最高 4.6%）、Word HIGH（最高 3.0%）及 `exeharbor-bundle` 全部（0.6%–10.0%）均未通过 40% 真实应用门禁**，主因系真实 Wine 11.16 下 Office 2024 自身频繁触发 `comdlg32/itemdlg.c:4811` 与 `oleacc!CreateStdAccessibleProxyW` 崩溃、Excel Ribbon 非 Win32 控件树在连续点击下定位命中率不足，以及 ExeHarbor 打包缺失 `user.WINEREPARSE` 扩展属性。

---

### 2026-12-19（补测 WPS 12 实机门禁与 Office HIGH 定位/SDI 增强，合入 `main`）

- **Office / WPS 定位与多窗 SDI 增强**：
  - `profiles/office.json` 与 `src/core/probe/locator_chain.cpp`：扩展 55+ 条 Office 2024 中英文功能区 KeyTips 绑定，支持三级路径（`开始 > 字体 > 加粗` → `开始 > 加粗`）折叠匹配，KeyTips 渲染等待提升至 180 ms；`locateViaVisionSom` 在原生控件树缺失或仅含少量外壳节点时自动用实时 OCR 补标 SoM 候选框并经 `PrivacyGuard::redactImageRegions` 脱敏后再外发。
  - `src/core/probe/control_probe.cpp`：区分主文档右上角被动账号按钮（`登录` / `Sign in` 标为 `destructive=true` 不点击，但不再将整个文档区误判为登录屏），真实扫码/密码窗仍 100% 触发 `PrivacyGuard` 拦截；同步全库扫描修复 19 处非 ASCII 中文 `QLatin1String` 误用为 `QStringLiteral`。
  - `src/core/engine/document_actions.cpp`：表格应用（Excel / WPS ET）执行 `save_document_to_task_dir` 前自动发 `Return` 提交单元格内联编辑态，避免 `Ctrl+S` / `F12` 被吞。
  - `src/core/engine/ui_actions.cpp` & `src/core/engine/test_runner.cpp`：新增用例间无掩盖 Backstage/对话框 `Escape` 复位（`STATE_RESET_TO_DOCUMENT`）；`Ctrl+N` 最长 1.2 s 轮询并立即重绑新建 SDI 窗口；`ensureSessionHealthyOrRecover` 在主窗被同应用新工作簿遮挡时倒序重绑顶层非空白 SDI 窗口，彻底消除 Excel HIGH 中 150 条 `SESSION_UNOBSERVABLE` 误短路。
  - `src/core/engine/state_keeper.cpp`：修正 `WINE_REPARSE_XATTR_MISSING` 关键字判定，避免真实崩溃调用栈中的 `in appvisvsubsystems32` 栈帧盖过 `APP_CRASH` 归因。
- **Debian 11 虚拟机补测结果（WPS 12 + Office Excel v3/v4）**：

| 组别（统一分母） | 运行名称（Run ID 尾缀） | 结论 | 实际执行率 | 有效验证率 | P/F/B/U/NS/EB | 40% 门禁判定 | 实机观测要点 |
| :--- | :--- | :--- | :---: | :---: | :---: | :---: | :--- |
| WPS LOW (`10`) | `wps12_low` (`5cf74fc8`) | `FAIL` | `7/10 (70.0%)` | `5/10 (50.0%)` | `5/2/3/0/0/0` | **通过（≥40%）** | 首次启动弹出 WPS 自绘“微信扫码登录”窗；`wine-11.16` 识别准确 |
| WPS HIGH-基础 (`12`) | `wps12_high_flash` (`2c27609b`) | `FAIL` | `7/12 (58.3%)` | `5/12 (41.7%)` | `5/2/4/1/0/0` | **通过（≥40%）** | `PrivacyGuard` 准确拦截真实扫码登录窗并记 `DEFERRED_PRIVACY_SENSITIVE`（零像素外发） |
| WPS HIGH-文档 (`131`) | `wps12_high_flash_doc` (`dfda4bd2`) | `FAIL` | `28/131 (21.4%)` | `5/131 (3.8%)` | `5/23/102/0/1/0` | **未通过（<40%）** | 未登录无法进入编辑器，视觉受隐私保护禁用 |
| Excel LOW (`10`) | `mo24_excel_low_v3` (`aed2717e`) | `FAIL` | `7/10 (70.0%)` | `5/10 (50.0%)` | `5/2/3/0/0/0` | **通过（≥40%）** | 表格回车提交与 `TC-OFF-004=RENDER_SAMPLE_MISSING` 正常 |
| Excel HIGH-基础 (`12`) | `mo24_excel_high_flash_v3` (`786c409d`) | `FAIL` | `7/12 (58.3%)` | `5/12 (41.7%)` | `5/2/4/1/0/0` | **通过（≥40%）** | 主动视觉探测 `PROBED_SUPPORTED (1508 ms)`，0 假 PASS |
| Excel HIGH (`173`) | `mo24_excel_high_flash_v3_doc` (`a7e6612a`) | `FAIL` | `18/173 (10.4%)` | `11/173 (6.4%)` | `11/7/154/0/1/0` | **未通过（<40%）** | `CLICK_TARGET_NOT_FOUND` 由 21 降至 **0**，三级定位器全部实机命中；暴露 `工作簿5` 遮挡 `工作簿2` |
| Excel HIGH (`173`) | `mo24_excel_high_flash_v4_doc` (`50174eb6`) | `FAIL` | `22/173 (12.7%)` | `10/173 (5.8%)` | `10/12/150/0/1/0` | **未通过（<40%）** | `SESSION_UNOBSERVABLE` 由 150 降至 **0**；随后实机触发 4 次 Wine 11.16 `APP_CRASH` 耗尽 2 次重启额度 |

- **宿主机回归与分支合入**：CTest **23/23 PASS**（含 `test_review7_followup` 14/14 PASS）、`build/cli-noxcb` 通过、Debian 10 打包门禁通过（`max GLIBC 2.17`）。将 `review7-base` 合并至 `main` 并推送至 `origin/main`。

---

### 2026-12-19（M3 里程碑：Windows VNC / QEMU / VirtualBox / VMware 自动复测、IP-5 AI 差异分析与三联并排 Diff 视图）

严格对齐 `docs/ARCHITECTURE.md` §4.7、§5.1（IP-5）与 §9.1 完成 M3 跨平台对比复测闭环，保持零外部新增共享库依赖与 Debian 10 `GLIBC <= 2.28` 兼容：

- **纯 Qt5 RFB 3.8 客户端（`src/drivers/vnc/rfb_client.{h,cpp}`）**：
  - 基于 `QTcpSocket` 实现 RFB 3.3/3.7/3.8 握手、SecurityType `None(1)` 与 `VncAuth(2)`（内置 RFC 6143 位反转密钥 56-bit DES ECB 加密，零 OpenSSL / `libvncclient` 依赖）、`Raw` / `CopyRect` / `DesktopSize(-223)` 帧缓冲解码与防整数溢出矩形边界校验、`PointerEvent`、`KeyEvent` 组合键及 `ClientCutText`；
  - 实测与真实 `Xvfb + x11vnc` 互通抓帧与键鼠下发通过。
- **四类 Windows 目标适配器（`src/core/windows/windows_target_adapter.{h,cpp}`）**：
  - `DirectVncAdapter`（纯 RFB 交互桌面 + 可选 `wv-win-agent` HTTP 探测，纯视觉模式明确声明 `process_telemetry=false`，绝不伪造进程指标）；
  - `QemuAdapter`（Unix Socket / TCP `QMP` JSON-RPC 握手、`query-status` 与带字符集校验的 `loadvm` 快照恢复 + `QGA` `guest-ping` / 分块 Base64 `guest-file-*` 文件收发 / `guest-exec` + RFB VNC）；
  - `VirtualBoxAdapter`（`VBoxManage showvminfo / snapshot restore / guestcontrol copyto|copyfrom|start` + RFB VNC）；
  - `VmwareAdapter`（`vmrun listSnapshots / revertToSnapshot / copyFileFromHostToGuest|GuestToHost / runProgramInGuest` + RFB VNC）。
- **独立 Windows 复测引擎（`src/core/windows/windows_replay_runner.{h,cpp}`）**：
  - 严格只读加载源 Wine 报告（校验源包 SHA-256，默认拒绝摘要不符的同版本回放，原 Wine 报告字节级不可变）；
  - 在独立目录发布 Schema `0.3` 报告（`target_platform=WINDOWS`，`execution_mode=windows_replay`，经 `ReportWriter::publish` 原子发布）；Wine 专属沙箱或缺失 `process_telemetry` 的用例诚实记 `NOT_SUPPORTED` / `BLOCKED`，交互与渲染用例按 Review-7 语义规则执行真实视觉差分验证；
  - 同步补齐 `RunResult::toJson()` 与 `RunResultLoader::loadFromJson()` 的 `target_platform` 与完整 `plan.cases` / `thresholds` 无损往返。
- **IP-5 跨平台 AI 差异分析与对比引擎升级（`src/core/ai/ai_gateway.{h,cpp}` + `src/core/parity/parity_comparator.{h,cpp}`）**：
  - 新增 `AiGateway::analyzeCrossPlatformDiff`（支持 VLM 三联截图输入并在纯文本模型/隐私受限时回退文本分析，严格 `advisory_only=true`，绝不篡改确定性可比性、SSIM 或发布门禁判定）；
  - `ParityComparator::compareRuns` 放行 `windows_replay <-> standard_low/high` 跨平台对比，保留完整 R1/R2/R5/T3 规则校验，记录 `platform_a/b`、`cross_platform_mode`、成对 `screenshot_a/b`、`visual_hamming` 与 `ai_diff_analysis`（Markdown 新增第 3 节 IP-5 解释）。
- **CLI 与 GUI 完整接入**：
  - `src/cli/main.cpp`：新增 `wineverity-cli windows-replay <wine_report_dir> ...` 子命令并为 `compare` 增加 `--ai` IP-5 选项；
  - `src/gui/widgets/parity_compare_widget.{h,cpp}`：升级为 **三联并排视觉 Diff 视图**（`运行 A | 运行 B | 差异热力图`，支持三联 / 左右 / 仅热力图三种模式、SSIM/像素差异/pHash 指标条与 IP-5 只读解释框）并内置可折叠的 **Windows VM / VNC 复测配置面板**（后台异步预检与一键复测对比，`QPointer` + 析构线程等待防悬空指针）。
- **验证与打包**：
  - 新增 `tests/unit/test_m3_windows_parity.cpp`（7/7 PASS，覆盖真实 TCP VncAuth + 越界矩形拒绝、真实 Unix QMP+QGA+VNC、VirtualBox/VMware CLI、完整 WindowsReplayRunner+IP-5+原报告零修改校验、以及真实 `Xvfb + x11vnc` 互通）；
  - `tests/gui/test_gui_workbench.cpp` 新增 `testM3_SideBySideDiffAndWindowsReplayPanel`（21/21 PASS，3 分辨率 × 浅/深 × 中/英全 6 页按钮零截断）；
  - 全量 CTest **24/24 PASS**、`build/cli-noxcb` 通过、Debian 10 打包门禁通过（`max GLIBC 2.17`，零新增外部运行时库依赖）。

---

### 2026-12-22（进度条单调加权修复、AI 对话编排升级与 Office 用例 100% 可执行化）

针对 Debian 11 虚拟机实测 Microsoft Office 2024（Excel HIGH）中暴露的四大核心问题——“首任务通过即跳 40% 进度”、AI 对话规则/模型超时导致 `ai_parsed = 0`、Office 菜单/弹窗阻塞导致执行率过低（`18.2%` / `AI_PLANNED 0%`），在**不降低任何断言标准、不伪造 PASS、不掩盖真实 Wine 崩溃**的前提下完成三轮实测驱动的系统优化：

- **进度条单调加权模型（`src/core/engine/test_runner.cpp`、`src/core/engine/high_explorer.{h,cpp}`、`src/gui/main_window.{h,cpp}`）**：
  - 废除硬编码 `38%`/`42%`/`60%`/`62%` 跳变与倒退，重构为单调高水位分段权重：解析/准备 `1→6%`、计划/AI 对话 `6→10%`、用例执行按**已完成用例数**线性推进 `10→84%`（含探索）或 `10→94%`（LOW）、深度探索 `84→94%`、归档清理 `96→100%`；GUI 端按运行代际 `m_runProgressHighWater` 兜底单调不回退。
- **AI 对话规则与配置升级（`src/core/ai/ai_gateway.cpp`、`src/core/ai/app_case_author.{h,cpp}`、`profiles/action_registry.json`、`profiles/office.json`）**：
  - `AiConfig::loadFromFile()` 自动平滑迁移已退役的 `deepseek-chat` → `deepseek-flash`（开启视觉并由能力探针实测验证）与 `deepseek-reasoner` → `deepseek-v4-pro`；对话模块请求支持 `json_object` 与 `90s` 生产超时并修复超时中止后的 `QIODevice::read` 告警；
  - `AppCaseAuthor` 接入 Schema 0.3 规则与按软件家族过滤的模块级 Office KeyTips 提示词（不再混入 PowerPoint/Word 或 `File > Save As` 路径），单次模块精简为 10 条紧凑用例（12 模块 = 120 条）；过滤虚构本地文件（`sample.xlsx`+`Ctrl+O`/`F12`）与裸 `Escape` 用例；菜单点击改为单步原子叶子点击；修复 Turn-1 失败即跳过剩余模块的 bug；
  - 扩展 `action_registry.json` 与 `IDisplayDriver::keyNameToKeySym()` 支持标点键位（`Equal`/`Minus`/`Grave`/`Plus` 等）并拒绝仅剩修饰键的非法快捷键；修复 Excel `Ctrl+D`/`Ctrl+R`/`Ctrl+V`/`Ctrl+Z`/`Ctrl+Y` 真实方向与前置步骤；补全 `profiles/office.json` 全量 Office/WPS KeyTips 绑定并对齐 `PlanCompiler::resolveDynamicPlan()` 三级路径折叠匹配。
- **Office 实机执行稳态与模态弹窗路由（`src/core/engine/gui_lifecycle.{h,cpp}`、`src/core/engine/test_runner.cpp`、`src/core/engine/ui_actions.cpp`、`src/core/engine/deep_ui_crawler.cpp`、`src/core/engine/state_keeper.cpp`）**：
  - `BASE-02` 强制主窗口最小尺寸阈值（`420×260`）并自动截图留证、非掩盖地应答 Office 安全模式恢复弹窗（`N`）；忽略 `winedbg` `Usage:` 占位输出；
  - `UiActions::hotkey` / `UiActions::typeText` 新增 `resolveActiveSameAppModal()`：当用例内前一步打开同进程无害模态弹窗（如“保护工作表”“插入函数”“Excel 选项”）并禁用主窗口时，输入自动路由至活动模态弹窗并以根画面差分核验（严禁触碰 Wine 崩溃/异常弹窗）；`hotkey` 下限调至 `0.00005` 以兼容 `Ctrl+U` 单单元格下划线细微变化；
  - `TestRunner`、`GuiLifecycle::requestGracefulExit` 与 `DeepUiCrawler::dismissTransientPopups` 均在用例/退出前主动向活动模态窗发 `Escape`→`closeWindow` 清理残留无害弹窗，彻底消除模态锁死与级联 `WINDOW_ACTIVATE_FAILED`；`DeepUiCrawler` 新增防祖先同名环路展开与存活崩溃熔断守卫。
- **验证与实机对比（Microsoft Office 2024 Excel HIGH on `exe-harbor-debian11`）**：
  - 新增 `tests/unit/test_progress_ai_office_exec.cpp`（11/11 PASS），全量 CTest **25/25 PASS**、`validate_profiles.py` 通过、`build/cli-noxcb` 通过、Debian 10 打包门禁通过（`max GLIBC 2.17 <= 2.28`）。
  - 虚拟机真机实测（优化前 `bc40b487` → 最终版 `1e079bdc`）：
    - **阶段二编排可执行率**：`not_supported = 0 / 120`（**100.0%**，Live `deepseek-flash` `ai_parsed = 101` + `doc_derived = 19`，视觉探测 `PROBED_SUPPORTED`）；
    - **`AI_PLANNED` 实机执行率**：`0/162 (0.0%)` → **`117/120 (97.5%)`**（含 `DISPATCHED_UNVERIFIED` 共 `119/120 = 99.2%` 派发成功），有效验证通过率 **`94/120 (78.3%)`**（执行通过率 `80.3%`），`WINDOW_ACTIVATE_FAILED = 0`、`CIRCUIT_BREAKER_TRIPPED = 0`；
    - **整次计划用例执行率 / 有效验证率**：`37/203 (18.2%)` / `5/203 (2.5%)` → **`125/131 (95.4%)` / `100/131 (76.3%)`**（执行通过率 `80.0%`，大幅超过 40% 真实应用门禁）；
    - **深度 UI 探索**：发现 66 个控件/54 个子项，编排 3,500 条用例，并在真实 Excel 崩溃时立即停机（`APP_CRASH_DURING_CRAWL`，幽灵崩溃由 30 降至 **0**）；`TC-OFF-001` 真实保存崩溃仍被诚实捕获并留存回溯。

---

### 2026-12-22（U1–U5 跨应用通用化架构落地与 WPS Office 12 + Microsoft Office 2024 双应用实机验收）

针对 WPS Office 12 实测仅执行 `16/131 (12.2%)`、通过 `5/131 (3.8%)` 且提前熔断的问题，实施 **U1–U5 五项跨应用通用化架构改造**（零应用硬编码、零断言放宽、零虚假 PASS）：

- **U1 精准隐私边界与实时能力实测（`src/core/probe/control_probe.cpp`、`src/probes/win32_probe/wv_win32_probe.c`、`src/core/ai/privacy_guard.cpp`、`src/core/probe/capability_probe.cpp`）**：
  - 将角落「立即登录 / Sign in」按钮归类为 `destructive`（禁止点击）而非 `sensitive`，避免误杀整个工作区的视觉能力；放行显式「暂不登录 / 稍后登录 / Not now / Continue without signing in」跳过登录按钮（非 `destructive`、非 `sensitive`）；密码输入框、`password_edit` 与扫码/验证码 OCR 保持严格隐私拦截；
  - 64×64 合成数字视觉探针不再被屏幕文案误拦截；`keytips_available` 改为先激活窗口并结合版本兼容性 + 实测 `Alt` 顶部功能区视觉切换响应（在 WPS 12 上诚实回报 `false`，在 MS Office 2024 上诚实回报 `true`）；
  - 修复 `wv_win32_probe.c` 在 Wine 下通过跨进程 MSAA（`AccessibleObjectFromWindow` → `WM_GETOBJECT`）触发未实现桩函数 `oleacc.dll!CreateStdAccessibleProxyW` 导致撞崩 Excel 2024 的框架自致崩溃问题（Wine 下保留安全的 HWND + HMENU 探测，自绘功能区交由无崩溃 OCR/KeyTips/SoM 接管；原生 Windows 保留完整 MSAA）。
- **U2 通用工作区引导机 `WorkspaceBootstrap`（`src/core/engine/workspace_bootstrap.{h,cpp}`、`src/core/ai/ai_gateway.{h,cpp}`）**：
  - 零硬编码统一处理桌面应用启动后的多步入口流程：可跳过登录/扫码浮层（含两步「提示 → 暂不登录」确认框与无标题无边框弹窗）、主页启动中心（如 WPS 蓝色「+ 新建」）、新建类型选择器（视觉优先选择本地离线文档并避开需登录的云端/在线模板）、空白文档卡片与未知应用引导页；
  - 新增 `AiGateway::adviseWorkspaceBootstrap` 支持 `click_mark` 与归一化坐标 `click_point`（严格执行前景 Z-Order 归属过滤、忽略整窗背景容器、并严守 R9 破坏性/敏感叶控件矩形拦截）。
- **U3 闭环「先看再编排」（`src/core/engine/test_runner.cpp`、`src/core/ai/app_case_author.{h,cpp}`）**：
  - 将 `AppCaseAuthor` 对话编排延后至 `BASE-02 → WorkspaceBootstrap → CapabilityProbe` 之后，将真实主窗口标题、实时可见控件标签与实测能力注入 AI 提示词与阶段二裁决；非 KeyTips 应用明确禁止 AI 生成 MS Office KeyTips 路径。
- **U4 通用多级定位器链（`src/core/probe/locator_chain.cpp`、`src/core/ai/ai_gateway.{h,cpp}`、`src/core/plan/plan_compiler.cpp`）**：
  - 新增专用视觉定位接口 `AiGateway::locateTargetOnSomImage`（支持 SoM 编号与无文字图标归一化坐标，即使 OCR 为 0 框也可在隐私检查后定位并执行 R9 破坏性区域拦截）；OCR 重名歧义在视觉可用时移交 VLM 消歧（无视觉时严格保持 R9 `CLICK_TARGET_AMBIGUOUS` 拦截）；新增通用两步父标签路径步进（如「插入 > 表格」自动先点「插入」标签再重扫定位「表格」）。
- **U5 健康监测解耦（`src/core/engine/run_health_monitor.cpp`）**：
  - 真实耗时（`>= 50 ms`）的 `CLICK_TARGET_NOT_FOUND` 不再触发 `CONSECUTIVE_SAME_REASON` 应用重启/熔断，避免单个未展开子菜单项拖垮整次测试；`< 50 ms` 快速失败风暴仍严格触发 `FAST_FAIL_STORM`。
- **验证门禁与双应用虚拟机实测对比（`exe-harbor-debian11`）**：
  - 新增 `tests/unit/test_universal_u1_u5.cpp`（6 组核心回归，覆盖 U1–U5 全链路、两步「暂不登录」确认框、前景/背景 Z-Order 过滤、VLM `click_point` 破坏性区域拦截、父标签步进与熔断解耦）；全量 **26/26 CTest PASS**、`validate_profiles.py` 通过、`build/cli-noxcb` 通过、Debian 10 `.deb` 打包通过（`max GLIBC 2.17 <= 2.28`，含重编后的 `wv-win32-probe-{x86,x64}.exe`）。

| 实机验证应用（HIGH + AI + Deep UI Crawl） | 改造前执行率 / 有效通过率 | 改造后执行率 / 有效通过率（计划内 131 条） | `AI_PLANNED` 120 条有效通过 | `keytips` / `vision` 实测 | 熔断次数 |
| --- | --- | --- | --- | --- | --- |
| **WPS Office 12**（`da922e5f` → `15e3683a`） | `16/131 (12.2%)` / `5/131 (3.8%)` | **`89/131 (67.9%)` / `64/131 (48.9%)`**（总计 `69 PASS / 161`） | `0/120 (0.0%)` → **`57/120 (47.5%)`** | `false` / `PROBED_SUPPORTED` | `1` → **`0`** |
| **Microsoft Office 2024 Excel**（`1e079bdc` → `bf664147`） | `125/131 (95.4%)` / `100/131 (76.3%)` | **`126/131 (96.2%)` / `104/131 (79.4%)`**（总计 `114 PASS / 161`） | `94/120 (78.3%)` → **`97/120 (80.8%)`** | `true` / `PROBED_SUPPORTED` | **`0`** |

---

### 2026-12-23（混合模式入门教程检索与用户上传文档/视频驱动用例编排）

新增跨架构、可追溯、防注入的 **混合模式入门教程采集与蒸馏引擎（`TutorialIngestor`）**，支持将 **联网搜索 + 指定教程链接 + 用户上传文档/截图 + 用户上传演示视频** 统一融合进「先看实机界面、再编排用例」闭环：

- **四通道混合教程采集引擎（`src/core/tutorial/tutorial_ingestor.{h,cpp}`）**：
  - **通道 A（本地文档与截图）**：支持 `.md/.txt/.rst/.html/.htm/.pdf`（经可选 `pdftotext`）、`.docx/.odt`（经 `unzip` 无外部依赖提取 XML）、`.srt/.vtt` 字幕及 `.png/.jpg/.webp` 截图（视觉模型 VLM + 本地 `tesseract` OCR）；
  - **通道 B（本地演示视频与视频文件夹）**：支持单个 `.mp4/.mkv/.webm/.mov/.avi/.flv/.m4v` 文件或整个**入门视频/教程文件夹**（`expandInputPaths` 递归扫描，禁用符号链接防环路，按自然数字顺序如 `1_ → 2_ → 10_` 排序，自动配对并去重同名 `.srt/.vtt` 字幕，多视频时自动均衡分配关键帧预算），调用可选 `ffmpeg/ffprobe` 抽取并经 `ImageDiff` 去重的关键帧，结合 `AiGateway::extractTutorialFromImage`（视觉可用时）或本地 `tesseract` OCR 蒸馏出带时间戳的操作步骤、菜单路径与快捷键；无 `ffmpeg` 时无崩溃降级（`PARTIAL` + 字幕照常生效）；
  - **通道 C（用户指定 URL）** 与 **通道 D（混合联网搜索）**：支持博查（Bocha）、Tavily、自建 SearXNG、Bing API 以及零 Key 公开文档回退（DuckDuckGo / Wikipedia / GitHub README），内置 7 天本地可复现缓存（`~/.cache/WineVerity/tutorials/`）、`http_proxy`/`https_proxy`/`ALL_PROXY`（含 `socks5h://`）代理支持、SSRF 阻断、防 CAPTCHA/反爬绕过守卫（遇验证码直接记 `SKIPPED_ANTIBOT_OR_CAPTCHA`）及网页提示词注入清洗；
  - 每次运行自动归档 `replay_bundle/tutorial_sources.json` 与 `replay_bundle/tutorial_distilled.md` 并记录 `bundle_sha256` 与 `TUTORIAL_INGESTED` 事件。
- **AI 编排、CLI 与 GUI 全链路接入**：
  - `src/core/ai/ai_gateway.{h,cpp}`：扩展 `AiConfig` 持久化联网检索配置（模式 0600，绝不写入报告），新增 `AiGateway::extractTutorialFromImage`；
  - `src/core/ai/app_case_author.{h,cpp}` & `src/core/engine/test_runner.{h,cpp}`：将清洗后的教程参考块注入 AI 对话与实机编排（`tutorial_live_grounded` / `tutorial_grounded` / `tutorial_doc_only`），未开启 AI 时亦可根据上传教程为未知软件自动合成 `TC-TUT-*` 路径与快捷键用例；
  - `src/cli/main.cpp`：新增独立 `wineverity-cli tutorial-fetch` 子命令，并为 `run` 与 `ai-plan` 新增 `--tutorial-file`、`--tutorial-video`（均同时支持文件或目录）、`--tutorial-dir`、`--tutorial-url`、`--web-tutorial`/`--no-web-tutorial`、`--search-provider`/`--search-api-key`/`--search-endpoint`、`--no-tutorial-cache`；
  - `src/gui/widgets/ai_case_studio_widget.{h,cpp}` & `src/gui/main_window.{h,cpp}`：在 AI 用例工作室新增紧凑混合教程条（联网搜教程开关、上传文档、上传视频、视频/文档目录、添加 URL、清空资料与实时摘要），并在 AI 配置对话框新增联网检索源配置；`packaging/build_package.sh` 将 `ffmpeg, poppler-utils` 纳入 `Recommends`。
- **验证结果**：
  - 新增 `tests/unit/test_tutorial_ingestor.cpp`（6 组核心回归，含真实 `ffmpeg` 双场景 MP4 抽帧、真 `.docx` 解包、VTT 去重、注入/CAPTCHA/SSRF 拦截、博查/公开文档/缓存/离线降级与 AI/离线编排）及 `test_gui_workbench::testHybridTutorialDocVideoControlsAndStudio`；
  - 全量 **27/27 CTest PASS**、`build/cli-noxcb` 通过、Debian 10 `.deb` 打包门禁通过（`max GLIBC 2.17 <= 2.28`），本机实测 `tutorial-fetch` 同时成功采集 1 份文档 + 1 个真实 MP4 视频（`keyframes=2`, `subtitles=yes`）+ 2 篇在线公开文档（`warnings=[]`），已部署至 `exe-harbor-debian11` 并完成端到端实测验证。

---

### 2026-12-24（深色主题 OCR / 视觉探活 / 动态用例剪枝与缩放复位 / GUI 测试结果持久显示）

针对 Adobe Photoshop CS6 实测 3,619 条用例暴露的定位阻塞、长时无效重试、上下文超限与界面结果不留存问题，完成全链路修复并新增 GUI 结果持久化机制：

- **视觉探活与深色主题离线 OCR 修复**：
  - `src/core/ai/ai_gateway.cpp`：主动视觉探活合成图由 `64×64` 升级为 `256×96` 高对比大号纯像素数字（无斜杠开口 `0`），并支持单次偶发误读重试一次，消除 `deepseek-flash` 因图太糊误判 `vision_model_available=false` 的问题；
  - `src/core/probe/control_probe.{h,cpp}` & `src/core/probe/locator_chain.cpp`：新增 `preprocessImageForOcr`（深色背景自动灰度反色 + 2%–98% 分位对比拉伸）与 `stripMenuMnemonic`（精准剥离 `文件(F)`、`选择 S`、`3D(D)` 等 Win32 助记符），防止顶部徽标与菜单合并，并支持离线 OCR 中英文菜单双向别名唯一匹配（严守 R9 消歧与破坏性拦截）。
- **窗口缩放复位、同前置目标剪枝与生命周期增强**：
  - `src/core/engine/deep_ui_crawler.cpp` & `src/core/engine/failure_attributor.cpp`：动态抽样执行 `TC-UI-RSZ-*` 后无论成败均恢复主窗口基线尺寸；同一 Step-1 目标连续 `CLICK_TARGET_NOT_FOUND` 3 次且经弹窗/尺寸恢复仍无效时，对后续同前置目标冗余用例诚实快判 `BLOCKED (UPSTREAM_TARGET_UNLOCATABLE)`（归因 `FRAMEWORK`，记录 `root_cause_case`，零伪造 PASS），避免在单一失效入口上空耗数小时；
  - `src/core/engine/gui_lifecycle.{h,cpp}`、`src/core/engine/state_keeper.cpp`、`profiles/media_graphics.json`：增加异形黑边启动闪屏内容识别与 `PROFILE_MEDIA_GRAPHICS` 稳定性阈值（`ready_timeout_ms=90000`, `stable_window_ms=3000`）；退出确认框改用 `--psm 6` 对话框正文 OCR 与最多 8 轮 `否(N)` 清理，支持 Adobe 中文“存储…更改吗”多标签退出。
- **AI 语言对齐与超大报告诊断限流**：
  - `src/core/ai/app_case_author.{h,cpp}` & `src/core/engine/workspace_bootstrap.cpp`：依据实机可见标签自动识别界面语言（`zh-CN`/`en-US`）并向两轮 AI Prompt 注入界面语言强约束；
  - `src/core/engine/run_finalizer.cpp` & `src/core/ai/ai_gateway.cpp`：`diagnoseFailures` 发送精简故障摘要并设置 32 KB 硬上限，杜绝 3,500+ 用例报告触发超百万 token HTTP 400。
- **GUI 测试结果持久保存显示与显式清空按钮**：
  - `src/gui/main_window.{h,cpp}`：新增 `清空结果 / Clear Results` 按钮（点击时弹窗要求用户二次确认，默认焦点在「取消」防误触）与 `results/lastReportDir` + `results/explicitlyCleared` 持久化状态；用户未主动确认清空且未启动下一个程序测试时，切换强度/AI、静态分析下一个安装包乃至重启 WineVerity 均保持显示上次测试结果；点击「开始测试」运行下一个程序或主动确认「清空结果」时才清空替换；同时在主测试界面配置卡新增显眼「动态回测数量」微调框、`全量 3500 回测` 勾选开关（含二次确认弹窗、自动恢复原抽样数与 `ai_config.json` 同步）及旁侧小字说明（清晰解释用途及日常抽样 vs 发版前全量回测的使用时机）。
- **验证结果**：
  - 新增 `tests/unit/test_dark_ocr_vision_and_pruning.cpp`（7 组专项回归）与 `test_gui_workbench::testPersistentResultsPreservedUntilClearOrNextRun`，全量 **28/28 CTest PASS**、`build/cli-noxcb` 通过、Debian 10 `.deb` 打包门禁通过（`max GLIBC 2.17 <= 2.28`）。
- **GUI 基础体验与前置条件门禁修复（同日跟进）**：
  - **动态回测 / 全量 3500 强制 AI + HIGH 门禁**：`src/gui/main_window.cpp` 统一由 `syncRetestControlsFromConfig()` 控制 `m_spinRetestCount` 与 `m_chkFull3500Retest` 的启用态；未勾选「启用 AI 网关」或未切至「高强度 (HIGH)」时两项控件严格置灰禁用（同时在 `onRetestCountChanged`/`onFull3500RetestToggled`/`onStartTestClicked` 侧做双保险拦截），旁侧小字同步注明前提条件与使用场景；
  - **彻底修复「开始测试」按钮在紧凑配置栏及窄屏被挤出视口的问题**：`m_lblCompactSummary` 改用 `QSizePolicy::Ignored` 并缩短显示 `runId` 尾段（完整 ID 保留于 Tooltip），`m_btnCompactStart`/`m_btnCompactCancel`/`m_btnToggleCfg` 固定尺寸策略，彻底杜绝加载 64 字符历史报告 `runId` 后在页面 1–5 或收起配置时把「开始测试」「展开配置」挤出窗口右边缘；同步收紧 Row 2 `m_comboDisplay`/`m_comboIntensity` 宽度（`AdjustToContents` 防内部文字截断）避免 `AI 配置` 按钮在 `1280×800` 下右侧裁切；
  - **视觉打磨与回归矩阵升级**：新增 `chevron-up-{light,dark}.{png,svg}` 嵌入式图标替换 `QSpinBox` 箭头（与 U3 对齐），增强深色模式禁用态 `开始测试` 边框对比度；`test_gui_workbench` 新增全 6 页 + 长 `runId` 历史报告视口越界断言（`mapTo(&win)` 检查每个可见按钮不出界、`开始测试` 必可见）与 `AI OFF / AI+LOW / AI+HIGH` 三态单测，经真实截图逐张肉眼核验（浅色/深色 × 中/英文 × `1280×800`/`1366×768`/`1920×1080`），全量 **28/28 CTest PASS**。
- **GUI 交互流与虚拟机唤醒稳定性修复（同日第二批）**：
  - **选中文件不自动分析，点击「开始分析」再触发**：`MainWindow::onBrowseInput()` 仅填入路径并提示点击「开始分析」，按钮文案统一更新为 `开始分析 / Start Analysis`；
  - **「全量 3500 回测」启动默认不勾选**：`MainWindow::loadStartupAiConfig()` 启动加载本地配置时若 `max_exec_dynamic_cases >= 3500` 自动回落至日常抽样默认值 `30`，每次打开软件均默认未勾选，仅在当前会话由用户显式勾选并二次确认后生效；
  - **测试执行全过程实时跟随进度**：`RunProgressCallbacks` 新增 `onPlanUpdated` 与 `onCaseStarted`（接入 `TestRunner` Stage-2 计划融合与 `DeepUiCrawler` 动态执行），`CaseTreeModel` 新增 `appendPlannedCases` 与 `markCaseRunning`（实时高亮「执行中...」），`MainWindow` 实时滚动并高亮当前用例、刷新顶部汇总条实时计数，并将阶段日志与每条用例结果流式输出到底部详情面板（结束后自动选中首条异常/执行用例展示详情）；
  - **修复虚拟机休眠/锁屏唤醒后底部测试记录消失**：移除 `AppleCard` 的 `QGraphicsDropShadowEffect` 与 `AppleAnimatedStack` 的 `QGraphicsOpacityEffect` 离屏缓存（解决 Qt5 在 Linux X11 + VMware `New layout / No surface to present from` 唤醒后离屏 Pixmap 失效导致 `QTreeView`/`QPlainTextEdit` 白屏），改用原生自绘细边高光，并挂接 `ActivationChange`/`WindowStateChange`/`showEvent`/`QScreen::geometryChanged` 强制重绘与自愈刷新；新增 `test_gui_workbench::testManualAnalyzeTriggerLiveProgressAndWakePersistence`（25/25 PASS）。
- **Win32 弹出菜单定位/发现大突破 + GUI 清空策略与二轮动态再测拆分（同日第三批）**：
  - **根治菜单下拉项大量 `CLICK_TARGET_NOT_FOUND` 及动态用例数量偏少问题**：实机排查 Photoshop CS6 报告 `bf9416aa`（`TC-LC-04` / `TC-SEL-08` 截图可见 `文件`/`选择` 菜单已展开，但 `ControlProbe`/`LocatorChain` 仅截主窗口 `captureWindow(mainWindow)` 看不到独立 `#32768` 弹出菜单窗口，且 `ui_actions.cpp` 点击前 `activateWindow(mainWindow)` 反而导致菜单收起）：
    - `src/probes/win32_probe/wv_win32_probe.c` 新增 `#32768` 弹出菜单 `MN_GETHMENU (0x01E1)` 递归读取与精确矩形回退估算，并重编双架构 `wv-win32-probe-{x86,x64}.exe`；
    - `src/core/probe/control_probe.cpp` 在存在打开的 override-redirect 弹出菜单时不跳过 Win32 探针，支持 `captureScreen()` 与独立极性 `--psm 6` 弹窗 OCR，并对空/异常浮动子窗口自动回退主窗口与整屏裁切（根治 `DeepUiCrawler` `CONTROL_PROBE_FAILED`）；
    - `src/core/probe/locator_chain.{h,cpp}` 为 `win32_control_tree` 补齐助记符/快捷键剥离、双语菜单别名匹配与屏幕外隐藏控件剔除（修复 Photoshop `y=10745` 隐藏按钮误命中）；在有打开弹出菜单时对离线 OCR 与 Vision SoM 切换为 `captureScreen()` 整屏画面；U4 多级菜单步进支持 `target_name`/`target_path` 双字段、`>` 三级子菜单步进、打开父菜单前先收拢残留弹出菜单、Vision SoM 父菜单兜底与打开后实机 `liveProbeCallback` 刷新；
    - `src/core/engine/ui_actions.cpp` 在有打开弹出菜单时跳过 `activateWindow(mainWindow)`，防止点击前意外关闭菜单；`deep_ui_crawler.cpp` 过滤顶部角标 OCR 噪声、在展开经典下拉菜单后正确收拢并修复 `discovered_ui_tree.json` 的 `ok`/`executed_cases_count` 落盘时机；`workspace_bootstrap.cpp` 为 `PROFILE_MEDIA_GRAPHICS` 空画布启动增加空白画布引导。
  - **两阶段测试工作流（首轮测试 + 独立「再测生成用例」按钮）**：
    - `RunOptions` 新增 `executeGeneratedDynamicCases`（GUI 首轮设为 `false`，专注跑完固定+AI 规划用例并扫描界面保存全量 `authored_ui_cases.json`）与 `dynamicCatalogReplayMode` + `dynamicReplayCases`（二轮直接基于 `BASE-01/02/06` 实机回测首轮生成的动态用例，内置同前置 3 次未定位快剪与窗口尺寸复位）；
    - `MainWindow` Row 2b 新增 `再测生成用例 (N)` 按钮，首轮结束或载入含 `authored_ui_cases.json` 报告后自动亮起，按「动态回测数量 / 全量 3500 回测」启动二轮测试。
  - **重启清空与换包清空**：移除 `MainWindow` 启动自动恢复上次报告行为（历史报告仍保留于「打开报告... / 最近运行」）；选择新 `.deb` 或点击「开始分析」时立即清空旧包测试用例与报告视图。
  - **实机与回归验证结果**：
    - 单元与打包门禁：全量 **28/28 CTest PASS**（含 `test_gui_workbench` 25/25、`test_dark_ocr_vision_and_pruning` 8/8 新增 `#32768`/隐藏控件/`target_name` 路径步进回归）、`build/cli-noxcb` 通过、Debian 10 `.deb` 打包门禁通过（`max GLIBC 2.17 <= 2.28`）；
    - 虚拟机 `exe-harbor-debian11` Adobe Photoshop CS6 实机 Phase-1 对比：
      - 改造前（`510998ef` / 用户原报 `bf9416aa`）：执行 `67/129 (51.9%)`，有效验证通过 `28/129 (21.7%)`（`bf9416aa` 为 `36/110 = 32.7%`），实机爬行控件 `0`（`bf9416aa` 仅 `27`）；
      - 改造后（`6fd7e5c5`）：执行 **`75/129 (58.1%)`**，执行通过率 **`55/75 (73.3%)`**，有效验证率 **`55/129 (42.6%)`**（跨过 40% 实机门禁；`FIXED 9/9 = 100%`，`AI_PLANNED 46/66 = 69.7%`），`DeepUiCrawler` 实机展开 4 层菜单发现 **`187`** 个控件/子项（10 个选项卡 + 18 个弹出菜单 + 182 个子项）并编录 **`3,500`** 条动态用例至 `replay_bundle/authored_ui_cases.json`（首轮 `executed_cases_count=0`，交由二轮按钮按需再测），同时真实捕获并完整记录了 `TC-NET-03` 的 Wine `conhost.exe` 崩溃回溯（`APP_CRASH`）。

---

### 2026-12-25（第二阶段待回放 3,500 用例醒目操作横幅与全工作区直达入口）

针对首轮高强度测试结束或收起配置栏后，用户难以直接找到 3,500 条已生成待回放用例启动入口的问题，完成多入口醒目化升级：

- **全工作区置顶蓝边操作横幅（`#ApplePhase2Banner`）**：在 [main_window.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/gui/main_window.cpp) 顶部摘要条正下方（独立于可折叠配置卡）新增 `m_phase2BannerCard`，当首轮生成动态用例库或加载包含 `replay_bundle/authored_ui_cases.json` 的历史报告后自动亮出，清晰展示 **「第二阶段就绪：已生成 N 条待回放用例」**、内联「回放条数」微调框、「全量 3500」勾选框与醒目蓝色主按钮 **`▶ 开始回放 / ▶ 开始全量回放 (3500)`**，与配置卡双向同步，且在加载已有历史报告时即刻可用（无需手动展开配置切换强度）；清空结果或空启动时自动隐藏。
- **紧凑配置栏 & AI 用例工作室同步直达**：在收起态顶部紧凑栏新增 `m_btnCompactRetest` 高亮主按钮，在 [ai_case_studio_widget.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/gui/widgets/ai_case_studio_widget.cpp) 顶部卡片同步展示发现统计与 `▶ 开始回放生成用例` 主按钮，并修复重开历史报告时树表同步显示编录用例与清空结果同步清理统计状态；配套 [apple_theme.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/gui/theme/apple_theme.cpp) 浅色/深色双主题样式。
- **回归与视觉核验**：在 [test_gui_workbench.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/tests/gui/test_gui_workbench.cpp) 新增 `testProminentPhase2ReplayBannerAndCompactTriggers`（26/26 PASS），并在 `1280×800` 浅色/深色 × 中/英文截图下逐张肉眼核验零裁切、零越界。

### 2026-12-25（二轮 3500 回放仅执行 106 条的根因修复）

实机报告 `f7c55d1a`（Photoshop CS6，3500 条回放）：执行 `106/3503`，其中 `3190` 条被 `UPSTREAM_TARGET_UNLOCATABLE` 同前置剪枝快判。根因与修复：

- **剪枝误把资源耗尽当成目标不存在**：视觉调用额度 `80/80` 用完后，所有依赖视觉定位的步骤都报 `Vision call budget exhausted`，旧规则连续 3 次即封禁整个顶层菜单分支（`窗口` 952 条、`视图` 851 条……，且这些菜单前面均已成功点过）。新增 `LocatorChain::isTransientLocatorResourceFailure`，视觉/文本额度耗尽与 AI 超时不再计入未命中；本轮已成功定位过的根目标需连续 10 次真实未命中才剪枝（未成功过的仍为 3 次）。同时作用于 [test_runner.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/test_runner.cpp) 二轮回放与 [deep_ui_crawler.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/deep_ui_crawler.cpp) 首轮抽样。
- **路径中的爬虫内部分组名**：`顶部选项卡 > 编辑 > 弹出菜单 > 拷贝` 中的“顶部选项卡/弹出菜单”屏幕上不存在，导致 U4 逐级定位失败并退化为视觉定位。新增 `LocatorChain::sanitizeSyntheticPath`，执行时清洗（兼容旧用例库），新用例库在 `makeClickStep` 源头写入干净路径。
- **同一目标重复消耗定位资源**：[ui_actions.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/ui_actions.cpp) 新增运行期位置记忆 `RunSession::locatorMemo`：首次定位成功后记录位置与该区域像素块，后续仅当窗口几何一致且实时像素块差异 `≤ 3%` 时复用（`memo_patch_verified`），否则回到完整 LocatorChain，绝不盲点旧坐标；命中时跳过 Win32 探针调用。
- **OCR 噪声伪控件**：新增 `LocatorChain::isLikelyOcrNoiseLabel`（快捷键列如 `CtrhC`/`Ctrl+O`、单字碎片、纯数字标点），首轮爬取不再收录；GUI 二轮回放在计划阶段排除旧用例库中的噪声用例并在状态栏报告排除条数。
- **验证**：新增 `test9_SyntheticPathSanitizeTransientFailureAndOcrNoise`；全量 **28/28 CTest PASS**、`build/cli-noxcb` 通过、Debian 10 `.deb` 门禁通过（`max GLIBC 2.17 <= 2.28`），已安装至 `exe-harbor-debian11`。

### 2026-12-25（二轮动态回放执行率从 22.4% 提升至 95.6%，达成 ≥90% 目标）

针对实测报告 `9c1577b5`（执行率 `353/1575 = 22.4%`，`400/400` 视觉额度耗尽、`603` 条阻塞）及后续 200 条实机逐轮排查暴露的深色菜单 OCR/视觉漂移、外部浏览器遮挡与空白画布未创建问题，完成全链路改造：

- **首轮记录坐标锚点 + 几何兜底（[locator_chain.h](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/probe/locator_chain.h)、[locator_chain.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/probe/locator_chain.cpp)、[ui_actions.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/ui_actions.cpp)、[deep_ui_crawler.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/deep_ui_crawler.cpp)、[action_registry.json](file:///home/mecry/文档/问题记录/自动化测试验证/profiles/action_registry.json)）**：
  - `makeClickStep` 持久化 `recorded_rect`，并在回放计划期自动从 `discovered_ui_tree.json` 回填旧目录坐标（11,938 个步骤）；
  - 定位链新增 `recorded_anchor_ocr`（仅对锚点小区域做单行 OCR 模糊核验，零视觉调用）与 `recorded_anchor_geometry`（当深色小字 OCR 无法识别时，在满足可见非空白 `lumaStdDev >= 10`、子菜单项有弹出窗口覆盖、且严守 R9 破坏性拦截的前提下作为确定性定位，同时交叉校验视觉模型输出防止跨菜单误点）；
  - `RunSession::locatorMemo` 增加结构相似度（`SSIM >= 0.85 && hamming <= 8`）容忍菜单悬停高亮，`test_runner.cpp` 用例间自动 Escape 收拢残留弹出菜单。
- **共享二轮回放计划器与 CLI 入口（[dynamic_replay_planner.h](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/dynamic_replay_planner.h)、[dynamic_replay_planner.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/dynamic_replay_planner.cpp)、[main.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/cli/main.cpp)、[main_window.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/gui/main_window.cpp)、[control_probe.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/probe/control_probe.cpp)）**：
  - GUI 与 CLI 共用 `DynamicReplayPlanner`（新增 CLI `--replay-catalog` / `--replay-count`），如实汇报质量门禁排除数（OCR 噪声 / 左侧纯图标栏误认 / 状态栏数字文本 / 屏幕外隐藏控件）与坐标回填数；同步在 `control_probe.cpp` 源头抑制左侧纯图标栏与低置信 2 字图标误认。
- **外部辅助浏览器遮挡自动清理与空白画布引导修复（[test_runner.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/test_runner.cpp)、[workspace_bootstrap.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/workspace_bootstrap.cpp)）**：
  - 修复点击 `帮助 > 资源` 弹出全屏 Mozilla Firefox 遮挡非合成 Xvfb 主窗口导致后续用例误判 `SESSION_UNOBSERVABLE` 短路的根因：对非被测应用、非崩溃框的外部浏览器/阅读器窗口（Firefox/Chromium/winebrowser/Evince 等）自动关闭并记录 `EXTERNAL_HELPER_WINDOW_CLOSED`，被遮挡时尝试安全提权恢复；
  - 修复 `WorkspaceBootstrap` 发送小写 `"n"` 被 `keyNameToKeySym` 拒发导致 `PROFILE_MEDIA_GRAPHICS` 未能自动新建画布的 bug，改为大写 `"N"` 并支持 MDI 稳定重试，`BLANK_CANVAS_OPENED` 第 1 次即生效。
- **实机与回归验证**：
  - [test_dark_ocr_vision_and_pruning.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/tests/unit/test_dark_ocr_vision_and_pruning.cpp) 新增 `test10`（坐标锚点 OCR/几何验证与计划器门禁）与 `test11`（Firefox 遮挡自动关闭恢复），13/13 PASS；全量 **28/28 CTest PASS**、`test_gui_workbench` 26/26 PASS、`build/cli-noxcb` 通过、Debian 10 `.deb` 打包门禁通过（`max GLIBC 2.17 <= 2.28`）并已安装至 `exe-harbor-debian11`；
  - 虚拟机 Photoshop CS6 200 条实机回放验证（`bceb8b34`）：
    - **总实际执行率：`194/203 (95.6%)`**（动态用例 **`191/200 = 95.5%`**，对比改造前 `22.4%` 提升 +73.2 个百分点）；
    - **总有效通过率：`185/203 (91.1%)`**（动态用例 **`182/200 = 91.0%`**，`DISPATCHED_UNVERIFIED = 0`）；
    - 200 条全程仅消耗 **14 次**视觉 API（`memo_patch_verified=236`、`recorded_anchor_geometry=45`、`recorded_anchor_ocr=41`、`offline_ocr=33`、`vision_som=14`），耗时约 21 分钟，并完整触发 `BLANK_CANVAS_OPENED` 与 `EXTERNAL_HELPER_WINDOW_CLOSED`。
  - **虚拟机 Photoshop CS6 全量 1,486 条实机回放验收（`fd64b74f`，已发布至 `~/.local/share/WineVerity/reports/`）**：
    - **总实际执行率：`1,423/1,489 (95.6%)`**（动态用例 **`1,420/1,486 = 95.6%`**）；
    - **总有效通过率：`1,406/1,489 (94.4%)`**（动态用例 **`1,404/1,486 = 94.5%`**，执行通过率 **`1,404/1,420 = 98.9%`**）；
    - 8 大动态维度全部超过 91% 通过（`UND 97.1%` / `CMB 96.0%` / `DAT 94.3%` / `KEY 93.6%` / `REP 93.6%` / `RND 92.9%` / `RSZ 92.9%` / `INV 91.4%`）；
    - 全量 1,486 条仅消耗 **62/400 次**视觉 API（`memo_patch_verified=3,985`、`recorded_anchor_geometry=139`、`recorded_anchor_ocr=57`、`offline_ocr=52`、`vision_som=62`、`win32_control_tree=3`），耗时约 90 分钟，`run_status=COMPLETED`、`cleanup_status=OK`（`BASE-06` 退出超时，无僵尸进程，资源回收正常）。

### 2026-12-26 ~ 2026-12-27（跨多类型应用通用适配与 3,500+ 全量实跑闭环）

在 WPS Office 12、Photoshop CS6 以及 6 类零登录常见 Windows 应用（Notepad++ 8.9.9.1、SumatraPDF 3.6.1、7-Zip 26.06、LazPaint 7.3、VLC 3.0.24、DB Browser for SQLite 3.13.1）上开启 3,500+ 全量编录与回测，集中解决跨架构通用性与大规模回放瓶颈（commits `752d937`、`b10676c`、`e2acb35`、`a07f6dd`、`d000328`）：

- **跨应用控件发现与菜单栏全覆盖（[control_probe.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/probe/control_probe.cpp)、[deep_ui_crawler.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/deep_ui_crawler.cpp)）**：
  - 支持自适应极性拆行（VLC 亮菜单栏 + 纯黑画布）与顶栏 `--psm 6` 水平补全（7-Zip / DB Browser 中文助记符菜单），并按同水平行提升全排顶栏菜单为可扩展 `tab_item`；
  - 放行 Wine 下 Qt5 `QMenu` 有界弹出窗口（保留 `>=70%` 全屏覆盖与 `tooltip`/`splash` 过滤）；排除 `SysTabControl32`、`Scintilla`/`RichEdit*`、`DocView`/`MsoDock*` 等纯容器；
  - 无边框隐藏菜单扩展 `Alt+F/V/G/Z/A/S/H` 遍历（SumatraPDF 发现 67 控件 / 3,500 用例）；
  - 过滤全屏/隐藏菜单/专注模式/外链捐赠等破坏窗口框架的菜单项，修正 `isPersistentRibbonUi` 判定避免误伤经典 Win32 菜单，并强制要求出现**全新级联子菜单窗口**才注册深度 ≥3 子项（彻底消除 `Edit > Paste > ...` / `文件 > 合并文件 > ...` 虚假 3 级链）。
- **直跑 `.exe` 环境与弹窗/浏览器治理（[l1_sandbox.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/drivers/sandbox/l1_sandbox.cpp)、[gui_lifecycle.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/gui_lifecycle.cpp)、[test_runner.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/test_runner.cpp)、[ui_actions.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/ui_actions.cpp)）**：
  - `direct_exe` 统一配置 `WINEARCH=win64`、宿主中文字体软链与 `FontSubstitutes`、无 overlay 宿主的可写临时应用副本（`<=256 MB`）及 75s 冷启动就绪下限；
  - 模态对话框与启动辅助小窗隔离（不劫持 `mainWindow`），补充 Win32 `MB_YESNO` `'N'` 键安全取消与用例内异步外部浏览器（Firefox/Chromium）自动关闭及焦点恢复。
- **3,500+ 回放 10×–15× 提速且零降级断言（[ui_actions.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/ui_actions.cpp)、[locator_chain.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/probe/locator_chain.cpp)）**：
  - 未命中像素缓存时优先走 35ms `recorded_anchor_ocr`（双侧 R9 拦截）与 15ms Phase-2 `recorded_anchor_geometry`（带实时弹出菜单覆盖 + 非空字形 + R9 守卫；已验证弹出菜单内低对比度灰字阈值 `lumaStdDev >= 4.0`），跳过无谓 2–3s Wine 探针启动；U4 路径回退跳过 `(Alt+X)` 热键父节点。
- **虚拟机 3,500+ 规模实跑验收（`exe-harbor-debian11`, `wine-11.16`）**：
  - **SumatraPDF 3.6.1 全量回放**（`sumatrapdf-3-6-1-64_20261227T082429611Z_eb59e940`，`COMPLETED / OK`，146.7 min）：
    - **实际执行率 `3,229/3,399 (95.0%)`**，**有效验证率 `3,158/3,399 (92.9%)`**（`FIXED 3/3 = 100.0%`，`DYNAMIC 3,155/3,396 = 92.9%`，执行通过率 `97.8%`；`INV/RND/UND/REP/KEY/DAT` 均 ≥97.0%，`XMOD` 2,574/2,717 = 94.7%）。
  - **Notepad++ 8.9.9.1 全量 3,503 队列**（`notepad_20261227T054125630Z_a0d62b7e`，120 min 优雅归档）：
    - 实跑 `917` 条动态用例：**`EXEC = 915/917 (99.8%)`**，**`PASS = 898/917 (97.9%)`**（`UND/REP/KEY` 全部 `132/132 = 100.0%`，`CMB 255/257 = 99.2%`）。
  - **Phase 1 编录规模**：Notepad++ `132 控件 / 3,500 用例`、SumatraPDF `67 控件 / 3,500 用例`、LazPaint `65 控件 / 3,500 用例`、7-Zip `51 控件 / 2,583 用例`、VLC `47 控件 / 2,346 用例`、DB Browser `13 控件 / 114 用例`。
  - **回归门禁**：[test_dark_ocr_vision_and_pruning.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/tests/unit/test_dark_ocr_vision_and_pruning.cpp) 21/21 PASS，全量 **28/28 CTest PASS**、`scripts/validate_profiles.py` PASS、`build/cli-noxcb` PASS、Debian 10 `.deb`（`max GLIBC 2.17 <= 2.28`）构建与虚拟机部署通过。

### 2026-12-27（通用框架架构升级：去应用特判的 5 项通用机制落地）

针对“每换一个应用都要按个案补规则”的共性痛点，将此前散落的经验收敛为 **5 项与具体应用名、语言、词表解耦的通用框架机制**：

- **双架构原生 `HMENU` 探针与 `GetMenuBarInfo` 几何补齐（[wv_win32_probe.c](file:///home/mecry/文档/问题记录/自动化测试验证/src/probes/win32_probe/wv_win32_probe.c)、[control_probe.h](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/probe/control_probe.h)、[control_probe.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/probe/control_probe.cpp)）**：
  - `Win32ControlProbe` 自动按目标前缀 `WINEARCH` 匹配 `wv-win32-probe-x64.exe` / `wv-win32-probe-x86.exe`（并按位宽分别 stage 至沙箱），并在顶层水平菜单 `GetMenuItemRect` 返回空时回退 `GetMenuBarInfo(OBJID_MENU)`；原生 `MFS_GRAYED`/`MFS_DISABLED` 禁用态直接透传。
- **窗口框架不变式（Chrome Invariant）与拓扑级异进程外窗通杀（[gui_lifecycle.h](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/gui_lifecycle.h)、[gui_lifecycle.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/gui_lifecycle.cpp)、[deep_ui_crawler.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/deep_ui_crawler.cpp)、[test_runner.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/test_runner.cpp)、[ui_actions.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/ui_actions.cpp)）**：
  - 新增 `GuiLifecycle::isForeignExternalWindow`：当主窗口为 Wine `.exe` 时，任何异 PID、非 `.exe` 的外部宿主顶层窗口（无论具体浏览器/查看器名称）一律自动识别并关闭恢复焦点，统一替换 `test_runner.cpp` / `ui_actions.cpp` 的硬编码浏览器名列表；
  - 新增 `GuiLifecycle::isChromeInvariantViolated`：基于几何（非全屏→全屏接管）与顶栏视觉不变式（清晰菜单带 `lumaStdDev >= 12` 突变为平坦空白 `< 4.5`）在爬取期动态发现破坏窗口框架的菜单项，自动恢复（`F11`/`Escape`/还原尺寸）并剔除出用例库，零语言/关键词依赖。
- **运行时 `windowResizable` 能力自检与 `detectedUiArchetype` 自动分类（[run_session.h](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/run_session.h)、[deep_ui_crawler.h](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/deep_ui_crawler.h)、[deep_ui_crawler.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/deep_ui_crawler.cpp)）**：
  - 爬取前单次轻测 `resizeWindow` 验证窗口是否可缩放，拒收缩放时记录 `CAPABILITY_WINDOW_NOT_RESIZABLE` 并在编排期跳过 Pass-5 重复 `RSZ` 变体；自动输出 `detectedUiArchetype`（`native_hmenu` / `persistent_ribbon` / `custom_top_bar` / `borderless_alt_menu`）。
- **弹出菜单禁用态（相对对比度）自动感知 + 水平行能量带自适应切带（[control_probe.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/probe/control_probe.cpp)）**：
  - 非原生弹出菜单按同菜单内各项目局部对比度相对中位数的比值（`< 0.42 && < 16.0`）自动标出 `enabled=false` 禁用项；新增 `ControlTreeSnapshot::detectTopMenuBandBottom` 按行水平梯度能量自适应定位顶栏菜单底边。
- **交互卫生协议：指针归位去悬停高亮 + 顶层菜单防点关（[display_driver.h](file:///home/mecry/文档/问题记录/自动化测试验证/src/drivers/display/display_driver.h)、[xvfb_display_driver.h](file:///home/mecry/文档/问题记录/自动化测试验证/src/drivers/display/xvfb_display_driver.h)、[xvfb_display_driver.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/drivers/display/xvfb_display_driver.cpp)、[ui_actions.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/src/core/engine/ui_actions.cpp)）**：
  - 新增 `IDisplayDriver::movePointer(x, y)`，每次 `Escape` / 菜单清理后将鼠标归位至主窗口底部安全角消除蓝底悬停高亮；点击顶层菜单前若检测到残留弹出菜单则先 `Escape` 收拢再点，避免把目标菜单点关。
- **验证**：新增 `test22_UniversalFrameworkMechanisms`（[test_dark_ocr_vision_and_pruning.cpp](file:///home/mecry/文档/问题记录/自动化测试验证/tests/unit/test_dark_ocr_vision_and_pruning.cpp) 22/22 PASS），全量 **28/28 CTest PASS**、`scripts/validate_profiles.py` PASS、`build/cli-noxcb` PASS、Debian 10 `.deb`（`max GLIBC 2.17 <= 2.28`）构建部署通过；虚拟机 4 类架构应用无特判实测中 LazPaint 提升至 `90 控件 / 3,500 用例 / DYN_PASS=26/30 (86.7%)`、7-Zip `29/30 (96.7%)`、VLC `FIX=9/9 (100%) / DYN_EXEC=30/30 (100%)`。


