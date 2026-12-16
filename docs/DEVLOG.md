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
