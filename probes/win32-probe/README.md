# WineVerity Win32 Probe (`wv-win32-probe`)

轻量级零依赖 Win32 感知探针（纯 C + Win32 API），通过 MinGW-w64 同时构建 **PE32 (`x86`)** 与 **PE32+ (`x64`)** 两个可执行文件，供 Wine（`x86_64` / `aarch64` / `loongarch64`）与原生 Windows 对比端统一调用。

## 设计约束（对齐 v0.2 架构第 4.3 / 5.3 / 8.1 节）

- **双位宽构建**：默认产物为 `wv-win32-probe-x86.exe` 与 `wv-win32-probe-x64.exe`，运行时先由 `ArchProbe` 执行 `--self-test` 确认当前目标环境支持的可执行位宽。
- **防挂死查询**：控件文本查询使用 `SendMessageTimeoutW(WM_GETTEXT, SMTO_ABORTIFHUNG, 200ms)`，避免被测窗口挂死阻塞探针。
- **密码隐私红线**：检测到带 `ES_PASSWORD` 样式的输入框时，直接标记 `"role":"password_edit","sensitive":true` 且**不读取其文本内容**。
- **确定性 JSON 输出**：所有命令均输出严格 UTF-8 JSON，便于 `libwineverity-core` 通过 `QJsonDocument` 直接解析。

## 支持命令

```text
wv-win32-probe --self-test
wv-win32-probe --list-processes
wv-win32-probe --list-windows [--pid <N>] [--all]
wv-win32-probe --ping-window <hex_hwnd> [--timeout-ms <N>]
wv-win32-probe --close-window <hex_hwnd>
```

## 本地交叉编译

```bash
./probes/win32-probe/build_probe.sh build/probes
```
