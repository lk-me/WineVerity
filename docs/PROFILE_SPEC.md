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
8. `steps` 为非空有序数组，每条步骤必须包含唯一 `id` 与白名单内 `action`；任何引用 `target_ref` 的步骤之前必须存在对应 `bind`；每条用例至少含有一条可验证断言步骤或断言声明。
9. `stress_profile` 仅允许出现在 `intensity: "HIGH"` 的 `CAT_STRESS` 用例中；`LOW` 模式严禁执行。
