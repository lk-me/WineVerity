#!/usr/bin/env python3
"""End-to-end smoke test verifying PE32/PE32+ Win32 probes and fixture under isolated Xvfb + Wine."""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def main() -> int:
    root = Path(__file__).resolve().parent.parent
    probe_x64 = root / "build" / "probes" / "wv-win32-probe-x64.exe"
    probe_x86 = root / "build" / "probes" / "wv-win32-probe-x86.exe"
    fixture_x86 = root / "build" / "fixtures" / "wv-fixture-gui-x86.exe"

    for p in (probe_x64, probe_x86, fixture_x86):
        if not p.is_file():
            print(f"ERROR: missing built binary {p}; run build scripts first", file=sys.stderr)
            return 1

    tmp = Path(tempfile.mkdtemp(prefix="wv-probe-test-"))
    xvfb = None
    app_proc = None
    try:
        prefix = tmp / "prefix"
        prefix.mkdir(parents=True, exist_ok=True)

        rfd, wfd = os.pipe()
        xvfb = subprocess.Popen(
            ["Xvfb", "-displayfd", str(wfd), "-screen", "0", "1280x800x24", "-nolisten", "tcp"],
            pass_fds=(wfd,),
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        os.close(wfd)
        disp_num = os.read(rfd, 32).decode("ascii").strip()
        os.close(rfd)
        assert disp_num.isdigit(), f"invalid displayfd: {disp_num!r}"

        env = os.environ.copy()
        env["DISPLAY"] = f":{disp_num}"
        env["WINEPREFIX"] = str(prefix)
        env["WINEDEBUG"] = "-all"

        subprocess.run(
            ["wineboot", "--init"],
            env=env,
            timeout=60,
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )

        def run_probe(exe: Path, *args: str):
            res = subprocess.run(["wine", str(exe), *args], env=env, timeout=30, capture_output=True, text=True)
            lines = [ln for ln in res.stdout.splitlines() if ln.strip().startswith("{")]
            assert lines, f"no json output from {exe}: rc={res.returncode} stderr={res.stderr}"
            return res.returncode, json.loads(lines[-1])

        for probe in (probe_x64, probe_x86):
            rc, data = run_probe(probe, "--self-test")
            assert rc == 0 and data["ok"] is True, (probe, rc, data)

        # Verify invalid CLI argument rejection
        rc, bad = run_probe(probe_x64, "--ping-window", "0x0")
        assert rc != 0 and bad["ok"] is False, (rc, bad)

        # Launch normal fixture with Unicode space argument
        app_proc = subprocess.Popen(
            ["wine", str(fixture_x86), "中文 参数.txt"],
            env=env,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        target = None
        for _ in range(30):
            rc, win_data = run_probe(probe_x64, "--list-windows")
            assert rc == 0 and win_data["ok"] is True
            for w in win_data["windows"]:
                if w["title"] == "ExeHarbor P0 Windows fixture":
                    target = w
                    break
            if target:
                break
            time.sleep(0.5)
        assert target is not None, "fixture window not discovered"

        ctrl_roles = {c["text"]: c["role"] for c in target["controls"]}
        assert ctrl_roles.get("Ping Action") == "button"
        assert ctrl_roles.get("Close") == "button"

        receipt = (prefix / "drive_c" / "ExeHarbor P0 launches.txt").read_text(encoding="utf-8")
        args_log = (prefix / "drive_c" / "wv_fixture_args.txt").read_text(encoding="utf-8")
        assert receipt.strip() == "started"
        assert "中文 参数.txt" in args_log

        rc, ping = run_probe(probe_x64, "--ping-window", target["hwnd"], "--timeout-ms", "3000")
        assert rc == 0 and ping["responsive"] is True

        rc, close_res = run_probe(probe_x64, "--close-window", target["hwnd"])
        assert rc == 0 and close_res["posted"] is True
        assert app_proc.wait(timeout=15) == 0
        app_proc = None

        # Verify ES_PASSWORD privacy guard
        app_proc = subprocess.Popen(
            ["wine", str(fixture_x86), "--login-dialog"],
            env=env,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        login_win = None
        for _ in range(30):
            _, win_data = run_probe(probe_x64, "--list-windows")
            for w in win_data["windows"]:
                if w["title"] == "WineVerity Sign In":
                    login_win = w
                    break
            if login_win:
                break
            time.sleep(0.5)
        assert login_win is not None, "login fixture window not discovered"
        pw_ctrls = [c for c in login_win["controls"] if c["role"] == "password_edit"]
        assert len(pw_ctrls) == 1 and pw_ctrls[0]["sensitive"] is True and pw_ctrls[0]["text"] == ""
        run_probe(probe_x64, "--close-window", login_win["hwnd"])
        assert app_proc.wait(timeout=15) == 0
        app_proc = None

        rc, plist = run_probe(probe_x64, "--list-processes")
        assert rc == 0 and plist["ok"] is True and len(plist["processes"]) > 0

        subprocess.run(["wineserver", "-k"], env=env, timeout=10, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        print("PASS: verify_probe_and_fixture")
        return 0
    finally:
        if app_proc and app_proc.poll() is None:
            app_proc.kill()
        if xvfb and xvfb.poll() is None:
            xvfb.terminate()
            try:
                xvfb.wait(timeout=5)
            except subprocess.TimeoutExpired:
                xvfb.kill()
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
