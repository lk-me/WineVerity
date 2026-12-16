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
