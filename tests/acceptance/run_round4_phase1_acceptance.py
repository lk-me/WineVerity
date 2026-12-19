#!/usr/bin/env python3
"""Real Wine 10.0 end-to-end acceptance for Round 4 Phase 1 (F1-F5, T3, T4, T7)."""

import http.server
import json
import shutil
import socketserver
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CLI = ROOT / "build" / "m1a" / "src" / "cli" / "wineverity-cli"
FIXTURE_EXE = ROOT / "build" / "fixtures" / "wv-fixture-gui-x86.exe"
DEB_BUILDER = ROOT / "tests" / "fixtures" / "build_test_deb.py"
PROFILES_DIR = ROOT / "profiles"


def run_cmd(cmd, check=True):
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if check and proc.returncode != 0:
        raise RuntimeError(
            f"Command failed (rc={proc.returncode}): {' '.join(map(str, cmd))}\n"
            f"STDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )
    return proc


def build_deb(out_dir: Path, pkg: str, extra_args: str = "") -> Path:
    cmd = [
        sys.executable, str(DEB_BUILDER),
        "--exe", str(FIXTURE_EXE),
        "--output-dir", str(out_dir),
        "--package", pkg,
        "--layout", "default",
    ]
    if extra_args:
        cmd += [f"--extra-args={extra_args}"]
    run_cmd(cmd)
    debs = sorted(out_dir.glob(f"{pkg}_*.deb"))
    assert debs, f"No deb produced for {pkg}"
    return debs[0]


def run_cli(deb: Path, reports_dir: Path, profile_id: str, extra_cli=None, profiles_dir=PROFILES_DIR):
    cmd = [
        str(CLI), "run", str(deb),
        "--profile", profile_id,
        "--profiles-dir", str(profiles_dir),
        "--report-dir", str(reports_dir),
        "--ready-timeout-ms", "15000",
        "--exit-timeout-ms", "10000",
        "--json",
    ]
    if extra_cli:
        cmd += extra_cli
    proc = run_cmd(cmd, check=False)
    if not proc.stdout.strip():
        raise RuntimeError(f"Empty stdout from CLI (rc={proc.returncode}), stderr:\n{proc.stderr}")
    data = json.loads(proc.stdout)
    report_dir = Path(data["report_dir"]) if data.get("report_dir") else None
    res = None
    cases = {}
    if report_dir and (report_dir / "result.json").is_file():
        res = json.loads((report_dir / "result.json").read_text(encoding="utf-8"))
        cases = {c["case_id"]: c for c in res.get("cases", [])}
    return proc.returncode, data, res, cases, report_dir


class MockAiServer:
    def __init__(self):
        self.ip2_replies = [
            json.dumps({
                "done": False,
                "case_name": "Verify responsive main window",
                "action": "assert_window_responsive",
                "severity": "P1",
            }),
            json.dumps({
                "done": False,
                "case_name": "Click Ping Action button",
                "action": "click",
                "mark_id": 1,
                "severity": "P2",
            }),
        ]
        self.ip2_idx = 0
        self.server = None
        self.thread = None
        self.url = ""

    def __enter__(self):
        outer = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def do_GET(self):
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.end_headers()
                self.wfile.write(json.dumps({"data": [{"id": "mock-vlm"}]}).encode("utf-8"))

            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(length).decode("utf-8", errors="ignore")
                if "IP-1" in body:
                    content = json.dumps({
                        "suggested_profile_id": "PROFILE_UTILITY_TOOL",
                        "suggested_login_gate": "NONE",
                        "candidate_cases": [],
                    })
                elif "IP-2" in body:
                    if outer.ip2_idx < len(outer.ip2_replies):
                        content = outer.ip2_replies[outer.ip2_idx]
                        outer.ip2_idx += 1
                    else:
                        content = json.dumps({"done": True})
                elif "IP-4" in body:
                    content = json.dumps({"findings": []})
                else:
                    content = json.dumps({
                        "summary": "ok",
                        "probable_causes": [],
                        "troubleshooting_steps": [],
                        "cited_evidence": [],
                    })
                resp = {"choices": [{"message": {"content": content}}]}
                raw = json.dumps(resp).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)

        self.server = socketserver.TCPServer(("127.0.0.1", 0), Handler)
        port = self.server.server_address[1]
        self.url = f"http://127.0.0.1:{port}/v1"
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        return self

    def __exit__(self, exc_type, exc, tb):
        if self.server:
            self.server.shutdown()
            self.server.server_close()


def main() -> int:
    assert CLI.is_file(), f"Missing CLI binary: {CLI}"
    assert FIXTURE_EXE.is_file(), f"Missing fixture exe: {FIXTURE_EXE}"

    with tempfile.TemporaryDirectory(prefix="wv-r4-p1-") as tmp:
        td = Path(tmp)

        # [1/7] F4 + R4: Real Wine Office positive (UI clipboard readback + close + filename verified) vs
        #       --no-reopen, --no-close --no-reopen (stale buffer!), --drop-first-copy (R4!), and --wrong-reopen
        print("[1/7] F4+R4: Real Wine Office positive + --no-reopen + --no-close --no-reopen + --drop-first-copy + --wrong-reopen...")
        deb_office_ok = build_deb(td / "deb-off-ok", "wv-r4-off-ok", "--office-editor")
        rc, _, res, cases, rep_off_ok = run_cli(deb_office_ok, td / "rep-off-ok", "PROFILE_OFFICE")
        assert rc == 0 and res["verdict"] == "CONDITIONAL_PASS", f"Office positive failed: {res['verdict']} {cases.get('TC-OFF-001')}"
        assert cases["TC-OFF-001"]["status"] == "PASS", cases["TC-OFF-001"]
        assert cases["TC-OFF-004"]["status"] == "BLOCKED", f"F6 BUG: TC-OFF-004 passed without baseline: {cases.get('TC-OFF-004')}"
        ok_close_evs = [
            json.loads(l) for l in (rep_off_ok / "events.jsonl").read_text(encoding="utf-8").splitlines()
            if l.strip() and json.loads(l).get("action") == "close_and_reopen_document"
        ]
        assert ok_close_evs and ok_close_evs[0].get("closed_state_verified") is True, ok_close_evs
        print(f"  PASS: Office UI readback verified (close_evidence={ {k: ok_close_evs[0].get(k) for k in ('closed_state_verified', 'post_close_title', 'post_reopen_title', 'reopen_state_changed', 'reopen_diff_ratio')} })")

        deb_office_noreopen = build_deb(td / "deb-off-nr", "wv-r4-off-nr", "--office-editor --no-reopen")
        rc, _, res, cases, _ = run_cli(deb_office_noreopen, td / "rep-off-nr", "PROFILE_OFFICE")
        assert rc != 0 and res["verdict"] == "FAIL", f"--no-reopen falsely passed: {res['verdict']} {cases.get('TC-OFF-001')}"
        assert cases["TC-OFF-001"]["status"] == "FAIL", cases["TC-OFF-001"]
        assert cases["TC-OFF-001"]["reason_code"] in ("DOCUMENT_NOT_REOPENED_IN_UI", "UI_READBACK_TOKEN_MISMATCH"), cases["TC-OFF-001"]
        print(f"  PASS: --no-reopen caught as FAIL ({cases['TC-OFF-001']['reason_code']})")

        deb_office_stale = build_deb(td / "deb-off-stale", "wv-r4-off-stale", "--office-editor --no-close --no-reopen")
        rc, _, res, cases, _ = run_cli(deb_office_stale, td / "rep-off-stale", "PROFILE_OFFICE")
        assert rc != 0 and res["verdict"] == "FAIL", f"R4 stale buffer falsely passed: {res['verdict']} {cases.get('TC-OFF-001')}"
        assert cases["TC-OFF-001"]["status"] == "FAIL", cases["TC-OFF-001"]
        assert cases["TC-OFF-001"]["reason_code"] == "DOCUMENT_CLOSE_NOT_VERIFIED", cases["TC-OFF-001"]
        print(f"  PASS: R4 --no-close --no-reopen stale buffer caught as FAIL ({cases['TC-OFF-001']['reason_code']})")

        # R4 Round 6 counter-example: --no-close --no-reopen --drop-first-copy (first Ctrl+C ignored, sentinel unchanged!)
        deb_office_dropcopy = build_deb(
            td / "deb-off-dropcopy", "wv-r4-off-dropcopy",
            "--office-editor --no-close --no-reopen --drop-first-copy",
        )
        rc, _, res, cases, rep_dropcopy = run_cli(deb_office_dropcopy, td / "rep-off-dropcopy", "PROFILE_OFFICE")
        assert rc != 0 and res["verdict"] != "PASS", f"R4 --drop-first-copy falsely passed: {res['verdict']} {cases.get('TC-OFF-001')}"
        assert cases["TC-OFF-001"]["status"] in ("BLOCKED", "FAIL"), cases["TC-OFF-001"]
        assert cases["TC-OFF-001"]["reason_code"] in ("CLOSE_STATE_UNOBSERVABLE", "DOCUMENT_CLOSE_NOT_VERIFIED"), cases["TC-OFF-001"]
        dc_evs = [
            json.loads(l) for l in (rep_dropcopy / "events.jsonl").read_text(encoding="utf-8").splitlines()
            if l.strip() and json.loads(l).get("action") == "close_and_reopen_document"
        ]
        print(
            f"  PASS: R4 --no-close --no-reopen --drop-first-copy caught as {cases['TC-OFF-001']['status']} "
            f"({cases['TC-OFF-001']['reason_code']}, close_evidence="
            f"{ {k: dc_evs[0].get(k) for k in ('close_probe_status', 'title_changed_after_close', 'closed_state_verified', 'pre_close_title', 'post_close_title')} if dc_evs else {} })"
        )

        deb_office_wrong = build_deb(td / "deb-off-wrong", "wv-r4-off-wrong", "--office-editor --wrong-reopen")
        rc, _, res, cases, _ = run_cli(deb_office_wrong, td / "rep-off-wrong", "PROFILE_OFFICE")
        assert rc != 0 and res["verdict"] == "FAIL", f"R4 --wrong-reopen falsely passed: {res['verdict']} {cases.get('TC-OFF-001')}"
        assert cases["TC-OFF-001"]["status"] == "FAIL", cases["TC-OFF-001"]
        assert cases["TC-OFF-001"]["reason_code"] in ("WRONG_DOCUMENT_REOPENED", "UI_READBACK_TOKEN_MISMATCH"), cases["TC-OFF-001"]
        print(f"  PASS: R4 --wrong-reopen caught as FAIL ({cases['TC-OFF-001']['reason_code']})")

        # [2/7] T4: Real Wine --profile-menu (Pro[file] / Re[new] membership) MUST fail WRONG_MENU_OPENED
        print("[2/7] T4: Real Wine --profile-menu substring trap MUST fail WRONG_MENU_OPENED...")
        deb_prof_menu = build_deb(td / "deb-prof-menu", "wv-r4-profmenu", "--profile-menu")
        rc, _, res, cases, _ = run_cli(deb_prof_menu, td / "rep-prof-menu", "PROFILE_UTILITY_TOOL")
        assert rc != 0 and res["verdict"] == "FAIL", f"--profile-menu falsely passed: {res['verdict']} {cases.get('TC-UTL-002')}"
        assert cases["TC-UTL-002"]["status"] == "FAIL", cases["TC-UTL-002"]
        assert cases["TC-UTL-002"]["reason_code"] == "WRONG_MENU_OPENED", cases["TC-UTL-002"]
        print("  PASS: --profile-menu caught as FAIL (WRONG_MENU_OPENED)")

        # [3/7] F5a: Typo profile PROFILE_OFFCIE rejected loudly
        print("[3/7] F5a: Typo --profile PROFILE_OFFCIE rejected with UNKNOWN_PROFILE...")
        deb_util = build_deb(td / "deb-util", "wv-r4-util")
        rc, data, res, _, _ = run_cli(deb_util, td / "rep-typo", "PROFILE_OFFCIE")
        assert rc != 0, f"Typo profile should exit non-zero: {data}"
        assert res["run_status"] == "BLOCKED", res["run_status"]
        assert any("UNKNOWN_PROFILE" in w or "PROFILE_OFFCIE" in w for w in res.get("warnings", [])), res.get("warnings")
        print("  PASS: PROFILE_OFFCIE blocked cleanly without falling back to 6/6 L0")

        # [4/7] F5b: Real Wine --login-dialog on PROFILE_OFFICE -> LOGIN_REQUIRED, 0 defects
        print("[4/7] F5b: Real Wine --login-dialog on PROFILE_OFFICE -> BLOCKED/LOGIN_REQUIRED, 0 defects...")
        deb_login = build_deb(td / "deb-login", "wv-r4-login", "--login-dialog")
        rc, _, res, cases, _ = run_cli(deb_login, td / "rep-login", "PROFILE_OFFICE")
        assert cases["TC-OFF-001"]["status"] == "BLOCKED", cases["TC-OFF-001"]
        assert cases["TC-OFF-001"]["reason_code"] == "LOGIN_REQUIRED", cases["TC-OFF-001"]
        assert res["summary"]["total_unique_defects"] == 0, res["summary"]
        assert res["verdict"] == "INCOMPLETE", res["verdict"]
        print("  PASS: Login gate blocked office business cases cleanly with 0 defects")

        # [5/7] F3 + R9: Real Wine HIGH + --export-dynamic-profile -> AI OFF LOW replay on SHIFTED buttons PASS
        print("[5/7] F3+R9: Real Wine HIGH -> export dynamic profile -> AI OFF LOW semantic relocation on --shift-buttons...")
        prof_low = td / "profiles_low"
        prof_low.mkdir(parents=True)
        for jf in PROFILES_DIR.glob("*.json"):
            shutil.copy2(jf, prof_low / jf.name)
        exported_prof = prof_low / "apps" / "r4" / "exported_util.json"
        with MockAiServer() as ai:
            rc, _, res_h, cases_h, rep_h = run_cli(
                deb_util, td / "rep-high", "PROFILE_UTILITY_TOOL",
                extra_cli=[
                    "--intensity", "HIGH",
                    "--ai",
                    "--ai-endpoint", ai.url,
                    "--ai-model", "mock-vlm",
                    "--max-explore-depth", "2",
                    "--export-dynamic-profile", str(exported_prof),
                ],
            )
        assert rc == 0 and res_h["verdict"] == "CONDITIONAL_PASS", f"HIGH failed: {res_h['verdict']} {cases_h}"
        assert exported_prof.is_file(), "Exported dynamic profile not written"
        resp_dyn_ids = [cid for cid in cases_h if cid.startswith("TC-AI-RESP-")]
        clk_dyn_ids = [cid for cid in cases_h if cid.startswith("TC-AI-CLK-")]
        assert len(resp_dyn_ids) == 1 and len(clk_dyn_ids) == 1, f"Unexpected dynamic IDs: {list(cases_h.keys())}"
        resp_id, clk_id = resp_dyn_ids[0], clk_dyn_ids[0]
        assert cases_h[resp_id]["status"] == "DISPATCHED_UNVERIFIED", f"Item#1 BUG: health-only AI case passed: {cases_h[resp_id]}"
        assert cases_h[clk_id]["status"] == "PASS", cases_h[clk_id]
        # Check responsive dynamic case ran assert_window_responsive in events.jsonl
        ev_lines = [json.loads(l) for l in (rep_h / "events.jsonl").read_text(encoding="utf-8").splitlines() if l.strip()]
        assert any(e.get("case_id") == resp_id and e.get("action") == "assert_window_responsive" for e in ev_lines), \
            f"{resp_id} did not execute assert_window_responsive"

        # Replay exported dynamic profile in AI-OFF LOW mode on a deb whose buttons are SHIFTED!
        deb_util_shifted = build_deb(td / "deb-util-shift", "wv-r4-util", "--shift-buttons")
        rc_l, _, res_l, cases_l, rep_l = run_cli(
            deb_util_shifted, td / "rep-low-replay", "PROFILE_UTILITY_TOOL_DYNAMIC_EXPORT",
            profiles_dir=prof_low,
        )
        assert rc_l == 0 and res_l["verdict"] == "PASS", f"LOW replay on shifted buttons failed: {res_l}"
        assert resp_id not in cases_l, f"Item#1: unverified {resp_id} should not be exported into PASS dynamic profile!"
        assert cases_l[clk_id]["status"] == "PASS", cases_l[clk_id]
        low_evs = [json.loads(l) for l in (rep_l / "events.jsonl").read_text(encoding="utf-8").splitlines() if l.strip()]
        clk_evs = [e for e in low_evs if e.get("case_id") == clk_id and e.get("action") == "click"]
        assert clk_evs and clk_evs[0].get("relocated_via_probe") is True, clk_evs
        assert clk_evs[0].get("post_click_responsive") is True, clk_evs
        assert clk_evs[0].get("post_click_ping_status") == "passed", clk_evs
        assert clk_evs[0].get("effect_verification_scope") == "business_assertion", clk_evs
        assert clk_evs[0].get("title_changed") is True, clk_evs
        assert clk_evs[0].get("y", 0) > 260, f"Expected shifted button y>260, got: {clk_evs[0]}"
        print(f"  PASS: Exported semantic dynamic profile ({resp_id}, {clk_id}) relocated & passed on --shift-buttons under AI-OFF LOW mode")

        # R9 Round 6 counter-example: Same exported LOW profile on --shift-buttons --noop-ping MUST FAIL!
        deb_util_noop = build_deb(td / "deb-util-noop", "wv-r4-util", "--shift-buttons --noop-ping")
        rc_noop, _, res_noop, cases_noop, _ = run_cli(
            deb_util_noop, td / "rep-low-noop", "PROFILE_UTILITY_TOOL_DYNAMIC_EXPORT",
            profiles_dir=prof_low,
        )
        assert rc_noop != 0 and res_noop["verdict"] == "FAIL", f"R9 BUG: --noop-ping falsely passed: {res_noop}"
        assert cases_noop[clk_id]["status"] == "FAIL", cases_noop[clk_id]
        assert cases_noop[clk_id]["reason_code"] == "CLICK_NO_OBSERVABLE_EFFECT", cases_noop[clk_id]
        print(f"  PASS: R9 --shift-buttons --noop-ping caught as FAIL ({cases_noop[clk_id]['reason_code']})")

        # [6/7] T3: Real Wine --ready-timeout-ms 15000 vs 150 compare -> BASE-02 NON_COMPARABLE
        print("[6/7] T3: Real Wine --ready-timeout-ms 15000 vs 150 compare -> BASE-02 NON_COMPARABLE...")
        rcA, _, resA, _, repA = run_cli(deb_util, td / "rep-t3-a", "PROFILE_UTILITY_TOOL")
        assert rcA == 0 and resA["verdict"] == "PASS"
        # Override timeout to 150ms explicitly
        cmd_b = [
            str(CLI), "run", str(deb_util),
            "--profile", "PROFILE_UTILITY_TOOL",
            "--profiles-dir", str(PROFILES_DIR),
            "--report-dir", str(td / "rep-t3-b"),
            "--ready-timeout-ms", "150",
            "--exit-timeout-ms", "10000",
            "--json",
        ]
        proc_b = run_cmd(cmd_b, check=False)
        repB = Path(json.loads(proc_b.stdout)["report_dir"])
        cmp_out = td / "cmp-t3"
        cmp_proc = run_cmd([str(CLI), "compare", str(repA), str(repB), "--out", str(cmp_out), "--json"])
        cmp_json = json.loads(cmp_proc.stdout)
        base02 = [c for c in cmp_json["cases"] if c["case_id"] == "BASE-02"][0]
        assert base02["classification"] == "NON_COMPARABLE", base02
        assert cmp_json.get("first_divergence_case_id") != "BASE-02", cmp_json
        print("  PASS: Runtime timeout override materialized and marked BASE-02 NON_COMPARABLE")

        # [7/7] T7: Deleting declared evidence from valid archive MUST be rejected by compare
        print("[7/7] T7: Deleting declared evidence from archive rejected with ARCHIVE_EVIDENCE_MISSING...")
        corrupted = td / "rep-t7-corrupted"
        shutil.copytree(repA, corrupted)
        (corrupted / "events.jsonl").unlink()
        t7_proc = run_cmd([str(CLI), "compare", str(repA), str(corrupted), "--out", str(td / "cmp-t7"), "--json"], check=False)
        assert t7_proc.returncode != 0, f"Compare unexpectedly succeeded on deleted events.jsonl: {t7_proc.stdout}"
        assert "ARCHIVE_EVIDENCE_MISSING" in (t7_proc.stdout + t7_proc.stderr) or "Missing declared evidence" in (t7_proc.stdout + t7_proc.stderr), \
            t7_proc.stdout + t7_proc.stderr
        print("  PASS: ArchiveValidator rejected corrupted archive with missing declared evidence")

    print("\nALL 7 REAL WINE 10.0 ROUND-4 PHASE-1 ACCEPTANCE CHECKS PASSED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
