# WineVerity v0.1 开发前评审（归档）

> **合入状态**　评审建议已合入 [v0.2 开发文档](ARCHITECTURE.md)。下文保留 v0.1 的问题描述和原始建议，章节链接指向当前修订内容。历史评审中的 P0、P1、P2 表示建议处理顺序。开发与验收统一采用[用例严重程度 P0–P3](ARCHITECTURE.md#case-severity)和[最新验收清单](ARCHITECTURE.md#acceptance)。

2026-12-16 · 评审对象为 [README](../README.md) 和 [架构方案](ARCHITECTURE.md)。下文为建议稿，保留 Qt5、C++17、离线基础测试与跨架构对比的目标。依据为方案、同工作区的 ExeHarbor 源码、WPS 启动脚本和已有复测记录，未执行安装或实机测试。

**建议先跑通一个能识别失败的真实任务。** 用一个 ExeHarbor 包，从原始桌面入口启动，完成一次可验证的操作，区分应用失败和环境受阻，保存证据后清理。用同一包故意制造一次失败，确认报告能指出失败步骤。再把这条路径接到 Qt 界面和更多应用分类上。

## 一、开发前先定的四项规则（P0）

| 关联章节 | 按现稿实现可能出现的结果 | 建议先确定 |
| --- | --- | --- |
| [§4.1 输入](ARCHITECTURE.md#41-输入解析与启动路径探测以-desktop-为核心的通用追踪规范)、[§4.2 沙箱](ARCHITECTURE.md#42-双运行模式前台可视化--后台隐藏与沙箱隔离) | 默认包首次启动写目录失败，绕开包装器后又显示通过 | 验收入口、启动参数、只读和可写目录 |
| [§4.3 基线](ARCHITECTURE.md#43-统一测试基线要素框架l0-universal-baseline)、[§4.4 分类](ARCHITECTURE.md#profiles) | 服务没有主窗口被判超时，托盘驻留被判残留 | 每种应用的就绪、退出条件和驱动能力 |
| [§4.5 用例](ARCHITECTURE.md#case-severity)、[§7.2 报告](ARCHITECTURE.md#72-结果与统计契约) | 弹窗改变像素也能通过，必测项受阻仍可能报全绿 | 步骤的目标和断言，统一的结果计算规则 |
| [§6 结束流程](ARCHITECTURE.md#6-端到端业务全链路走查wps-wine-deb-高强度后台测试示例)、[§7.1 留存](ARCHITECTURE.md#report-contract) | 强制回收掩盖退出失败，清理后找不到复测证据 | 任务归属、取证顺序、清理状态和持久化格式 |

### 1. 先定义这次到底测了哪个入口

建议把“包可解开”“原包装入口能启动”“应用功能通过”“安装流程通过”分开记录。L1 的 `dpkg-deb -x` 只提取文件树，不能证明依赖安装、维护脚本和系统注册成功。L1 报告注明“解包后运行”，安装流程标为未验证。若依赖安装时才生成的文件，返回 `BLOCKED / INSTALL_REQUIRED`，保留缺失项和依据。[Debian 的 dpkg-deb 说明](https://manpages.debian.org/bookworm/dpkg/dpkg-deb.1.en.html)

- **静态解析返回候选项。** `AppManifest` 记录包摘要、各 `entry_id`、原始 `Exec`、软链、包装器、PE 与 Wine 的来源及未解字段。解析时不执行脚本。包内绝对软链以解包根目录为起点，遇到越界、环路或歧义就停止并给出原因。多入口包按入口分别出结果。
- **执行前确定唯一方案。** `LaunchPlan` 固定 `entry_id`、程序、参数数组、工作目录、环境覆盖、模板、运行时和写目录。保留 `%F` 等字段供带文件启动时展开，中文、空格路径按独立参数传递。`Terminal` 只表示是否需要终端。暂不支持的 D-Bus 激活或动态脚本要求显式方案，避免静默选错入口。参见 [Exec 规范](https://specifications.freedesktop.org/desktop-entry/latest/exec-variables.html) 和 [桌面项字段定义](https://specifications.freedesktop.org/desktop-entry/latest/recognized-keys.html)。
- **原入口失败要保留。** 直接调用 `wine target.exe` 可以作为关联的诊断任务，不覆盖原入口结果。裸 `.exe` 或指定启动方案直接构建启动计划，无须先找 `.desktop`。例如本地 [WPS 脚本](../../wps-wine11.16-test/start-wps.sh#L146) 通过子命令选择 `wps/et/wpp`，还会[转换文件路径](../../wps-wine11.16-test/start-wps.sh#L189)。只取最后的 `exec` 会丢失入口语义。

**ExeHarbor 首次启动的具体约束。** [默认根目录](../../exe自安装Wine容器/src/installation_engine/packager.h#L42) 和 [释放路径生成逻辑](../../exe自安装Wine容器/src/installation_engine/packager.cpp#L584) 表明，默认 `USER_DATA` 在 `<APP_ROOT>/containers/<CKEY>` 下。[包装器](../../exe自安装Wine容器/src/installation_engine/packager.cpp#L1147) 会先创建同级临时目录，再重命名，最后自行设置 `WINEPREFIX`。方案虽要求重定向，尚未明确挂载粒度。只改外部环境变量或只给最终的 Prefix 目录写权限都可能失败。

| 包布局 | 建议的 L1 行为 |
| --- | --- |
| 默认或自定义绝对根目录 | 在隔离环境中还原包内 `/usr/bin/<bin>` 及其目标。只读提供程序、模板和内嵌 Wine，把整个 `<APP_ROOT>/containers` 映射到本次任务的可写目录，交给原包装器初始化 |
| HOME 或 XDG 布局 | 独立设置 `HOME` 和 `XDG_DATA_HOME`，同时隔离配置、缓存、运行目录。校验实际 Prefix 落在任务范围内 |
| 依赖安装脚本或无隔离能力 | 明确受阻，不自动转宿主机安装。L3 从常规回归路径移出。[该打包器的 purge 分支](../../exe自安装Wine容器/src/installation_engine/packager.cpp#L1300) 在非 HOME 布局下会删除整个容器目录，无法保证恢复安装前状态 |

### 2. 保留统一 L0 编号，按生命周期选择判据

[BASE-02、05、06](ARCHITECTURE.md#43-统一测试基线要素框架l0-universal-baseline) 依赖可见主窗口、响应探针和关窗退出。[M2 才引入 Win32 探针](ARCHITECTURE.md#milestones)，[纯 VNC](ARCHITECTURE.md#47-跨平台对比验证引擎wine-vs-windows-vm--vnc) 也没有进程遥测。建议将 `lifecycle` 与办公、IM 等业务分类拆开，同一办公套件可以包含 GUI 入口和后台服务。

| 生命周期 | BASE-02 就绪证据 | BASE-06 正常结束 |
| --- | --- | --- |
| GUI | 匹配本任务目标窗口，且约定的首屏标志出现。分别计首次映射和可操作耗时 | 执行选定的正常退出动作，业务进程和声明应退出的子进程在期限内退出 |
| 托盘 | 主窗口或托盘入口可操作 | 关窗后验证预期驻留，再执行“退出”并检查残留 |
| 服务 | 指定服务状态及一次预期的 IPC 或健康检查响应 | 按声明停止，检查进程与服务端点 |
| 命令行 | 按预期结束，结合输出内容或产物验证 | 校验退出状态和残留，窗口检查标为不适用 |

驱动声明 `capabilities`，用例声明 `requires`、适用平台与允许的替代观测。缺必需能力记 `BLOCKED`，可选项未测记 `SKIP`，不适用记 `N/A`。没有采到的值用 `null` 和原因表示。宿主 CPU、转译器、实际 Wine 构建、可运行的 PE 机器类型和探针位宽分别记录，避免依据宿主架构推断整个环境。

**性能信号分开判。** 先确认目标窗口支持 [EWMH 的窗口响应协议](https://specifications.freedesktop.org/wm/latest/ar01s06.html)。协议缺失不能判卡死，CPU 高但仍响应只报高负载。内存按预热、稳态、重复相同操作、回落分段，配置采样间隔、最少样本、统计量及单位。样本不足标明未评估，持续增长先报疑似，崩溃另附退出事件与日志。把“单条日志命中”和“业务进程异常终止”分开。

### 3. 用例明确“做什么、凭什么算通过”

[第 4.5 节的 JSON](ARCHITECTURE.md#case-severity) 是用例实例，尚不能用于校验。示例中 `locate` 没有绑定结果，`click` 依赖隐含焦点，像素变化 2% 可能来自无关弹窗。建议用一份版本化规范校验 YAML 和 JSON，解析成同一种 `TestPlan`。以下为建议的步骤片段，动作名仅供讨论。

```json
{
  "schema_version": 1,
  "case_id": "WPS-INSERT-01",
  "required": true,
  "requires": ["window_match", "visual_match", "pointer"],
  "steps": [
    {"id": "s1", "action": "locate", "window": "writer", "needle": "insert_tab", "bind": "tab", "timeout_ms": 5000},
    {"id": "s2", "action": "click", "target_ref": "tab"},
    {"id": "s3", "action": "assert_visible", "window": "writer", "needle": "insert_toolbar", "timeout_ms": 5000}
  ]
}
```

- 校验时检查动作白名单、参数类型、引用顺序、资源存在性和时间上限。错误精确到 `case_id / step_id / 字段`。运行前确保文档已打开、当前处于“开始”页签。动作前复核窗口、焦点、目标有效性，失效就重新定位，未知弹窗暂停。
- 执行后保留期望值、观测值、时间、原因码和证据引用。WPS 保存用例用本次生成的唯一文本验证另存后重开，避免旧文件、光标闪烁或仅出现保存框造成误判。
- 固定计划与运行时新增用例分别统计，新增项记录来源和父步骤。AI、人工编写、缓存回放共用校验逻辑。`LOW` 下不能执行 [示例中的 20 次连击](ARCHITECTURE.md#case-severity)，即使用例已沉淀。

**结果只计算一次。** 将 `result.json` 作为 Qt、Markdown、CLI 的共同数据源。建议沿用原有三种结论并补上 `INCOMPLETE`，将执行状态和清理状态单列。以下按优先顺序匹配。

| 任务结论 | 判据 |
| --- | --- |
| `FAIL` | 至少一项有效断言失败或确认应用崩溃。保留其余缺测、取消和清理信息 |
| `INCOMPLETE` | 没有已知失败，但有必测项未得出结论、任务取消、框架错误、必需证据缺失、清理异常或完全无有效断言 |
| `CONDITIONAL_PASS` | 必测项全部通过，仍有适用的可选项未测、探索提前停止或需说明的告警 |
| `PASS` | 所有适用项均通过，必需证据齐全，任务和清理均正常结束 |

计划中每个适用项最终落为 `PASS / FAIL / BLOCKED / SKIP` 之一，取消时未执行项记 `SKIP / CANCELLED`。执行通过率为 `(通过数) / (通过数 + 失败数)`，固定计划覆盖率为 `(固定项通过数 + 固定项失败数) / 固定计划适用项数`，分母为零显示 `N/A`。例如固定计划 10 项，8 项通过、1 项跳过登录、1 项必测受阻，则执行通过率 100%、覆盖率 80%、结论 `INCOMPLETE`。把[报告中写死的僵尸数 0](ARCHITECTURE.md#73-标准-markdown-报告模板)换成实测值或未采到的原因。

### 4. 正常退出和框架清理分开验收

`解析 → 预检 → 准备环境 → 启动 → 等待就绪 → 执行 → 正常退出检查 → 保存证据 → 回收资源 → 发布结果`

1. **按任务隔离。** `run_id` 关联独立的进程范围、Prefix、显示、D-Bus 会话、工作目录和报告目录。将应用、Wine 辅助进程、框架服务分组。不能仅凭包装器 PID 或全机进程名判断归属。后台动态分配显示号，使用独立授权文件、关闭 TCP 监听，去掉[示例中的 `-ac`](ARCHITECTURE.md#42-双运行模式前台可视化--后台隐藏与沙箱隔离)。参考 [Xserver 参数说明](https://manpages.debian.org/bookworm/xserver-common/Xserver.1.en.html)。
2. **正常退出先留证。** 在强制回收前记录业务残留、持续僵尸、退出耗时、最后截图及相关日志。单独记录 Wine 服务的等待策略，[wineserver 可在客户端退出后保留一段时间](https://manpages.debian.org/bookworm/wine/wineserver.1.en.html)。例如应用超出约定 15 秒仍在，`BASE-06=FAIL`，随后回收成功只令 `cleanup_status=OK`。
3. **所有中断路径都要收尾。** 取消、超时、探针失败时停止发输入、释放已按下的键，保存现场并只回收本任务资源。记录资源清单，进程意外中止后可在下次启动核对归属再回收。收尾可重复执行，不能误删其他任务或用户原有 Prefix。
4. **证据在沙箱外持久化。** 运行时按步写 `events.jsonl`，结束时复制并核验允许留存的证据，回收后再写最终 `result.json` 与 `report.md`。写入失败要显式报错，优先停止进程，按保留策略处置未归档的材料。用 `run_id` 避免同包同秒目录重名。

## 二、M1 留好数据，M2 和 M3 再实现的功能（P1）

### AI 与人工接管

[现有探索流程](ARCHITECTURE.md#46-运行时动态探索高频压测与用例反哺沉淀) 从生成用例直接进入队列，[IP-3](ARCHITECTURE.md#51-ai-介入点总览ip-1--ip-6) 允许自动处理协议。建议改为“候选动作 → 本地检查 → 限时执行 → 断言”。只允许操作当前测试窗口、临时数据和已声明的低风险控件。遇到协议确认、发送消息、删除数据或未知弹窗时，暂停自动操作。压测中目标或焦点变化立即停止。将“全控件覆盖”改为报告已发现、允许、实际执行、未执行的数量和原因。

M1 即实现默认跳过登录，依赖登录的必测项记受阻。敏感交互期间暂停截图留存、视觉锚点生成和外发，日志与步骤参数同样过滤。M2 人工接管时暂停引擎输入，恢复后重新识别窗口。高强度启动前缺模型则受阻，运行中预算耗尽记录原因及未完成项。模型的根因建议单列，不改写确定性断言。

### 复测资产与跨平台结论

[复测包清单](ARCHITECTURE.md#47-跨平台对比验证引擎wine-vs-windows-vm--vnc) 与[报告目录](ARCHITECTURE.md#report-contract) 的载荷文件名不一致，后者还缺少 `baseline_metrics.json`。[M3](ARCHITECTURE.md#milestones) 才定序列化格式会让早期记录难以复用。建议 M1 保存以下信息，M3 再实现 Windows 投递和回放。

| 持久化文件 | 用途 |
| --- | --- |
| `result.json`、`events.jsonl` | 格式版本、运行与入口 ID、实际 Wine 和转译器指纹、阶段与步骤、断言结果、证据相对路径、清理状态 |
| `replay_bundle/replay_recipe.json` | 用例版本、前置状态、样本摘要、语义目标、实际动作和预期结果，区分 Linux 专属和跨平台断言 |
| `replay_bundle/payload_locator.json` | 源包与目标 PE 摘要、入口相对路径、载荷类型和可用状态。区分安装器、已验证可移植程序、需预装和缺失。缺源时要求补齐并核对摘要 |
| `replay_bundle/baseline_metrics.json` | 步骤与采样区间、关键帧的对应关系，引用 `assets/telemetry.csv`，缺测值不填 0 |

**先判可比性，再描述差异。** 两端核对应用构建、用例版本、样本、前置状态、实际到达的步骤和断言。视觉比较还要核实分辨率、DPI、字体和动态区域。缺少必要条件的维度标记 `NOT_COMPARABLE`。把[矩阵中的“明确 Wine 兼容性缺陷”](ARCHITECTURE.md#47-跨平台对比验证引擎wine-vs-windows-vm--vnc)改为“Wine 侧单边失败，待归因”。双端失败也要对齐首个失败步骤。建议先支持同一应用在两套 Wine 环境的本地结果对比，再做 VM 编排。

本地已有两个可用反例。[TI-SmartView 复测](../../loongarch-wine-kit/test-results/20261208-installer-corpus/README.md#L120) 中，x86 Wine 10.0 与 11.16 对同一异常的处理不同，统一到 11.16 后 x86 和龙芯均回滚。[Nvtop 样本](../../loongarch-wine-kit/test-results/20261208-installer-corpus/README.md#L42) 安装成功，实际负载是目标环境不支持的 x64 程序。这两例分别说明为什么要记录实际运行时和目标 PE。它们是已有安装测试记录，M1 无需为此增加 MSI 安装模块。

## 三、建议的开发顺序与验收

建议把[原 M1](ARCHITECTURE.md#milestones)分成两次交付，保留原路线图的后续目标。

- **M1a，先验收后台执行。** Qt Core 执行器提供最小 `analyze / run` 命令，低强度、无 AI、L1、Xvfb、一个 ExeHarbor GUI 包。先让正常、失败、受阻和取消均能复现并输出一致结果。完整 CI 集成仍可留到 M4。
- **M1b，再接真实应用和界面。** 加入 WPS 本地文档用例、一个 Deepin 或 Spark 实包、Qt 树表和 Xephyr。用 x86_64 与一个实际目标转译环境复测相同样本。其余应用分类按驱动能力逐个开放，明确未验证组合。

**第一条自动回归可以直接用本地样例设计。** 把 [program.c 默认变体](../../exe自安装Wine容器/tests/fixtures/p0/program.c#L69) 打成 ExeHarbor 包。通过桌面入口启动，核对 `C:\ExeHarbor P0 launches.txt` 比启动前多一行 `started`，再确认标题为 `ExeHarbor P0 Windows fixture` 的窗口出现，按回车并检查退出。在同一任务的同一 Prefix 内重启，检查记录再多一行。分别记下首次模板释放、首次就绪和再次就绪耗时。更换为延迟超过就绪期限的变体后，同一测试应在等待就绪阶段失败。环境预检失败则应在启动前受阻。

| 编号 | 输入或故障条件 | 可验收的预期结果 |
| --- | --- | --- |
| A01 | 同一模板打成默认、自定义绝对路径、HOME 三种包 | 首次启动均使用包内入口，模板未改，写入仅在任务目录，二次启动复用本任务数据 |
| A02 | 多桌面入口，`%F` 带两个含空格的中文文件名 | 入口分开报告，两个参数边界正确。原入口坏、直启成功时保留原失败 |
| A03 | 未解析的脚本分支、包内软链环、隔离工具缺失 | 分别说明需指定方案、入口无效、环境受阻，不执行猜测的命令或切到宿主安装 |
| A04 | 正常窗口、延迟出现、闪屏后退出、只有白屏 | 只有满足目标就绪条件的窗口通过。延迟按超时设置判定，白屏不算业务可用 |
| A05 | 包装器先退，子进程仍运行。另一组应用拒绝正常退出 | 前者持续跟踪业务进程，后者记录退出失败和清理结果，报告保留回收前残留数 |
| A06 | 同包两次启动，取消其中一次，重复触发清理 | 另一任务与已有用户会话不受影响，报告目录互不覆盖。暂不支持并发时明确排队 |
| A07 | 8 通过、1 跳过、1 必测受阻，再测全跳过 | 首轮显示 100% 通过率、80% 覆盖率及未完成。全跳过通过率为 `N/A`，不能通过 |
| A08 | 清理后重开报告，再移走源包 | 报告与证据仍能打开。依赖原包的复测提示缺源，补入不同版本时拒绝当作同一载荷 |
| B01 | WPS 新建、输入唯一中文文本、另存、关闭、重开 | 校验新文件和重开后的文本，只有文件存在或截图变化不能通过 |
| B02 | 同一记录交给仅支持画面和输入的模拟驱动 | 能执行可支持的画面断言，缺失的必需进程观测受阻，不能生成零内存或性能对比结论 |

**优先复用的本地材料。** [PE 与注册表解析接口](../../exe自安装Wine容器/src/installation_engine/packager.h#L32)可用于核对字段和结果。[私有桌面会话脚本](../../exe自安装Wine容器/tests/run-desktop-session.sh#L29)可参考任务隔离和显示号分配。[小型 Win32 测试程序](../../exe自安装Wine容器/tests/fixtures/p0/program.c#L69)已有启动记录、延迟启动、白屏、登录与向导变体，[探针测试](../../exe自安装Wine容器/tests/probes_p0.py#L15)给出了预期分类。可先以这些样例做对照，避免 WineVerity 依赖完整安装引擎。

## 四、文档中可直接统一的表述（P2）

- [G1](ARCHITECTURE.md#12-核心需求与设计目标映射) 最低 Qt 5.11，[依赖表](ARCHITECTURE.md#81-跨架构依赖选型面向国产与主流-linux-发行版) 写 5.12。选定最低编译版本并加入构建验收。相邻 [ExeHarbor 工程](../../exe自安装Wine容器/CMakeLists.txt#L14) 使用 5.11，可作为兼容需求的参考。
- [README](../README.md#L14) 的“全面兼容”、[L1 的 90% 以上](ARCHITECTURE.md#42-双运行模式前台可视化--后台隐藏与沙箱隔离) 和 [PE32 探针通用性](ARCHITECTURE.md#81-跨架构依赖选型面向国产与主流-linux-发行版)先标为目标。补一张支持表，按宿主架构、运行时、PE 类型、包布局和显示后端列出已验证样本与未验证范围。
- [目标平台](ARCHITECTURE.md#support-matrix) 包含 riscv64，[M4 打包清单](ARCHITECTURE.md#milestones) 未列出。明确源码可构建、运行验证和提供预编译包三种承诺。[示例目录](ARCHITECTURE.md#83-推荐-github-仓库目录结构) 补上多媒体框架，或标明该类暂缓。
