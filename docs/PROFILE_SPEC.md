# WineVerity 固定测试框架与用例契约规范（PROFILE_SPEC · v0.2）

本文档严格遵循 [docs/ARCHITECTURE.md](ARCHITECTURE.md) 第 4.3–4.6 节与第 7.2 节，定义 `profiles/` 目录下内置应用测试框架（Profile）的数据结构、校验规则与分类契约。

> **格式决策**：架构约定 `profiles/*.yaml` 与 JSON 共享完全一致的字段契约，统一编译为 `TestPlan`。为降低 LoongArch/ARM64 及 Qt 5.11–5.15 环境的跨架构构建依赖，内置模板默认采用 **UTF-8 JSON（Schema v0.2）**，由 Qt5 `QJsonDocument` 原生加载；后续可扩展支持同构 YAML 模板。

---

## 1. 六大功能分类（`category_id`）

| `category_id` | 功能分类 | 典型测试目标 |
| :--- | :--- | :--- |
| `CAT_LIFECYCLE` | 生命周期与稳定性 | 解包/初始化、冷热启动、内存/CPU、正常退出与零残留 |
| `CAT_INTERACTION` | 操作交互 | 菜单、按钮、输入法/文本、快捷键、文件保存与回读 |
| `CAT_NETWORK` | 网络连接 | 本地 Mock HTTP/HTTPS/WS/TCP、证书、下载落盘、断网恢复 |
| `CAT_RENDER` | 页面渲染 | 非白屏/黑屏、DPI 与缩放重绘、中文字体、图表/图例对齐 |
| `CAT_SERVICE` | 服务与进程 | 业务进程存活、伴随服务状态、托盘驻留、端口与 IPC |
| `CAT_STRESS` | 高频压力与异常恢复 | 仅 `HIGH` 可执行的限时连击、快捷键并发、停压后稳态回落 |

---

## 2. 严重程度（`severity`）与必测标记（`required`）

`severity` 表示断言失败时的预设影响等级；`required`（布尔）表示当前场景下是否必测；`intensity`（`LOW`/`HIGH`）表示适用测试强度。三者相互独立：

| `severity` | 等级名称 | 判定依据 |
| :--- | :--- | :--- |
| `P0` | 严重阻塞 | 无法启动、核心流程中断、崩溃或数据丢失 |
| `P1` | 影响使用 | 常用功能异常或效率明显受损，存在替代路径 |
| `P2` | 非常用功能问题 | 低频功能、少用导出格式或边界选项异常 |
| `P3` | 图表等显示问题 | 图表/图例/图标/字体/间距等外观问题，不影响数据与操作 |

---

## 3. 用例字段强校验规则（对应验收用例 A09）

每条用例在 `TestPlan` 编译阶段必须通过以下校验，否则在启动前拒绝并返回 `case_id / step_id / 字段路径`：

1. `case_id`、`name` 非空，`case_id` 在同一计划内唯一。
2. `category_id` 必须属于六大标准枚举之一。
3. `severity` 必填且限 `P0` / `P1` / `P2` / `P3`（禁止沿用 v0.1 的 `priority`）。
4. `required` 必填且为布尔值。
5. `source` 必填且限 `FIXED` / `MANUAL` / `AI_PLANNED` / `AI_RUNTIME_EXPANDED`。
6. `depends_on` 为字符串数组（默认 `[]`），元素必须指向同计划内已存在的 `case_id`，且不允许依赖环。
7. `platforms`（如 `["WINE", "WINDOWS"]`）、`requires`（能力标识数组）、`preconditions`（前置状态数组）均须来自注册表。
8. `steps` 为非空有序数组，每条步骤必须包含唯一 `id` 与注册表 [profiles/action_registry.json](../profiles/action_registry.json) 中已登记的 `action`；步骤参数必须符合注册表定义的类型、必填项、枚举值与数值范围（如 `hotkey.keys` 必须为非空有效键名数组）；任何引用 `target_ref`、`token_ref`、`baseline_ref` 的步骤之前必须存在对应 `bind`；每条用例至少含有一条在注册表中标记 `is_assertion: true` 的断言步骤（禁止仅按 `assert_` 字符串前缀放行）。
9. `stress_profile` 仅允许出现在 `intensity: "HIGH"` 的 `CAT_STRESS` 用例中；`LOW` 模式严禁执行。
10. 已在 `action_registry.json` 登记但标记 `implemented: false` 的动作允许模板加载，但在当前后端执行前必须明确记为必测 `BLOCKED` 或可选 `SKIP`（`ACTION_NOT_IMPLEMENTED`），不得跳过校验或静默通过。

---

## 4. 菜单交互、窗口就绪、平台适用性与归档校验约定（M1c）

- **窗口就绪、多窗候选与尺寸断言（R1 / T5）**：`BASE-02` 的 `wait_business_ready` 仅过滤 Wine 基础设施窗与显式闪屏窗（`< 32x32` 或标题为 `splash` / `splash screen`），不以业务尺寸充当闪屏过滤器；每次轮询按入口进程归属、窗口角色（排除辅助工具面板）、渲染非空白与断言尺寸重新评估所有候选窗口，不锁定枚举顺序。`assert_window_ready` 严格读取冻结 `StepSpec` 中的 `id`、`min_width`、`min_height`、`timeout_ms` 参数，在通过时保存当前满足断言的实测帧（`s3` 与 `s2` 分别记录候选出现时间与业务就绪时间及对应尺寸截图），未达标时记 `FAIL / WINDOW_SIZE_BELOW_THRESHOLD`。`BASE-02.requires` 为 `["display_capture", "window_match"]`，确保仅视觉驱动（B02）可运行视觉就绪检查而将强依赖进程的 `BASE-03/04/05/06` 标记为 `BLOCKED / CAPABILITY_MISSING`。
- **二次启动复用验证（T1）**：启用 `--verify-second-launch` 时在冻结计划中生成独立用例 `BASE-02-REUSE`（依赖 `BASE-06`），按 `attempt=2` 完整复用首启的候选窗、尺寸、非白屏、响应（`assert_window_responsive`）与优雅退出判据；任何启动失败、无窗口、白屏、尺寸不足、关闭拒发或超时均如实判 `FAIL` 或 `INCOMPLETE` 且 CLI 非零退出，避免把同一固定用例计两次。
- **菜单身份、提示窗过滤与登录弹窗前置门禁（R2 / T4）**：`assert_menu_state` 要求驱动支持弹窗观测（`supportsPopupObservation()`），按目标进程 PID / `WM_TRANSIENT_FOR` 与弹窗角色严格排除 `tooltip`/`notification`/`splash`/`dnd`，并校验目标窗口左上角锚定弹窗内渲染变化；当步骤声明 `expected_menu_names` 或 `expected_menu_items` 时（如 `TC-UTL-002` 声明 `File / 文件` 与稳定菜单项），通过驱动元数据或菜单栏/弹窗裁剪预处理 OCR 核验菜单身份——确认打开错误菜单（如 `Format`）记 `FAIL / WRONG_MENU_OPENED`，缺少可验证身份判据时记必测 `BLOCKED / MENU_IDENTITY_UNVERIFIABLE`（0 缺陷）。就绪阶段识别到登录弹窗且 `login_strategy=skip` 时，依赖 `STANDARD_FILE_MENU` / `LOGIN_COMPLETED` 前置的用例记 `BLOCKED / LOGIN_REQUIRED`（可选记 `SKIP`）、0 缺陷。
- **窗口响应探针统一口径**：`BASE-05`、`BASE-02-REUSE` 与领域用例共用同一 `assert_window_responsive` 动作处理器，默认要求窗口声明并响应 `_NET_WM_PING`；若应用窗口不声明 `_NET_WM_PING`，仅当步骤显式声明 `"allow_ui_roundtrip_fallback": true` 且同一用例上下文内已获得真实 UI 状态闭环证据时方可通过；否则按缺少有效探针记必测 `BLOCKED` / 可选 `SKIP`（`WINDOW_PING_UNSUPPORTED`）。
- **平台适用性与阶段内拓扑依赖（R3 / T6）**：`CaseExecutor` 与 `ResultAggregator` 共享 `ResultAggregator::evaluateApplicability()` 判定规则；用例执行任何步骤与截图前先核对 `platforms`（如 `["WINDOWS"]` 在 Wine 环境下直接记 `N/A / PLATFORM_NOT_APPLICABLE` 且零步骤、零截图）。`PlanCompiler::validateCases()` 在编译期拒绝跨阶段逆向依赖与依赖环；执行阶段内采用稳定拓扑排序（无依赖关系用例保持原模板顺序），不受数组声明顺序影响。
- **遥测窗口与持续高负载判据（T8）**：`sample_memory_window`、`sample_cpu_window` 与 `wait_idle` 严格按生效配置采样，不静默截断计划时长；默认 `baseline_l0.json` 中 `BASE-04`（11,000 ms / 500 ms 步进，满足 5,000 ms 预热后 `>= 10` 样本）与 `BASE-05`（16,000 ms / 1,000 ms 步进，满足 15,000 ms 持续高 CPU 告警窗口）均具足量样本；`evaluateSustainedHighCpu()` 仅在连续达到 `idle_cpu_warn_duration_ms` 时触发告警，避免单点峰值误报；步骤事件明确记录 `duration_source`（`plan` / `override`）并分别报告 `process_alive` 与 `trend_determinable`。
- **归档完整性、跨文件一致性与对比规则等价性（R5 / T3 / T7）**：`ReportWriter::publish()` 最后原子写入 `.published`；`ArchiveValidator` 除校验 `.published` 与核心产物非空外，还交叉核验 `replay_recipe.json`、`baseline_metrics.json`、`payload_locator.json` 与 `result.json` 的 `run_id`、`entry_id`、计划用例、遥测和载荷元信息一致（不一致记 `ARCHIVE_CROSS_FILE_MISMATCH`）；`ReportWriter::verifyArchivedReplay()` 要求存在合法 64 位 SHA-256 摘要（缺失记 `SOURCE_PAYLOAD_HASH_MISSING`）。`ParityComparator::compareRuns()` 按用例和步骤校验动作、断言、参数及关联阈值，规则不等价的用例标记 `NON_COMPARABLE` 并列出变更字段、排除出首次产品回归分歧，同时保留其他契约相同用例的可比性；普通历史对比仍不要求原始安装包留在原路径。
- **无标准 File 菜单应用的适配**：`PROFILE_UTILITY_TOOL` 的 `TC-UTL-002` 前置声明了 `STANDARD_FILE_MENU`（对应带 `&File` 助记菜单栏的常规 Win32 工具及默认回归样本）。对于无标准 File 菜单的真实工具软件（如纯对话框、托盘工具或自定义无菜单栏界面），应在应用级 Profile（`profiles/apps/<app>/...`）中声明适配条件或替换为该应用真实可观测的快捷键/控件交互断言，禁止假设所有工具均具备相同菜单。

---

## 5. 应用级继承模板、领域动作、视觉断言与 M2 运行时探针契约（M1b + M2）

- **应用级 Profile 继承（`extends`）**：`PlanCompiler` 与 `scripts/validate_profiles.py` 递归加载 `profiles/apps/**/*.json`；子模板可通过 `"extends": "<parent_profile_id>"` 继承父模板的 `default_lifecycle`、`thresholds` 与全部用例，按相同 `case_id` 精确覆写目标用例（例如 [profiles/apps/wps/writer.json](../profiles/apps/wps/writer.json) 的 `APP_WPS_WRITER` 继承 `PROFILE_OFFICE` 并细化 WPS `TC-OFF-001` 与 `ready_timeout_ms`），且自动分类时给予子模板 `+15` 特异度加分。
- **37 个已实现注册动作（共 38 个契约动作，仅 M3 `vm_restore_snapshot` 预留 `implemented: false`）**：
  - **文档回读（B01 / B04）**：`type_text`、`type_unique_token`、`save_document_to_task_dir`、`close_and_reopen_document`、`assert_document_contains_token`（支持 OOXML `.docx`/`.xlsx`/`.pptx`、ODF、RTF、UTF-16/UTF-8 文本与可选 UI 剪贴板回读）、`export_secondary_format`、`assert_file_nonempty`（校验 `%PDF-` / ZIP `PK\x03\x04` 魔数与最小字节数）。
  - **本地 Mock 网络与端口观测**：`start_mock_http_server`、`assert_mock_http_hit`、`trigger_mock_download`、`assert_download_sha256`、`scan_task_listening_ports`（基于任务 PID `/proc/<pid>/fd` + `/proc/net/{tcp,tcp6,unix}`）。
  - **多生命周期策略（`LifecycleStrategy`）**：统一支持 `GUI`、`TRAY`、`SERVICE`、`CLI` 四类应用就绪、响应与优雅退出适配（服务类自动将基线能力收敛至 `process_monitor` 而非 X11 窗口句柄）。
  - **视觉基准匹配（B05 / P3）**：`assert_visual_match` 基于 `ImageDiff`（SSIM / diffRatio / pHash Hamming）输出 `_diff.png` 三联差异热力图；参考图缺失时按可选 `SKIP` / 必测 `BLOCKED`（`REFERENCE_IMAGE_MISSING`）处理。
  - **HIGH 强度限时压测与运行时探索（M2）**：`stress_hotkey_burst` 与 `stress_approved_controls` 严格禁止在 `LOW` 模式执行，受 `stress_profile`（`rate_hz` / `duration_ms` / `cooldown_observe_ms` / `min_load_ratio` / `stop_on_focus_loss`）与 `PrivacyGuard` 实时约束；零派发负载（`STRESS_ZERO_LOAD`）或低于最低负载门槛（`STRESS_LOAD_INSUFFICIENT`）绝不判通过；动态探索生成的 `TC-AI-EXP-*` 用例分配严格递增唯一 ID 并独立统计不污染固定覆盖率分母，序列化补齐 `steps[].id/action` 确保 `--export-dynamic-profile` 可在关闭 AI 的 `LOW` 模式下重新编译执行。
  - **产品需求规格与元数据隔离（第四轮 Phase 2）**：`profiles/apps/<app>/<entry>/requirements.json` 记录产品版本、文档指纹、验证依据与审核状态，支持在用例上声明可选 `requirement_ids` 字段建立追溯关联；`PlanCompiler` 与 `scripts/validate_profiles.py` 自动将 `requirements.json`、`regression_manifest.json`、`stress_recipe.json`、`stress_result.json`、`wine_tests.json` 排除出 Profile 自动发现。
  - **独立固定压力回放模式（第四轮 Phase 3 / 第五轮 R1–R5 加固）**：保留 `LOW` 禁止压测、`HIGH` 强制 AI 的标准模板规则；`replay_bundle/stress_recipe.json` 初始状态为 `candidate_stress_recipe`，经 `approve-baseline` 校验通过后晋升为 `approved_fixed_recipe` 并冻结 canonical `recipe_sha256`、`allow_offline_replay`、应用/入口绑定及全部语义目标列表（`target_descriptors`：`name`/`role`/`class_name`）。`FixedStressReplay`（`wineverity-cli replay-stress`）离线回放时按单调时钟 `StressPacer` 限速限次、逐一唯一重定位全部语义目标并保持与源运行完全一致的规则契约，严禁新增 AI 动作。
