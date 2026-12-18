# WineVerity Debian 10 兼容构建与打包说明

参考 [exe自安装Wine容器/scripts/package-debian](file:///home/mecry/文档/问题记录/exe自安装Wine容器/scripts/package-debian) 与 [debian-package.md](file:///home/mecry/文档/问题记录/exe自安装Wine容器/scripts/debian-package.md)，WineVerity 在 `amd64` 架构下**默认以 Debian 10（buster，`glibc <= 2.28`，Qt 5.11.3）作为编译目标**，使同一份 `.deb` 与便携包能够直接运行在 Debian 10 / 11 / 12 / 13 及兼容发行版上。

## 架构要点

1. **工具链与基线（`packaging/prepare_debian10_sdk.sh`）**
   - 无需 `root`/`sudo`，自动在 `~/.cache/wineverity/debian10-sdk`（可用 `WINEVERITY_DEBIAN10_SDK` 覆盖）准备：
     - `toolchain/`：`conda-forge` 的 `gcc_linux-64`、`gxx_linux-64`、`binutils_linux-64`、`sysroot_linux-64=2.28`、`patchelf`、`pkg-config`；
     - `buster-sysroot/`：官方 `archive.debian.org` Debian 10（`buster`）`amd64` 的 Qt 5.11.3 与 XCB 1.13 开发/运行包（按 `Packages.gz` 校验 SHA-256，使用 `dpkg-deb -x` 非特权解包，所有绝对符号链接改写为 sysroot 内相对链接）；
     - `bin/qt5-{moc,uic,rcc,lrelease}`：调用 Debian 10 自带 Qt 5.11.3 工具链的隔离包装脚本。
2. **CMake 工具链与默认 Preset**
   - `packaging/debian10_toolchain.cmake` 将编译器指向 `x86_64-conda-linux-gnu-gcc/g++`，`CMAKE_SYSROOT` 指向 `glibc 2.28`，`Qt5_DIR` 与 `PKG_CONFIG_*` 严格隔离至 `buster-sysroot`，并启用 `-Wl,--as-needed` 剔除多余动态库依赖。
   - `CMakePresets.json` 将 `debian10-release` 作为默认 Preset。
3. **私有 C++ 运行库与强制门禁（`packaging/build_package.sh`）**
   - `.deb` 包内将 SDK 的 `libstdc++.so.6` 与 `libgcc_s.so.1` 部署到 `/usr/lib/wineverity/cxx/`，并通过 `patchelf --force-rpath --set-rpath` 绑定到 `/usr/bin/wineverity` 和 `/usr/bin/wineverity-cli`，避免在 Debian 10/11 上受旧系统 `libstdc++6` 符号版本限制。
   - 便携包（`dist/wineverity-0.2.0-linux-amd64` / `.tar.gz`）额外在 `lib/wineverity/compat/` 中打包 Debian 10 的 `libxcb-xtest.so.0` 等轻量 XCB 兼容库，使用 `$ORIGIN/../lib/wineverity/cxx:$ORIGIN/../lib/wineverity/compat` 相对 `RPATH`，免 `root` 即可在最小化 Debian 10/11 桌面直接启动。
   - 打包阶段强制校验：
     - 仅链接 Qt 5（含 `libQt5Core.so.5` / `libQt5Widgets.so.5`，禁止出现 `libQt6`）；
     - 所有原生可执行文件与随包 `.so` 最高 `GLIBC_* <= 2.28`；
     - 产出 `DEBIAN/md5sums`、`runtime-packages.tsv`、`debian10-sysroot-packages.tsv`、`.deb.sha256`、`desktop-file-validate` 校验。

## 常用命令

```bash
# 1. 默认构建 Debian 10 兼容版 .deb、便携包与可执行 WineVerity.desktop
bash packaging/build_package.sh

# 2. 仅准备或刷新 Debian 10 SDK 缓存
bash packaging/prepare_debian10_sdk.sh

# 3. 使用 CMake Preset 手动编译 Debian 10 兼容版本
cmake --preset debian10-release
cmake --build --preset debian10-release -j"$(nproc)"

# 4. 在目标 Debian 10/11/12/13 系统上安装 .deb
sha256sum -c wineverity_0.2.0_amd64.deb.sha256
sudo apt install ./wineverity_0.2.0_amd64.deb
```
