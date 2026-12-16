#!/usr/bin/env python3
"""M1a end-to-end acceptance regression suite covering v0.2 Section 9.2 and A01-A10."""

import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent.parent
BUILD_M1A = ROOT / "build" / "m1a"
CLI = BUILD_M1A / "src" / "cli" / "wineverity-cli"
FIXTURE_X86 = ROOT / "build" / "fixtures" / "wv-fixture-gui-x86.exe"


def run_cli(*args: str, env_override: dict | None = None, timeout: int = 90):
    env = os.environ.copy()
    if env_override:
        env.update(env_override)
    p = subprocess.run([str(CLI), *args], capture_output=True, text=True, env=env, timeout=timeout)
    data = None
    if "--json" in args:
        try:
            data = json.loads(p.stdout)
        except Exception as exc:
            raise AssertionError(f"Invalid JSON from CLI {args}: {exc}\nSTDOUT:\n{p.stdout}\nSTDERR:\n{p.stderr}")
    return p.returncode, data, p.stdout, p.stderr


def load_result(report_dir: str) -> dict:
    p = Path(report_dir) / "result.json"
    assert p.is_file(), f"Missing result.json at {p}"
    assert (Path(report_dir) / "report.md").is_file(), f"Missing report.md at {report_dir}"
    assert (Path(report_dir) / "events.jsonl").is_file(), f"Missing events.jsonl at {report_dir}"
    return json.loads(p.read_text(encoding="utf-8"))


def case_map(result: dict) -> dict:
    return {c["case_id"]: c for c in result.get("cases", [])}


def build_deb(debs_dir: Path, layout: str) -> Path:
    subprocess.run(
        [
            "python3",
            str(ROOT / "tests" / "fixtures" / "build_test_deb.py"),
            "--exe", str(FIXTURE_X86),
            "--output-dir", str(debs_dir),
            "--layout", layout,
        ],
        check=True,
        stdout=subprocess.DEVNULL,
    )
    return debs_dir / f"wv-fixture-gui_{layout}_1.0.0_amd64.deb"


def main() -> int:
    assert CLI.is_file(), f"CLI not built: {CLI}"
    if not FIXTURE_X86.is_file():
        subprocess.run([str(ROOT / "tests/fixtures/win32_gui/build_fixtures.sh"), str(FIXTURE_X86.parent)], check=True)

    # 0. Unit tests & profile contract validation (covers A07, A08, A09, A10)
    print("[0/6] Running profile validator & QtTest unit suites (A07-A10)...")
    subprocess.run(["python3", str(ROOT / "scripts/validate_profiles.py")], check=True)
    env = os.environ.copy()
    env["QT_QPA_PLATFORM"] = "offscreen"
    subprocess.run(["ctest", "--test-dir", str(BUILD_M1A), "--output-on-failure"], env=env, check=True)

    tmp = Path(tempfile.mkdtemp(prefix="wv-m1a-accept-"))
    debs_dir = tmp / "debs"
    reports_dir = tmp / "reports"
    debs_dir.mkdir()
    reports_dir.mkdir()

    try:
        # 1. A01 + Section 9.2: default, custom-abs (/data/wv-apps), home-release layouts
        print("[1/6] Running A01 + Section 9.2 (3 ExeHarbor layouts, 2nd launch prefix reuse, clean teardown)...")
        for layout in ("default", "custom-abs", "home-release"):
            deb = build_deb(debs_dir, layout)
            rc, out, _, _ = run_cli(
                "run", str(deb),
                "--report-dir", str(reports_dir),
                "--verify-second-launch",
                "--exit-action", "return_key",
                "--keep-sandbox",
                "--json",
            )
            assert rc == 0 and out["verdict"] == "PASS", (layout, rc, out)
            assert out["cleanup_status"] == "RETAINED", out
            assert out["telemetry"]["second_ready_ms"] is not None, (layout, out["telemetry"])

            # Verify launch receipt has exactly 2 'started' lines inside retained task sandbox
            sb_root = Path("/tmp") / f"wv-sandbox-{out['run_id']}"
            receipt_hits = list(sb_root.rglob("ExeHarbor P0 launches.txt"))
            assert len(receipt_hits) == 1, f"Expected 1 launch receipt in {sb_root}, got {receipt_hits}"
            lines = [ln.strip() for ln in receipt_hits[0].read_text(encoding="utf-8").splitlines() if ln.strip()]
            assert lines == ["started", "started"], f"Layout {layout}: expected 2 launches, got {lines}"
            shutil.rmtree(sb_root, ignore_errors=True)
            print(f"  PASS A01 layout={layout}: first_ready={out['telemetry']['first_ready_ms']}ms second_ready={out['telemetry']['second_ready_ms']}ms")

        # Verify default auto-cleanup deletes sandbox and leaves host untouched
        deb_default = debs_dir / "wv-fixture-gui_default_1.0.0_amd64.deb"
        rc, out_clean, _, _ = run_cli(
            "run", str(deb_default),
            "--report-dir", str(reports_dir),
            "--exit-action", "return_key",
            "--json",
        )
        assert rc == 0 and out_clean["verdict"] == "PASS" and out_clean["cleanup_status"] == "OK"
        assert not (Path("/tmp") / f"wv-sandbox-{out_clean['run_id']}").exists()
        assert not Path("/opt/exeharbor-apps/wv-fixture-gui").exists()
        assert not Path("/data/wv-apps/wv-fixture-gui").exists()
        print("  PASS A01 default auto-cleanup verified (zero host pollution)")

        # 2. A02: multi-entry selection & %F Chinese filenames with spaces
        print("[2/6] Running A02 (multi-entry & %F Unicode spaced args)...")
        deb_multi = build_deb(debs_dir, "multi-entry")
        rc_amb, out_amb, _, _ = run_cli("run", str(deb_multi), "--report-dir", str(reports_dir), "--json")
        assert rc_amb != 0 and out_amb["run_status"] == "BLOCKED" and out_amb["verdict"] == "INCOMPLETE"

        rc_m1, out_m1, _, _ = run_cli(
            "run", str(deb_multi),
            "--entry", "wv-fixture-gui",
            "--report-dir", str(reports_dir),
            "--exit-action", "return_key",
            "--file-arg", "测试 文档 一.docx",
            "--file-arg", "表格 报告 二.xlsx",
            "--keep-sandbox",
            "--json",
        )
        assert rc_m1 == 0 and out_m1["verdict"] == "PASS", out_m1
        sb_m1 = Path("/tmp") / f"wv-sandbox-{out_m1['run_id']}"
        args_hits = list(sb_m1.rglob("wv_fixture_args.txt"))
        assert len(args_hits) == 1
        arg_lines = args_hits[0].read_text(encoding="utf-8").splitlines()
        assert "测试 文档 一.docx" in arg_lines and "表格 报告 二.xlsx" in arg_lines, arg_lines
        shutil.rmtree(sb_m1, ignore_errors=True)
        print("  PASS A02 multi-entry and Unicode spaced %F boundary verified")

        # 3. A03: symlink loop & HIGH without AI preflight block
        print("[3/6] Running A03 (symlink loop rejection & HIGH-without-AI block)...")
        deb_loop = build_deb(debs_dir, "symlink-loop")
        rc_l, out_l, _, _ = run_cli("run", str(deb_loop), "--report-dir", str(reports_dir), "--json")
        assert rc_l != 0 and out_l["run_status"] == "BLOCKED" and out_l["cleanup_status"] == "NOT_NEEDED"
        assert "INVALID_ENTRY_SYMLINK_LOOP" in (Path(out_l["report_dir"]) / "events.jsonl").read_text(encoding="utf-8")

        rc_hi, out_hi, _, _ = run_cli(
            "run", str(deb_default), "--intensity", "high", "--report-dir", str(reports_dir), "--json"
        )
        assert rc_hi != 0 and out_hi["run_status"] == "BLOCKED"
        assert "AI_MODEL_REQUIRED_FOR_HIGH" in (Path(out_hi["report_dir"]) / "events.jsonl").read_text(encoding="utf-8")
        print("  PASS A03 symlink loop & HIGH-without-AI blocked with readable reports")

        # 4. A04: delayed readiness timeout, splash-then-exit, pure blank white window
        print("[4/6] Running A04 (delay timeout / splash-exit / blank-white window detection)...")
        # 4a. Delay timeout
        rc_d, out_d, _, _ = run_cli(
            "run", str(deb_default),
            "--report-dir", str(reports_dir),
            "--ready-timeout-ms", "3000",
            "--file-arg", "--delay-ms", "--file-arg", "12000",
            "--json",
        )
        res_d = load_result(out_d["report_dir"])
        cm_d = case_map(res_d)
        assert rc_d != 0 and out_d["verdict"] == "FAIL" and cm_d["BASE-02"]["status"] == "FAIL"
        assert cm_d["BASE-02"]["reason_code"] == "READY_TIMEOUT", cm_d["BASE-02"]
        assert out_d["cleanup_status"] == "OK"

        # 4b. Splash then exit
        rc_sp, out_sp, _, _ = run_cli(
            "run", str(deb_default),
            "--report-dir", str(reports_dir),
            "--ready-timeout-ms", "12000",
            "--file-arg", "--splash-exit",
            "--json",
        )
        res_sp = load_result(out_sp["report_dir"])
        cm_sp = case_map(res_sp)
        assert rc_sp != 0 and out_sp["verdict"] == "FAIL" and cm_sp["BASE-02"]["status"] == "FAIL"
        assert cm_sp["BASE-02"]["reason_code"] in ("SPLASH_EXITED_BEFORE_READY", "PROCESS_EXITED_BEFORE_READY"), cm_sp["BASE-02"]
        assert out_sp["cleanup_status"] == "OK"

        # 4c. Pure blank white window
        rc_wh, out_wh, _, _ = run_cli(
            "run", str(deb_default),
            "--report-dir", str(reports_dir),
            "--ready-timeout-ms", "8000",
            "--file-arg", "--blank-white",
            "--json",
        )
        res_wh = load_result(out_wh["report_dir"])
        cm_wh = case_map(res_wh)
        assert rc_wh != 0 and out_wh["verdict"] == "FAIL" and cm_wh["BASE-02"]["status"] == "FAIL"
        assert cm_wh["BASE-02"]["reason_code"] == "BLANK_WINDOW_NOT_READY", cm_wh["BASE-02"]
        assert len(cm_wh["BASE-02"]["evidence_paths"]) >= 1
        assert out_wh["cleanup_status"] == "OK"
        print("  PASS A04 delay-timeout / splash-exit / blank-white accurately distinguished")

        # 5. A05: application refuses graceful close -> BASE-06=FAIL preserved while cleanup_status=OK
        print("[5/6] Running A05 (refuse graceful exit -> BASE-06=FAIL + cleanup_status=OK)...")
        rc_ref, out_ref, _, _ = run_cli(
            "run", str(deb_default),
            "--report-dir", str(reports_dir),
            "--exit-timeout-ms", "2500",
            "--file-arg", "--refuse-close",
            "--json",
        )
        res_ref = load_result(out_ref["report_dir"])
        cm_ref = case_map(res_ref)
        assert rc_ref != 0 and out_ref["verdict"] == "FAIL"
        assert cm_ref["BASE-02"]["status"] == "PASS"
        assert cm_ref["BASE-06"]["status"] == "FAIL"
        assert cm_ref["BASE-06"]["reason_code"] == "GRACEFUL_EXIT_TIMEOUT"
        assert out_ref["telemetry"]["residual_business_procs_before_cleanup"] >= 1
        assert out_ref["cleanup_status"] == "OK"
        assert not (Path("/tmp") / f"wv-sandbox-{out_ref['run_id']}").exists()
        print("  PASS A05 graceful exit failure preserved separately from successful framework cleanup")

        # 6. A06: repeated runs of same deb generate distinct non-overlapping report directories
        print("[6/6] Verifying A06 (distinct run_ids & non-overlapping reports)...")
        report_subdirs = [p for p in reports_dir.iterdir() if p.is_dir()]
        assert len(report_subdirs) >= 9, f"Expected >= 9 distinct report dirs, got {len(report_subdirs)}"
        print(f"  PASS A06 verified {len(report_subdirs)} isolated report directories")

        print("\n=== ALL M1a ACCEPTANCE CHECKS (9.2 + A01-A10) PASSED ===")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
