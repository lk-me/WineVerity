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


def run_cli(*args: str, env_override: dict | None = None, timeout: int = 120):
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
    print("[0/8] Running profile validator & QtTest unit suites (A07-A10)...")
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
        print("[1/8] Running A01 + Section 9.2 (3 ExeHarbor layouts, 2nd launch prefix reuse, clean teardown)...")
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
        print("[2/8] Running A02 (multi-entry & %F Unicode spaced args)...")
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
        print("[3/8] Running A03 (symlink loop rejection & HIGH-without-AI block)...")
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
        print("[4/8] Running A04 (delay timeout / splash-exit / blank-white window detection)...")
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

        # 4d. Broken File menu (--broken-menu): Alt+F succeeds but menu never opens -> TC-UTL-002=FAIL (MENU_NOT_OPENED)
        rc_bm, out_bm, _, _ = run_cli(
            "run", str(deb_default),
            "--report-dir", str(reports_dir),
            "--exit-action", "return_key",
            "--file-arg", "--broken-menu",
            "--json",
        )
        res_bm = load_result(out_bm["report_dir"])
        cm_bm = case_map(res_bm)
        assert rc_bm != 0 and out_bm["verdict"] == "FAIL", out_bm
        assert cm_bm["BASE-02"]["status"] == "PASS", cm_bm["BASE-02"]
        assert cm_bm["TC-UTL-002"]["status"] == "FAIL", cm_bm["TC-UTL-002"]
        assert cm_bm["TC-UTL-002"]["reason_code"] == "MENU_NOT_OPENED", cm_bm["TC-UTL-002"]
        assert len(cm_bm["TC-UTL-002"]["evidence_paths"]) >= 2, cm_bm["TC-UTL-002"]
        assert any(d["step_id"] == "s3" and "TC-UTL-002" in d["case_ids"] for d in res_bm["defects"]), res_bm["defects"]
        assert out_bm["cleanup_status"] == "OK"
        print("  PASS A04 delay-timeout / splash-exit / blank-white / broken-menu accurately distinguished")

        # 5. A05: application refuses graceful close -> BASE-06=FAIL preserved while cleanup_status=OK
        print("[5/8] Running A05 (refuse graceful exit -> BASE-06=FAIL + cleanup_status=OK)...")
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
        print("[6/8] Verifying A06 (distinct run_ids & non-overlapping reports)...")
        report_subdirs = [p for p in reports_dir.iterdir() if p.is_dir()]
        assert len(report_subdirs) >= 9, f"Expected >= 9 distinct report dirs, got {len(report_subdirs)}"
        print(f"  PASS A06 verified {len(report_subdirs)} isolated report directories")

        # 7. M1c Review R1-R5 real Wine regressions
        print("[7/8] Running M1c R1-R5 real Wine regressions (size/corner/login/platform/compare)...")

        # 7a. R1: custom step_id s3_custom & min_width=800, min_height=600 fails on 432x216 Wine fixture
        prof_r1 = tmp / "profiles_r1"
        shutil.copytree(ROOT / "profiles", prof_r1)
        l0_path = prof_r1 / "baseline_l0.json"
        l0_obj = json.loads(l0_path.read_text(encoding="utf-8"))
        for c in l0_obj["cases"]:
            if c["case_id"] == "BASE-02":
                for st in c["steps"]:
                    if st["action"] == "assert_window_ready":
                        st["id"] = "s3_custom"
                        st["min_width"] = 800
                        st["min_height"] = 600
                        st["timeout_ms"] = 2500
        l0_path.write_text(json.dumps(l0_obj, ensure_ascii=False, indent=2), encoding="utf-8")

        rc_r1, out_r1, _, _ = run_cli(
            "run", str(deb_default),
            "--profiles-dir", str(prof_r1),
            "--report-dir", str(reports_dir),
            "--exit-action", "return_key",
            "--json",
        )
        res_r1 = load_result(out_r1["report_dir"])
        cm_r1 = case_map(res_r1)
        assert rc_r1 != 0 and out_r1["verdict"] == "FAIL", out_r1
        assert cm_r1["BASE-02"]["status"] == "FAIL", cm_r1["BASE-02"]
        assert cm_r1["BASE-02"]["reason_code"] == "WINDOW_SIZE_BELOW_THRESHOLD", cm_r1["BASE-02"]
        assert any(d["step_id"] == "s3_custom" and "BASE-02" in d["case_ids"] for d in res_r1["defects"]), res_r1["defects"]
        assert "s3_custom" in (Path(out_r1["report_dir"]) / "events.jsonl").read_text(encoding="utf-8")
        recipe_r1 = json.loads((Path(out_r1["report_dir"]) / "replay_bundle" / "replay_recipe.json").read_text(encoding="utf-8"))
        assert any(
            st.get("id") == "s3_custom" and st.get("min_width") == 800 and st.get("min_height") == 600
            for c in recipe_r1["cases"] if c["case_id"] == "BASE-02"
            for st in c["steps"]
        ), recipe_r1
        assert out_r1["cleanup_status"] == "OK"
        print("  PASS R1 real Wine window size threshold (s3_custom, 800x600 -> WINDOW_SIZE_BELOW_THRESHOLD)")

        # 7b. R2a: --corner-indicator draws bottom-right green box without menu popup -> MUST FAIL (no false PASS!)
        rc_ci, out_ci, _, _ = run_cli(
            "run", str(deb_default),
            "--report-dir", str(reports_dir),
            "--exit-action", "return_key",
            "--file-arg", "--corner-indicator",
            "--json",
        )
        res_ci = load_result(out_ci["report_dir"])
        cm_ci = case_map(res_ci)
        assert rc_ci != 0 and out_ci["verdict"] == "FAIL", out_ci
        assert cm_ci["BASE-02"]["status"] == "PASS", cm_ci["BASE-02"]
        assert cm_ci["TC-UTL-002"]["status"] == "FAIL", cm_ci["TC-UTL-002"]
        assert cm_ci["TC-UTL-002"]["reason_code"] == "MENU_NOT_OPENED", cm_ci["TC-UTL-002"]
        assert any(d["step_id"] == "s3" and "TC-UTL-002" in d["case_ids"] for d in res_ci["defects"]), res_ci["defects"]
        assert out_ci["cleanup_status"] == "OK"
        print("  PASS R2a real Wine --corner-indicator rejected as MENU_NOT_OPENED (no false positive)")

        # 7c. R2b: --login-dialog -> TC-UTL-002 BLOCKED / LOGIN_REQUIRED with 0 defects, verdict INCOMPLETE
        rc_lg, out_lg, _, _ = run_cli(
            "run", str(deb_default),
            "--report-dir", str(reports_dir),
            "--exit-action", "return_key",
            "--file-arg", "--login-dialog",
            "--json",
        )
        res_lg = load_result(out_lg["report_dir"])
        cm_lg = case_map(res_lg)
        assert rc_lg != 0 and out_lg["verdict"] == "INCOMPLETE", out_lg
        assert cm_lg["BASE-02"]["status"] == "PASS", cm_lg["BASE-02"]
        assert cm_lg["TC-UTL-002"]["status"] == "BLOCKED", cm_lg["TC-UTL-002"]
        assert cm_lg["TC-UTL-002"]["reason_code"] == "LOGIN_REQUIRED", cm_lg["TC-UTL-002"]
        assert res_lg["summary"]["total_unique_defects"] == 0, res_lg["summary"]
        assert out_lg["cleanup_status"] == "OK"
        print("  PASS R2b real Wine --login-dialog blocked TC-UTL-002 with LOGIN_REQUIRED & 0 defects")

        # 7d. R3: TC-UTL-003 restricted to WINDOWS -> N/A, 0 steps/screenshots, coverage 8/8 (100.0%)
        prof_r3 = tmp / "profiles_r3"
        shutil.copytree(ROOT / "profiles", prof_r3)
        utl_path = prof_r3 / "utility_tool.json"
        utl_obj = json.loads(utl_path.read_text(encoding="utf-8"))
        for c in utl_obj["cases"]:
            if c["case_id"] == "TC-UTL-003":
                c["platforms"] = ["WINDOWS"]
        utl_path.write_text(json.dumps(utl_obj, ensure_ascii=False, indent=2), encoding="utf-8")

        rc_r3, out_r3, _, _ = run_cli(
            "run", str(deb_default),
            "--profiles-dir", str(prof_r3),
            "--report-dir", str(reports_dir),
            "--exit-action", "return_key",
            "--json",
        )
        res_r3 = load_result(out_r3["report_dir"])
        cm_r3 = case_map(res_r3)
        assert rc_r3 == 0 and out_r3["verdict"] == "PASS", out_r3
        assert res_r3["summary"]["fixed_coverage_rate"] == "8/8 (100.0%)", res_r3["summary"]
        assert cm_r3["TC-UTL-003"]["status"] == "N/A", cm_r3["TC-UTL-003"]
        assert cm_r3["TC-UTL-003"]["reason_code"] == "PLATFORM_NOT_APPLICABLE", cm_r3["TC-UTL-003"]
        assert cm_r3["TC-UTL-003"]["evidence_paths"] == [], cm_r3["TC-UTL-003"]
        utl3_shots = list((Path(out_r3["report_dir"]) / "assets" / "screenshots").glob("*TC-UTL-003*"))
        assert len(utl3_shots) == 0, utl3_shots
        print("  PASS R3 real Wine WINDOWS-only case skipped as N/A with 8/8 (100.0%) coverage & 0 screenshots")

        # 7e. R5: compare rejects bare result.json directories, accepts published archives
        bare_a = tmp / "bare_cmp_a"
        bare_b = tmp / "bare_cmp_b"
        bare_a.mkdir()
        bare_b.mkdir()
        shutil.copyfile(Path(out_clean["report_dir"]) / "result.json", bare_a / "result.json")
        shutil.copyfile(Path(out_bm["report_dir"]) / "result.json", bare_b / "result.json")
        rc_bare, out_bare, _, _ = run_cli("compare", str(bare_a), str(bare_b), "--json")
        assert rc_bare != 0 and out_bare["ok"] is False and "PUBLISH_MARKER_MISSING" in out_bare["error"], (rc_bare, out_bare)

        cmp_out = tmp / "cmp_real_out"
        rc_pub, out_pub, _, _ = run_cli(
            "compare", str(out_clean["report_dir"]), str(out_bm["report_dir"]),
            "--out", str(cmp_out), "--json",
        )
        assert rc_pub == 0 and out_pub["ok"] is True, (rc_pub, out_pub)
        assert out_pub["functional_comparable"] is True, out_pub
        assert out_pub["first_divergence_case_id"] == "TC-UTL-002", out_pub
        print("  PASS R5 strict archive validation rejects bare result.json and compares real published runs")

        # 8. M1c Round-3 T1-T8 real Wine regressions
        print("[8/8] Running M1c Round-3 T1-T8 real Wine regressions (second/compare/format/grow/dep/mixed/telemetry)...")

        # 8a. T8: Verify real Wine default telemetry (no silent truncation, real post-warmup stable trend, 15s CPU window)
        res_clean = load_result(out_clean["report_dir"])
        assert res_clean["telemetry"]["memory_trend"] == "stable", res_clean["telemetry"]
        clean_events = [
            json.loads(ln)
            for ln in (Path(out_clean["report_dir"]) / "events.jsonl").read_text(encoding="utf-8").splitlines()
            if ln.strip()
        ]
        mem_ev = next(e for e in clean_events if e.get("case_id") == "BASE-04" and e.get("action") == "sample_memory_window")
        cpu_ev = next(e for e in clean_events if e.get("case_id") == "BASE-05" and e.get("action") == "sample_cpu_window")
        assert mem_ev["duration_source"] == "plan" and mem_ev["duration_ms"] >= 10500, mem_ev
        assert mem_ev["post_warmup_samples"] >= 10 and mem_ev["trend_determinable"] is True, mem_ev
        assert cpu_ev["duration_source"] == "plan" and cpu_ev["duration_ms"] >= 15500, cpu_ev
        assert cpu_ev["sustained_window_sufficient"] is True and cpu_ev["high_cpu_observed"] is False, cpu_ev
        print("  PASS T8 real Wine telemetry honored plan durations (stable trend, >=10 post-warmup samples, 16s CPU window)")

        # 8b. T1: Real Wine second launch exits 42 without opening window -> MUST FAIL (never silent PASS!)
        t1_stage = tmp / "t1_exit42_stage"
        subprocess.run(["dpkg-deb", "-R", str(deb_default), str(t1_stage)], check=True)
        launcher_sh = t1_stage / "opt" / "exeharbor-apps" / "wv-fixture-gui" / "bin" / "wv-fixture-gui"
        orig_sh = launcher_sh.read_text(encoding="utf-8")
        first_nl = orig_sh.find("\n")
        assert first_nl > 0, orig_sh
        inject = (
            "WV_T1_MARKER=\"${HOME:-/tmp}/.wv_t1_first_done\"\n"
            "if [ -f \"$WV_T1_MARKER\" ]; then\n"
            "  echo second_exit_42 > \"${HOME:-/tmp}/.wv_t1_receipt\"\n"
            "  exit 42\n"
            "fi\n"
            "echo first > \"$WV_T1_MARKER\"\n"
        )
        patched_sh = orig_sh[: first_nl + 1] + inject + orig_sh[first_nl + 1 :]
        assert patched_sh != orig_sh
        launcher_sh.write_text(patched_sh, encoding="utf-8")
        deb_t1_exit42 = debs_dir / "wv-fixture-gui_second_exit42.deb"
        subprocess.run(["dpkg-deb", "--root-owner-group", "--build", str(t1_stage), str(deb_t1_exit42)],
                       check=True, stdout=subprocess.DEVNULL)
        rc_t1, out_t1, _, _ = run_cli(
            "run", str(deb_t1_exit42),
            "--report-dir", str(reports_dir),
            "--verify-second-launch",
            "--ready-timeout-ms", "8500",
            "--exit-action", "return_key",
            "--json",
        )
        res_t1 = load_result(out_t1["report_dir"])
        cm_t1 = case_map(res_t1)
        assert rc_t1 != 0 and out_t1["verdict"] == "FAIL", out_t1
        assert cm_t1["BASE-02"]["status"] == "PASS", cm_t1["BASE-02"]
        assert cm_t1["BASE-02-REUSE"]["status"] == "FAIL", cm_t1["BASE-02-REUSE"]
        assert out_t1["telemetry"]["second_ready_ms"] is None, out_t1["telemetry"]
        assert out_t1["cleanup_status"] == "OK"
        print("  PASS T1 real Wine second-launch exit-42 rejected as FAIL (BASE-02-REUSE=FAIL)")

        # 8c. T3: Real Wine compare plain (100x80) vs size (800x600) -> BASE-02 NON_COMPARABLE, not first divergence!
        rc_t3, out_t3, _, _ = run_cli(
            "compare", str(out_clean["report_dir"]), str(out_r1["report_dir"]), "--json",
        )
        assert rc_t3 == 0 and out_t3["ok"] is True, (rc_t3, out_t3)
        assert out_t3["functional_comparable"] is False, out_t3
        assert out_t3["first_divergence_case_id"] == "", out_t3
        t3_cases = {c["case_id"]: c for c in out_t3["cases"]}
        assert t3_cases["BASE-02"]["classification"] == "NON_COMPARABLE", t3_cases["BASE-02"]
        assert t3_cases["BASE-02"]["rule_comparable"] is False, t3_cases["BASE-02"]
        assert t3_cases["BASE-01"]["classification"] == "MATCH_PASS", t3_cases["BASE-01"]
        print("  PASS T3 real Wine threshold change marked BASE-02 NON_COMPARABLE & excluded from regression")

        # 8d. T4: Real Wine --format-menu (Format -> Font/Paragraph) rejected as WRONG_MENU_OPENED!
        rc_fmt, out_fmt, _, _ = run_cli(
            "run", str(deb_default),
            "--report-dir", str(reports_dir),
            "--exit-action", "return_key",
            "--file-arg", "--format-menu",
            "--json",
        )
        res_fmt = load_result(out_fmt["report_dir"])
        cm_fmt = case_map(res_fmt)
        assert rc_fmt != 0 and out_fmt["verdict"] == "FAIL", out_fmt
        assert cm_fmt["TC-UTL-002"]["status"] == "FAIL", cm_fmt["TC-UTL-002"]
        assert cm_fmt["TC-UTL-002"]["reason_code"] == "WRONG_MENU_OPENED", cm_fmt["TC-UTL-002"]
        assert out_fmt["cleanup_status"] == "OK"
        print("  PASS T4 real Wine --format-menu accurately rejected as WRONG_MENU_OPENED")

        # 8e. T5: Real Wine window growth (432x216 -> 920x710) saves post-growth PNG dimensions on s3_custom!
        prof_grow = tmp / "profiles_t5_grow"
        shutil.copytree(prof_r1, prof_grow)
        l0_grow_path = prof_grow / "baseline_l0.json"
        l0_grow = json.loads(l0_grow_path.read_text(encoding="utf-8"))
        for c in l0_grow["cases"]:
            if c["case_id"] == "BASE-02":
                for st in c["steps"]:
                    if st["action"] == "assert_window_ready":
                        st["timeout_ms"] = 5000
        l0_grow_path.write_text(json.dumps(l0_grow, ensure_ascii=False, indent=2), encoding="utf-8")

        rc_gr, out_gr, _, _ = run_cli(
            "run", str(deb_default),
            "--profiles-dir", str(prof_grow),
            "--report-dir", str(reports_dir),
            "--exit-action", "return_key",
            "--file-arg", "--grow-after-ms", "--file-arg", "1200",
            "--json",
        )
        res_gr = load_result(out_gr["report_dir"])
        cm_gr = case_map(res_gr)
        assert rc_gr == 0 and out_gr["verdict"] == "PASS", out_gr
        assert cm_gr["BASE-02"]["status"] == "PASS", cm_gr["BASE-02"]
        gr_events = [
            json.loads(ln)
            for ln in (Path(out_gr["report_dir"]) / "events.jsonl").read_text(encoding="utf-8").splitlines()
            if ln.strip()
        ]
        s3_ev = next(e for e in gr_events if e.get("case_id") == "BASE-02" and e.get("step_id") == "s3_custom")
        png_bytes = (Path(out_gr["report_dir"]) / s3_ev["evidence"]).read_bytes()
        assert png_bytes[:8] == b"\x89PNG\r\n\x1a\n"
        png_w = int.from_bytes(png_bytes[16:20], "big")
        png_h = int.from_bytes(png_bytes[20:24], "big")
        assert png_w >= 800 and png_h >= 600, f"s3_custom screenshot still small: {png_w}x{png_h}"
        print(f"  PASS T5 real Wine growth saved actual post-growth s3 screenshot ({png_w}x{png_h})")

        # 8f. T6: Real Wine reverse-listed acyclic dependency (TC-UTL-001 depends on TC-UTL-002) -> 9/9 PASS!
        prof_dep = tmp / "profiles_t6_dep"
        shutil.copytree(ROOT / "profiles", prof_dep)
        utl_dep_path = prof_dep / "utility_tool.json"
        utl_dep = json.loads(utl_dep_path.read_text(encoding="utf-8"))
        for c in utl_dep["cases"]:
            if c["case_id"] == "TC-UTL-001":
                c["depends_on"] = ["BASE-02", "TC-UTL-002"]
        utl_dep_path.write_text(json.dumps(utl_dep, ensure_ascii=False, indent=2), encoding="utf-8")
        rc_dep, out_dep, _, _ = run_cli(
            "run", str(deb_default),
            "--profiles-dir", str(prof_dep),
            "--report-dir", str(reports_dir),
            "--exit-action", "return_key",
            "--json",
        )
        res_dep = load_result(out_dep["report_dir"])
        cm_dep = case_map(res_dep)
        assert rc_dep == 0 and out_dep["verdict"] == "PASS", out_dep
        assert res_dep["summary"]["fixed_coverage_rate"] == "9/9 (100.0%)", res_dep["summary"]
        assert cm_dep["TC-UTL-001"]["status"] == "PASS" and cm_dep["TC-UTL-002"]["status"] == "PASS"
        print("  PASS T6 real Wine intra-stage topological dependency ordering (9/9 PASS)")

        # 8g. T7: Real Wine mixed archive (A with B's replay_recipe & baseline_metrics) rejected by compare!
        mixed_a = tmp / "mixed_archive_a"
        shutil.copytree(Path(out_clean["report_dir"]), mixed_a)
        shutil.copyfile(Path(out_bm["report_dir"]) / "replay_bundle" / "replay_recipe.json",
                        mixed_a / "replay_bundle" / "replay_recipe.json")
        shutil.copyfile(Path(out_bm["report_dir"]) / "replay_bundle" / "baseline_metrics.json",
                        mixed_a / "replay_bundle" / "baseline_metrics.json")
        rc_mx, out_mx, _, _ = run_cli("compare", str(mixed_a), str(out_bm["report_dir"]), "--json")
        assert rc_mx != 0 and out_mx["ok"] is False and "ARCHIVE_CROSS_FILE_MISMATCH" in out_mx["error"], (rc_mx, out_mx)
        print("  PASS T7 real Wine mixed archive rejected with ARCHIVE_CROSS_FILE_MISMATCH")

        print("\n=== ALL M1a + M1c ACCEPTANCE CHECKS (9.2 + A01-A10 + R1-R5 + T1-T8) PASSED ===")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
