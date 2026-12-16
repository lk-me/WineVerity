# WineVerity 框架改进与验收建议（M1c）

| 项目 | 说明 |
| --- | --- |
| 评审基线 | 2026-12-16，Git 提交 `8d6f55d`，Profile v0.2 |
| 用途 | 交给 Gemini 分批实现，供开发者逐项验收。本文中的 M1c 是建议新增的阶段 |
| 本轮目标 | 让每个 `PASS` 都能追溯到实际执行的动作、有效断言和证据。提前结束、取消、报告写入失败时，结果仍可信 |
| 约束 | 保留 C++17、Qt 5.11–5.15、CMake、QtTest、现有 CLI 和 Qt 工作台。遵循 [总体设计](ARCHITECTURE.md) 第 4、7、9 节和 [用例契约](PROFILE_SPEC.md) |

## 1. 给 Gemini 的执行指令

> 先读本文和上表两份契约，检查当前分支与工作区。以当前代码为准，已修复的条目用测试证明，保留其他人的修改。第一次只实施第 3 节 G1–G3，按编号分别补失败测试、修复、复测。允许为此提取小接口，保持主流程可运行。不要顺带重写 GUI、接入 AI、扩大应用范围或推送远端。
>
> 每批结束按第 6 节提交变更清单、验证命令、实际结果和未验证项。禁止用删除必测项、降低断言强度、强制写入通过、缩小统计分母等方式让测试变绿。若已有验收依赖错误行为，同步补齐样本和反例，说明修改依据。后续再按第 4、5 节逐步推进。

**优先验收一个场景。** 驱动拒绝发送 `Alt+F` 时，`TC-UTL-002` 必须指出具体失败步骤，不能显示通过。驱动正常时，报告应能证明菜单确实打开、随后关闭。用这条路径检验计划、驱动、执行器、统计和报告之间的衔接。

## 2. 评审记录与复现依据

该提交在 Qt 5.15.15、GCC 14.2 下完成过独立 Debug 构建，已有 CTest 5/5 通过，模板检查覆盖 7 个模板、30 条用例。下列补充验证发现了原测试没有覆盖的情况。临时验证程序未入库，需将反例补进正式测试。本次评审未重跑完整 Wine 端到端验收。

| 编号 | 已复现的现象 | 复现入口与方法 |
| --- | --- | --- |
| G1 | 只尝试了 Escape，驱动还返回了失败，`TC-UTL-002` 仍为 `PASS` | 扩展 [B02 模拟驱动](../tests/unit/test_parity_and_compare.cpp#L19)，声明键盘及响应能力，窗口不支持 Ping，提供非空白画面和存活进程，记录每次发键并返回 false，执行工具类 LOW 计划 |
| G2 | 10 条适用必测项只完成 1 条，任务虽为 `INCOMPLETE`，覆盖率却是 `1/1` | 在 [聚合测试](../tests/unit/test_plan_and_report.cpp#L124) 中填入 10 个不同 ID 的 `run.plan.cases`，只写入第一条通过结果，置 `run_status=BLOCKED` |
| G3 | `published=false`、`run_status=ERROR` 与 `verdict=PASS` 同时出现 | 让原本可通过的模拟任务把报告根目录指向临时目录内一个已存在的普通文件，检查 [运行结果](../src/core/engine/test_runner.cpp#L158) |
| G4 | 首次导入成功，预览 9 条、启动条件校验成功，开始按钮仍禁用 | 用 [离屏 GUI 测试](../tests/gui/test_gui_workbench.cpp#L81) 新建窗口，直接分析默认样本包，检查按钮，期间不切换其他选项 |
| G5 | 缩短采样后，内存趋势为 `insufficient_samples`，窗口未声明 Ping，两项仍显示通过 | 在模拟运行中设置 `steadySampleMsOverride=1`，分别核对 BASE-04、BASE-05 的原始指标与断言。此试验不代表默认时长下的实测结果 |
| G6 | 关闭 XCB 后 CMake 生成失败，默认安装目录缺少模板 | 按第 6 节单独配置无 XCB 构建，检查 `PkgConfig::XCB_DEPS` 依赖，再检查临时安装目录 |

## 3. 第一批 · 先修正测试结论

### G1　动作真正执行，断言验证业务结果

**定位。** [工具类模板](../profiles/utility_tool.json#L33) 声明 `Alt+F`、`Escape` 和响应检查。[执行分支](../src/core/engine/test_runner.cpp#L739) 只处理单键 Escape、Return，未检查激活和发键返回值。窗口不支持 Ping 时，仅凭进程存活就可能通过。[计划编译](../src/core/plan/plan_compiler.cpp#L295) 还允许按 `assert_` 前缀识别断言。

1. 建立统一的 `ActionRegistry`，记录动作名、参数类型与范围、所需能力、是否属于断言、实现状态。让 C++ 计划校验逻辑与 [Python 校验器](../scripts/validate_profiles.py) 共用动作清单或运行同一组契约测试。未知动作、伪造的 `assert_xxx`、空组合键、重复步骤 ID 均在启动前拒绝，指出 `case_id`、`step_id`、字段路径。已登记但当前后端未实现的动作允许模板载入，执行前明确标记受阻或跳过。
2. 在 [显示驱动接口](../src/drivers/display/display_driver.h#L52) 增加组合键操作或按下、释放接口。确认目标和焦点，按顺序发送并逐次检查结果，取消、失焦或失败时释放本次按下的修饰键。后端无法执行时终止依赖步骤。
3. 在原用例内插入可观测的后置条件，按“打开前菜单关闭 → Alt+F → 等待菜单出现 → Escape → 等待菜单消失 → 验证响应”执行。明确目标窗口、判据和超时。若允许用界面状态变化证明响应，需在模板和能力校验中显式声明该替代路径，避免 `requires` 仍硬性要求 `window_ping`。若模板仍承诺控件枚举，补充相应断言或将名称调整到实际验证范围。
4. 每一步记录 `case_id`、`step_id`、动作、耗时、结果、原因、期望与实际值、证据引用。按真实执行的断言累加计数，移除[从用例状态推算断言数](../src/core/engine/test_runner.cpp#L324)的做法。没有有效断言、前置动作未执行、必需证据缺失均不得通过。

| 测试条件 | 预期结果 |
| --- | --- |
| 菜单确实打开、关闭，响应有证据 | `PASS`，事件按步骤排序，核对按键及修饰键释放顺序 |
| 驱动拒绝发键、无法激活窗口，或缺少有效探针 | 必测 `BLOCKED`、可选 `SKIP`，记录失败步骤及具体原因，不生成应用缺陷 |
| 目标与焦点正确、输入成功且观测有效，菜单未按预期出现或关闭 | `FAIL`，保留超时前后的证据与失败断言 |
| 发送中取消或失焦 | 停止后续输入，释放已按下的键，保留取消或失焦原因 |

**同步修正测试样本。** [默认 Win32 样本](../tests/fixtures/win32_gui/fixture_app.c#L141) 缺少 File 菜单。补上带助记键的可观测菜单及故障模式，让 [A01、A02](../tests/acceptance/run_m1a_acceptance.py#L91) 继续验证正常路径整单通过。为无菜单支持的真实应用声明适配条件或替代交互，不要假设所有工具都有相同菜单。

### G2　从冻结计划计算覆盖率

[当前聚合器](../src/core/report/result_aggregator.cpp#L219) 只遍历已生成的结果。[入口构建失败](../src/core/engine/test_runner.cpp#L377)或用户取消时，后面的用例可能根本没有结果行。

- 计划确认后冻结 ID、适用性、来源、分类、等级和必测属性。收尾时按 `case_id` 对齐结果，补齐所有缺失行。启动受阻或上游失败时，未完成的必测项记 `BLOCKED`，可选项记 `SKIP`。取消后未执行项按契约记 `SKIP / CANCELLED`。仅平台或生命周期确实不适用时记 `N/A`。
- 固定计划包含已确认的人工与 AI 规划项。运行时新增项单独统计。重试保留各次事件，每个 ID 只计一次，保留已确认的失败。分母为零显示 `N/A`。编译失败未形成计划时不生成虚假覆盖率。
- 同步修正 A07 测试数据，显式构造计划，保留原有 8/10 示例。增加下表反例，同时核对总数、分类、P0–P3 分组以及报告和 GUI 显示。

| 场景 | 执行通过率 | 固定覆盖率 | 任务结论 |
| --- | --- | --- | --- |
| 10 条适用必测，1 条通过后受阻 | 1/1（100%） | 1/10（10%） | `INCOMPLETE` |
| 10 条适用，8 通过、1 可选跳过、1 必测受阻 | 8/8（100%） | 8/10（80%） | `INCOMPLETE` |
| 10 条适用，9 通过、1 可选跳过，无其他异常 | 9/9（100%） | 9/10（90%） | `CONDITIONAL_PASS` |
| 10 条适用，9 通过、1 条 P3 有效断言失败 | 9/10（90%） | 10/10（100%） | `FAIL` |
| 计划已冻结，10 条适用，首条执行前取消 | `N/A` | 0/10（0%） | `INCOMPLETE` |

### G3　报告写入失败时统一收尾

[运行器](../src/core/engine/test_runner.cpp#L122) 需处理建目录和事件追加的失败。现有汇总早于最终发布，[报告写入器](../src/core/report/report_writer.cpp#L342) 可能先写出 `result.json` 再写 Markdown。[CLI 退出码](../src/cli/main.cpp#L250) 和 [GUI 完成通知](../src/gui/main_window.cpp#L609) 都要检查发布结果。

1. 启动前检查输出目录，失败时停止启动。执行中遇到必需事件、证据或报告写入失败，记录具体文件和错误，仍执行资源回收。用统一收尾函数覆盖正常、受阻、取消和异常路径。
2. 在同一文件系统暂存完整报告，校验后再发布目录或写完成标记。发布失败时返回 `published=false`、`publishError` 和 `run_status=ERROR`，重新确定最终结论。已有真实应用失败保留 `FAIL`，其余为 `INCOMPLETE`。避免留下能被当作已完成报告读取的旧 `PASS`。
3. 增加目录创建、事件追加、最后一个文件写入失败三种测试。后两种可用注入的写入器稳定复现。验证 CLI 非零退出且 JSON 与内存结果一致，GUI 提示失败原因和实际可用路径，不显示“已保存”。单测另覆盖“应用已失败且发布失败”，框架错误不增加应用缺陷数。

## 4. 第二批 · 收紧工作台、遥测和构建行为

### G4　工作台状态与取消

- [分析成功路径](../src/gui/main_window.cpp#L367)、入口切换、强度和模板变化、启动、结束共用一个 `canStart` 判定。当前输入与已分析对象一致、选择有效、计划编译成功且任务空闲时才启用开始。修改输入先使旧预览失效。运行期间冻结计划相关控件。
- [语言切换](../src/gui/main_window.cpp#L336)仅刷新展示文本，保留勾选项、筛选、进度与结果。筛选不能改变分母。若计划增加用例，更新 [GUI 测试](../tests/gui/test_gui_workbench.cpp#L81)中写死的 9 条、P0 四条、P3 一条，改用独立预期清单核对。
- 在等待窗口、执行步骤、采样、退出阶段检查取消。关闭窗口时先请求取消，再等待收尾。补齐 [A06](../tests/acceptance/run_m1a_acceptance.py#L223) 的同包两次运行场景。中途取消其中一次并重复触发清理，检查进程、显示和工作目录按策略释放，另一任务和已有用户会话不受影响。串行实现还要验证排队状态。

### G5　让遥测和 P3 结论有证据可查

- **内存与 CPU。** [基线阈值](../profiles/baseline_l0.json#L8) 要求预热 5 秒、至少 10 个样本、空闲 CPU 连续 15 秒超过 90% 才告警。当前步骤分别只采 6 秒和 5 秒，[运行器](../src/core/engine/test_runner.cpp#L634)还有独立时长。统一从计划读取，分别校验预热后样本数和连续观测时长。调整默认采样窗口，预检拒绝无法满足阈值的配置。用可控时钟测试瞬时尖峰、阈值前后、样本不足和中途取消。
- **区分观测与断言。** BASE-04 单独报告“未观测到 OOM”和“趋势样本不足”。若趋势是必测结论，证据不足须受阻。BASE-05 缺 Ping 时使用已声明的替代探针，无有效探针时不能声称响应正常。持续高负载告警与有证据的无响应失败分别记录。
- **显示问题。** [TC-UTL-003](../profiles/utility_tool.json#L51) 和 [TC-OFF-004](../profiles/office.json#L73) 仅检查非空白，无法验证间距或图例位置。指定独立参考图、目标区域、DPI、容差，输出实测偏移及差异图。给正常样本配齐可重复的目标与基准。可选项缺参考图记 `SKIP`，超差记 `FAIL`。将 [B02 色块样本与 B05 算法测试](../tests/unit/test_parity_and_compare.cpp#L95) 延伸到执行器和报告，验证正常、超差和缺参考三条路径。

**等级沿用项目约定。** P0 严重阻塞，P1 影响使用，P2 非常用功能问题，P3 图表等显示问题。`severity`、`required`、`intensity` 分别表示影响、是否必测、测试强度。G1–G6 只用于跟踪开发工作。图例错位若同时遮挡常用按钮，保留 P3 显示和 P1 操作两条失败，确认同源后只计一个 P1 缺陷。

### G6　构建开关和安装包

- 对齐 [顶层选项](../CMakeLists.txt#L22)、[驱动依赖](../src/drivers/CMakeLists.txt#L13)、[CLI](../src/cli/main.cpp#L215) 和 [GUI](../src/gui/main_window.cpp#L583) 的驱动创建逻辑。关闭 XCB 和 GUI 后应能构建 CLI，`probe-host`、`analyze`、`compare` 可用。依赖显示的任务明确返回能力缺失。
- 安装内置模板至 `share/wineverity/profiles`，同步检查翻译资源。将安装目录放到不含源码的环境验证 CLI 和 GUI 能加载模板，防止开发机的源码回退路径掩盖漏装。

## 5. 后续框架演进顺序

先用 G1–G6 固定可观察行为。之后保留 `TestRunner::run` 作为统一入口，每次只迁出一项职责，先用模拟驱动验证，再用同一 Wine 样本回归。下列名称是建议接口。

| 顺序 | 建议模块 | 职责与验收边界 |
| --- | --- | --- |
| 1 | `StepExecutor`、`ActionRegistry` | 执行单步骤、校验参数与能力、返回真实结果和证据。GUI、CLI、回放和未来 AI 复用同一路径 |
| 2 | `CaseExecutor` | 处理依赖、前置条件、超时与重试。上游失败保留根因，下游受阻不重复报缺陷 |
| 3 | `RunSession`、`RunFinalizer` | 每个 `run_id` 独立持有冻结计划、资源、取消状态、事件及证据索引。统一清理、汇总与发布，只收尾一次 |
| 4 | `LifecycleStrategy` | 从[计划生命周期](../src/core/plan/plan_compiler.cpp#L544)选择就绪和退出条件，替换[统一等窗口](../src/core/engine/test_runner.cpp#L445)的逻辑。GUI 等可交互窗口，托盘应用验证驻留与唤起，服务验证握手，CLI 校验输出和退出码。未支持的生命周期明确受阻 |
| 5 | `PreparedPackage` | 合并[导入分析](../src/core/analyzer/package_analyzer.cpp#L432)、[任务分析](../src/core/engine/test_runner.cpp#L173)与[沙箱解包](../src/core/sandbox/l1_sandbox.cpp#L207)的重复工作。以内容摘要标识只读产物，文件变化后失效，每轮使用独立可写目录 |

**应用扩展。** 按“L0 通用基线 → 类别模板 → 应用及入口模板 → 运行时探索”组织。先在 `profiles/apps/wps/writer.json` 试点，明确继承的用例与入口专属断言，合并后再次检查 ID、依赖和能力。第一条实测按 B01 新建文档、输入本轮唯一中文标记、另存、关闭、重开、回读并核对。文件存在或截图变化不能代替回读。通过后再拆分表格、演示等入口。

**回归对比。** [回放记录](../src/core/report/report_writer.cpp#L292)分开保存计划与实际步骤。每步保留执行序号、断言 ID、参数摘要和证据引用。[比较器](../src/core/parity/parity_comparator.cpp#L117)先校验应用载荷、入口映射、测试样本和用例版本，再按相同步骤与断言对齐。两边都失败时核对失败原因，避免不同故障被归为同一问题。图像按步骤和区域配对。统一 `NOT_COMPARABLE`，兼容读取历史 `NON_COMPARABLE`。

先比较同架构的两套 Wine 构建，再改变宿主架构或转译器，最后接入 Windows 基线。每轮注明允许变化的环境条件，分别列出新增失败、已修复、持续失败、持续通过和不可比项。缺失断言或证据时说明原因。M2 的 AI 规划与 Win32 探针、M3 的 Windows 回放留到基础执行和证据链稳定后推进。

## 6. 验证命令与交付要求

在仓库根目录运行。以下是实施后的验收命令，环境依赖见 [README](../README.md)。每批至少执行模板校验、完整构建和 CTest，涉及运行链路时加跑 Wine 验收。

```bash
set -e
python3 -B scripts/validate_profiles.py
cmake -S . -B build/m1c -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON \
  -DWINEVERITY_BUILD_GUI=ON -DWINEVERITY_ENABLE_XCB=ON
cmake --build build/m1c --parallel 4
QT_QPA_PLATFORM=offscreen ctest --test-dir build/m1c --output-on-failure
```

[Wine 验收脚本](../tests/acceptance/run_m1a_acceptance.py#L14) 固定读取 `build/m1a` 的 CLI 和 `build/fixtures` 的 x86 样本。修改后显式重建二者，确认日志显示本次生成了 x86 文件。仅构建 `build/m1c` 会有误用旧程序的风险。

```bash
set -e
command -v i686-w64-mingw32-gcc
command -v i686-w64-mingw32-windres
./tests/fixtures/win32_gui/build_fixtures.sh build/fixtures
cmake -S . -B build/m1a -DBUILD_TESTING=ON \
  -DWINEVERITY_BUILD_GUI=OFF -DWINEVERITY_ENABLE_XCB=ON
cmake --build build/m1a --parallel 4
python3 -B tests/acceptance/run_m1a_acceptance.py
```

G6 修复后追加以下验证。安装检查使用新目录，避免上一次安装残留的模板影响结果。

```bash
set -e
cmake -S . -B build/m1c-no-xcb -DBUILD_TESTING=OFF \
  -DWINEVERITY_BUILD_GUI=OFF -DWINEVERITY_ENABLE_XCB=OFF
cmake --build build/m1c-no-xcb --parallel 4
build/m1c-no-xcb/src/cli/wineverity-cli probe-host
stage="$(mktemp -d)"
cmake --install build/m1c --prefix "$stage"
test -f "$stage/share/wineverity/profiles/baseline_l0.json"
printf '安装验证目录 %s\n' "$stage"
```

**每批交付清单**

- [ ] 列出完成的 G 编号、修改文件、接口兼容性和未完成项。若改变模板、报告字段或使用方式，同步更新对应契约与说明。
- [ ] 给出新增测试名、修复前现象、修复后实际结果。附构建与测试命令、通过和失败数量。未执行项标明环境原因，单独列出模拟验证与真实 Wine 结果。
- [ ] 第一批附三份可复核的结果摘录，分别展示发键失败的步骤事件、提前结束时的 `1/10` 覆盖率、报告发布失败时的 CLI 状态与 GUI 提示。发布失败没有报告文件时保留控制台或测试输出。
- [ ] 汇总 `git diff --stat`，检查新增文件和无关修改。保留本地变更供审阅，不提交构建产物、测试报告或用户样本。
