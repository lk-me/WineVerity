#!/usr/bin/env python3
"""Build standalone ExeHarbor-layout .deb test packages for WineVerity A01-A05 regression."""

import argparse
import hashlib
import os
import shutil
import stat
import subprocess
import tempfile
from pathlib import Path


def shell_single_quote(text: str) -> str:
    return "'" + text.replace("'", "'\\''") + "'"


def write_file(path: Path, content: str, executable: bool = False) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8")
    mode = 0o755 if executable else 0o644
    os.chmod(path, mode)


def build_wrapper_script(
    pkg: str,
    ckey: str,
    opt_abs_installed: str,
    work_rel: str,
    win_entry: str,
    release_mode: str,
    release_abs_base: str,
    extra_args: str = "",
) -> str:
    template_path = f"{opt_abs_installed}/template/{ckey}"
    if release_mode == "home-release":
        user_data_expr = '"${XDG_DATA_HOME:-$HOME/.local/share}/exeharbor-packaged/$PKG/$CKEY"'
        multi_user = ""
    else:
        user_data_expr = f'{shell_single_quote(release_abs_base)}/"$PKG/containers/$CKEY"'
        multi_user = (
            'if [[ -e "$USER_DATA" && ! -O "$USER_DATA" ]]; then\n'
            f'    USER_DATA={shell_single_quote(release_abs_base)}/"$PKG/containers/$(id -un)/$CKEY"\n'
            "fi\n"
        )

    exec_extra = f" {extra_args}" if extra_args else ""
    return (
        "#!/usr/bin/env bash\n"
        "set -euo pipefail\n"
        f"PKG={shell_single_quote(pkg)}\n"
        f"CKEY={shell_single_quote(ckey)}\n"
        f"APP_ROOT={shell_single_quote(opt_abs_installed)}\n"
        f"TEMPLATE={shell_single_quote(template_path)}\n"
        f"WORK_REL={shell_single_quote(work_rel)}\n"
        "ORIG_USER='builder'\n"
        f"USER_DATA={user_data_expr}\n"
        f"{multi_user}"
        'if [[ ! -f "$USER_DATA/.exeharbor-seeded" ]]; then\n'
        '    mkdir -p "$(dirname "$USER_DATA")"\n'
        '    TMP_DATA="$USER_DATA.tmp.$$"\n'
        '    rm -rf "$TMP_DATA"\n'
        '    cp -a --reflink=auto "$TEMPLATE" "$TMP_DATA" 2>/dev/null || cp -a "$TEMPLATE" "$TMP_DATA"\n'
        '    chmod -R u+w "$TMP_DATA"\n'
        '    mkdir -p "$TMP_DATA/dosdevices"\n'
        '    ln -sfn ../drive_c "$TMP_DATA/dosdevices/c:"\n'
        '    ln -sfn / "$TMP_DATA/dosdevices/z:"\n'
        '    CUR_USER="$(id -un)"\n'
        '    if [[ -n "$ORIG_USER" && "$CUR_USER" != "$ORIG_USER" && -d "$TMP_DATA/drive_c/users/$ORIG_USER" && ! -e "$TMP_DATA/drive_c/users/$CUR_USER" ]]; then\n'
        '        ln -sfn "$ORIG_USER" "$TMP_DATA/drive_c/users/$CUR_USER"\n'
        "    fi\n"
        '    touch "$TMP_DATA/.exeharbor-seeded"\n'
        '    rm -rf "$USER_DATA"\n'
        '    mv "$TMP_DATA" "$USER_DATA"\n'
        "fi\n"
        'export WINEPREFIX="$USER_DATA"\n'
        'export WINEDEBUG="${WINEDEBUG:--all}"\n'
        'cd "$USER_DATA/drive_c/$WORK_REL"\n'
        f"exec 'wine' {shell_single_quote(win_entry)}{exec_extra} \"$@\"\n"
    )


def build_deb(args: argparse.Namespace) -> Path:
    exe_path = Path(args.exe).resolve()
    if not exe_path.is_file():
        raise FileNotFoundError(f"Fixture exe not found: {exe_path}")

    out_dir = Path(args.output_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    pkg = args.package
    ver = args.version
    arch = args.arch
    ckey = "c1-win10-win64"

    if args.layout == "custom-abs":
        release_base = "/data/wv-apps"
        install_base = "/data/wv-apps"
    elif args.layout == "home-release":
        release_base = "$HOME/.local/share/exeharbor-packaged"
        install_base = "/opt/exeharbor-apps"
    else:
        release_base = "/opt/exeharbor-apps"
        install_base = "/opt/exeharbor-apps"

    opt_rel = f"{install_base.lstrip('/')}/{pkg}"
    opt_installed = f"/{opt_rel}"
    work_rel = "Program Files/WineVerityFixture"
    exe_name = "wv-fixture-gui.exe"
    win_entry = f"C:\\Program Files\\WineVerityFixture\\{exe_name}"

    with tempfile.TemporaryDirectory(prefix="wv-deb-stage-") as td:
        stage = Path(td) / "root"
        debian_dir = stage / "DEBIAN"
        opt_stage = stage / opt_rel
        tpl_dir = opt_stage / "template" / ckey
        app_dir = tpl_dir / "drive_c" / work_rel

        app_dir.mkdir(parents=True, exist_ok=True)
        (tpl_dir / "drive_c" / "users" / "builder").mkdir(parents=True, exist_ok=True)
        shutil.copy2(exe_path, app_dir / exe_name)

        # Minimal valid Wine system.reg Uninstall entry for dual-source static metadata verification
        system_reg = (
            "WINE REGISTRY Version 2\n"
            ";; All keys relative to \\\\Machine\n\n"
            "[Software\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Uninstall\\\\WineVerityFixture] 1700000000\n"
            '"DisplayName"="WineVerity Regression Fixture"\n'
            f'"DisplayVersion"="{ver}"\n'
            '"Publisher"="WineVerity Project"\n'
            f'"InstallLocation"="C:\\\\Program Files\\\\WineVerityFixture"\n'
            f'"DisplayIcon"="C:\\\\Program Files\\\\WineVerityFixture\\\\{exe_name}"\n'
            '"URLInfoAbout"="https://github.com/lk-me/WineVerity"\n'
        )
        write_file(tpl_dir / "system.reg", system_reg)
        write_file(tpl_dir / "user.reg", "WINE REGISTRY Version 2\n")

        usr_bin = stage / "usr" / "bin"
        apps_dir = stage / "usr" / "share" / "applications"
        usr_bin.mkdir(parents=True, exist_ok=True)
        apps_dir.mkdir(parents=True, exist_ok=True)

        entries = [(pkg, "WineVerity Fixture Primary", args.extra_args)]
        if args.layout == "multi-entry":
            entries.append((f"{pkg}-secondary", "WineVerity Fixture Secondary", "--title 'Secondary Fixture'"))

        manifest_lines = [
            f"Package: {pkg}",
            f"Version: {ver}",
            "Maintainer: WineVerity QA <qa@wineverity.local>",
            "Bundled-Wine: system",
            f"Package-Install-Root: {opt_installed}",
            f"Container-Release-Dir: {release_base}",
        ]

        for bin_name, display_name, extra in entries:
            wrapper_stage = opt_stage / "bin" / bin_name
            wrapper_installed = f"{opt_installed}/bin/{bin_name}"
            script = build_wrapper_script(
                pkg=pkg,
                ckey=ckey,
                opt_abs_installed=opt_installed,
                work_rel=work_rel,
                win_entry=win_entry,
                release_mode=args.layout,
                release_abs_base=release_base,
                extra_args=extra,
            )
            write_file(wrapper_stage, script, executable=True)

            if args.layout == "symlink-loop":
                # Deliberate symlink cycle for A03 validation
                os.symlink(f"/usr/bin/{bin_name}-loop", usr_bin / bin_name)
                os.symlink(f"/usr/bin/{bin_name}", usr_bin / f"{bin_name}-loop")
            else:
                os.symlink(wrapper_installed, usr_bin / bin_name)

            desktop = (
                "[Desktop Entry]\n"
                "Type=Application\n"
                f"Name={display_name}\n"
                f"Exec=/usr/bin/{bin_name} %F\n"
                f"TryExec=/usr/bin/{bin_name}\n"
                "Icon=application-x-executable\n"
                "Terminal=false\n"
                "StartupNotify=true\n"
                "Categories=Utility;\n"
            )
            write_file(apps_dir / f"{bin_name}.desktop", desktop)
            manifest_lines.append(f"App: {display_name} -> /usr/bin/{bin_name} (drive_c/{work_rel}/{exe_name})")

        write_file(opt_stage / "install-manifest.txt", "\n".join(manifest_lines) + "\n")

        control = (
            f"Package: {pkg}\n"
            f"Version: {ver}\n"
            "Section: utils\n"
            "Priority: optional\n"
            f"Architecture: {arch}\n"
            "Maintainer: WineVerity QA <qa@wineverity.local>\n"
            "Depends: bash, coreutils, desktop-file-utils\n"
            "Description: WineVerity standalone regression test fixture\n"
            " Packaged in ExeHarbor self-contained layout for A01-A05 verification.\n"
        )
        write_file(debian_dir / "control", control)
        os.chmod(debian_dir, 0o755)

        out_deb = out_dir / f"{pkg}_{args.layout}_{ver}_{arch}.deb"
        subprocess.run(
            ["dpkg-deb", "--root-owner-group", "--build", str(stage), str(out_deb)],
            check=True,
        )
        sha = hashlib.sha256(out_deb.read_bytes()).hexdigest()
        print(f"BUILT_DEB: {out_deb} sha256={sha}")
        return out_deb


def main() -> None:
    parser = argparse.ArgumentParser(description="Build ExeHarbor-layout test .deb fixtures")
    parser.add_argument("--exe", required=True, help="Path to compiled Win32 fixture exe")
    parser.add_argument("--output-dir", required=True, help="Output directory for .deb")
    parser.add_argument("--package", default="wv-fixture-gui", help="Debian package name")
    parser.add_argument("--version", default="1.0.0", help="Package version")
    parser.add_argument("--arch", default="amd64", help="Debian architecture")
    parser.add_argument(
        "--layout",
        choices=["default", "custom-abs", "home-release", "multi-entry", "symlink-loop"],
        default="default",
        help="Layout variant matching A01-A03 acceptance cases",
    )
    parser.add_argument("--extra-args", default="", help="Extra CLI args appended to launcher exec line")
    build_deb(parser.parse_args())


if __name__ == "__main__":
    main()
