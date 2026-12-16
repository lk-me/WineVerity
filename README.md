# WineVerity

> 基于 Qt5 和 C++17 的 Wine 应用自动化验证与跨环境对比框架  
> Cross-Architecture Automated Verification & Wine-vs-Windows Parity Testing Framework

**当前为 v0.2 开发设计阶段。** [架构与开发文档](docs/ARCHITECTURE.md)是实现与验收依据。v0.2 已合入开发前评审，补齐入口与隔离、用例分级、结果判定、证据留存和分阶段验收。下列功能按里程碑实现。

## 验证范围

WineVerity 面向 Linux 桌面上的 Wine 封装包、指定 `.exe` 和自定义启动方案，目标架构包括 `x86_64`、`aarch64`、`loongarch64` 和 `riscv64`。各架构的编译、运行与交付状态见[支持矩阵](docs/ARCHITECTURE.md#support-matrix)。

- **从原入口启动。** 解析 `.desktop`、软链、包装器、PE 和注册表。分别报告解包、原入口启动、业务功能和完整安装的验证结果。
- **按场景选择测试。** 后台使用 Xvfb，前台使用 Xephyr 和 Qt HUD。LOW 支持关闭 AI 离线运行，HIGH 需要模型能力，并限制探索与压测的范围。
- **验证业务结果。** L0 按 GUI、托盘、服务、命令行选择就绪及退出判据。以 WPS 为例，保存后要重开并核对输入的中文内容。
- **保存可复查的证据。** 回收前采集退出现场。Qt、CLI、Markdown 共用 `result.json`，分别展示通过率、计划覆盖率与清理状态。先支持两套 Wine 记录对比，再接入 Windows 复测。

## 用例分级

在生命周期与稳定性、操作交互、网络连接、页面渲染、服务与进程、高频压力与异常恢复六大分类内，每条用例都要设置一个严重程度。

| 等级 | 分类 | 示例 |
| --- | --- | --- |
| **P0** | **严重阻塞** | 应用无法启动、核心流程崩溃、保存后内容丢失 |
| **P1** | **影响使用** | 常用快捷键失效，需要改用菜单 |
| **P2** | **非常用功能问题** | 少用格式导出失败、低频选项无法保存 |
| **P3** | **图表等显示问题** | 图例、图标、文字轻微错位，数据与操作正常 |

[用例契约](docs/ARCHITECTURE.md#case-severity)分别记录预设等级 `severity` 和实际缺陷等级 `defect_severity`。按真实影响定级，缺少运行条件时记录受阻。详见[判定规则与报告模板](docs/ARCHITECTURE.md#report-contract)。

## 开发路线

- [x] **Phase 0** 完成 v0.2 开发文档与[分级验收清单](docs/ARCHITECTURE.md#acceptance)。
- [x] **M1a** 实现最小 CLI、ExeHarbor、L1 隔离、Xvfb、非 AI 固定测试、报告与清理（Debian 13 `x86_64` 已通过 9.2 与 A01–A10 全量验收，详见[开发记录](docs/DEVLOG.md)）。
- [ ] **M1b** 实现 Qt 树表和等级筛选、Xephyr、WPS 文档回读、Deepin 或 Spark 实包验证、两套 Wine 记录对比。
- [ ] **M2** 接入 Win32 探针、AI 探索、人工接管、压测和动态用例沉淀。
- [ ] **M3** 实现 VNC、QEMU、VirtualBox、VMware 的 Windows 复测与差异报告。
- [ ] **M4** 完善 CLI 和 CI、六类应用模板、多架构打包与发布。

[开发里程碑与验收标准](docs/ARCHITECTURE.md#milestones)列出了每阶段交付条件。历史讨论保留在[首轮评审记录](docs/DESIGN_REVIEW.md)。
