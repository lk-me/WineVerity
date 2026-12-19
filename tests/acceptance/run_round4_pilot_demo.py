#!/usr/bin/env python3
"""
Round 5 End-to-End Closed-Loop Pilot Demonstration on Real Wine 10.0:
  Scope (explicitly declared):
    - Dual-button Utility Win32 fixture (Ping Action + Second Action) + Office Editor Win32 fixture
    - Real Wine 10.0 + Xvfb + local mock AI server (NOT real WPS, NOT real cloud LLM, NOT native Windows)
  Full closed-loop flow verified:
    1. Read & review extracted spec (spec-extract -> review -> spec-sync -> spec-check -> run using SAME spec, R8)
    2. Full HIGH stress runs for dual-button Utility & Office -> archive -> approve + reject FAIL approval (R1, R3, R5)
    3. Bounded diagnostic +relay,+timestamp on normal AND fixed stress recipes with CLOCK_MONOTONIC TC-* attribution (R7)
    4. Change-driven select-regression: mixed uncovered escalation (user32+dwrite) + dynamic consumption of selection (R6)
    5. Run selected native Wine-format C unit tests on real Wine 10.0
    6. Offline fixed stress replay (AI OFF, including --shift-buttons relocation) + scoped compare --cases (R2, R3, R5)
    7. Inject real-Wine stress hang regression (--hang-after-clicks) -> prove DIVERGED_B_FAIL blocks release gate (R2)
"""

import http.server
import json
import os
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
WINE_NATIVE_SCRIPT = ROOT / "tests" / "wine_native" / "build_and_run_wine_tests.sh"


def run_cmd(cmd, check=True, extra_env=None):
    env = None
    if extra_env:
        env = dict(os.environ)
        env.update(extra_env)
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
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


class MinimalMockAiServer:
    def __init__(self, profile_id: str):
        self.profile_id = profile_id
        self.server = None
        self.thread = None
        self.url = ""

    def __enter__(self):
        profile_id = self.profile_id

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
                        "suggested_profile_id": profile_id,
                        "suggested_login_gate": "NONE",
                        "candidate_cases": [],
                    })
                elif "IP-2" in body:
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
                raw = json.dumps({"choices": [{"message": {"content": content}}]}).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)

        self.server = socketserver.TCPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self.server.server_address[1]}/v1"
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        return self

    def __exit__(self, exc_type, exc, tb):
        if self.server:
            self.server.shutdown()
            self.server.server_close()


def main() -> int:
    assert CLI.is_file(), f"Missing CLI: {CLI}"
    assert FIXTURE_EXE.is_file(), f"Missing fixture: {FIXTURE_EXE}"

    print("=== WineVerity Round 6 Closed-Loop Pilot (Real Wine 10.0 + Win32 Dual-Button Utility & Office Fixtures) ===")

    with tempfile.TemporaryDirectory(prefix="wv-r5-pilot-") as tmp:
        td = Path(tmp)
        repo_root = td / "regression_repo"

        # Build pilot packages (dual-button Utility + Office Editor fixture — NOT claiming real WPS!)
        deb_util = build_deb(td / "deb-util", "wv-pilot-util")
        deb_office = build_deb(td / "deb-office", "wv-pilot-office", "--office-editor")
        deb_unrelated = build_deb(td / "deb-acme", "acme-calculator")

        # ------------------------------------------------------------------
        # Stage 1 (R8): Extract -> Review -> Sync -> Check -> Run using SAME reviewed spec
        # ------------------------------------------------------------------
        print("[1/7] R8: Product spec extract -> review -> spec-sync -> spec-check (same reviewed spec used in run)...")
        office_doc_md = td / "office_fixture_spec.md"
        office_doc_md.write_text(
            "# WineVerity Office Fixture Specification\n"
            "版本: 1.0.0\n\n"
            "### [P0] 新建保存关闭重开回读中文文档\n"
            "- 操作: Ctrl+N 新建、输入中文唯一标记、Ctrl+S 保存 .docx、Ctrl+W 关闭、Ctrl+O 重开\n"
            "- 预期: 关闭后旧内容失效，重开目标文件并在磁盘与编辑器 UI 中读回同一标记\n"
            "- 禁止: 禁止旧编辑区残留冒充重开成功\n\n"
            "### [P2] 导出 PDF 文档\n"
            "- 操作: Ctrl+E 导出 PDF 文件\n"
            "- 预期: 导出 PDF 非空且包含有效 %PDF- 文件头\n",
            encoding="utf-8",
        )
        extracted_office_req = td / "office_fixture_requirements.json"
        extracted_cases = td / "office_draft_cases.json"
        ex_proc = run_cmd([
            str(CLI), "spec-extract", str(office_doc_md),
            "--app", "wv-pilot-office", "--entry", "wv-pilot-office",
            "--profile", "PROFILE_OFFICE",
            "--profiles-dir", str(PROFILES_DIR),
            "--out", str(extracted_office_req),
            "--draft-cases-out", str(extracted_cases),
            "--json",
        ])
        ex_json = json.loads(ex_proc.stdout)
        assert ex_json["ok"] and ex_json["draft_cases_count"] == 2, ex_json

        # Human-review simulation: confirm extracted requirements and link them to EXACT PROFILE_OFFICE cases
        # R8: PDF export is TC-OFF-003 (NOT TC-OFF-002 Undo/Redo!)
        reviewed_office_spec = json.loads(extracted_office_req.read_text(encoding="utf-8"))
        req_doc_id = reviewed_office_spec["requirements"][0]["req_id"]
        req_pdf_id = reviewed_office_spec["requirements"][1]["req_id"]
        reviewed_office_spec["requirements"][0]["review_status"] = "confirmed"
        reviewed_office_spec["requirements"][0]["mapped_case_ids"] = ["TC-OFF-001"]
        reviewed_office_spec["requirements"][1]["review_status"] = "confirmed"
        reviewed_office_spec["requirements"][1]["mapped_case_ids"] = ["TC-OFF-003"]
        reviewed_office_req = td / "office_fixture_requirements.reviewed.json"
        reviewed_office_req.write_text(json.dumps(reviewed_office_spec, indent=2, ensure_ascii=False), encoding="utf-8")

        # Verify spec-sync marks ONLY affected requirements pending_review when doc changes
        office_doc_v2 = td / "office_fixture_spec_v2.md"
        office_doc_v2.write_text(
            office_doc_md.read_text(encoding="utf-8").replace("导出 PDF 非空", "导出 PDF 必须包含书签与有效 %PDF- 文件头"),
            encoding="utf-8",
        )
        sync_json = json.loads(run_cmd([
            str(CLI), "spec-sync", str(reviewed_office_req),
            "--doc", str(office_doc_v2), "--json"
        ]).stdout)
        assert sync_json["ok"] and sync_json["affected_count"] == 1, sync_json
        assert sync_json["affected_requirement_ids"] == [req_pdf_id], sync_json

        # spec-check using the SAME reviewed spec that will be passed to `run`
        sc_json = json.loads(run_cmd([
            str(CLI), "spec-check", str(deb_office),
            "--profile", "PROFILE_OFFICE",
            "--requirements", str(reviewed_office_req),
            "--profiles-dir", str(PROFILES_DIR),
            "--json",
        ]).stdout)
        assert sc_json["ok"] and sc_json["spec_loaded"] and sc_json["product_identity_matched"] and sc_json["product_version_matched"], sc_json
        assert sorted(sc_json["confirmed_covered_ids"]) == sorted([req_doc_id, req_pdf_id]), sc_json
        assert sorted(sc_json["planned_linked_ids"]) == sorted([req_doc_id, req_pdf_id]), sc_json

        # R8 negative 1: unrelated product (acme-calculator) on PROFILE_UTILITY_TOOL MUST NOT auto-attach utility_fixture spec!
        sc_acme = json.loads(run_cmd([
            str(CLI), "spec-check", str(deb_unrelated),
            "--profile", "PROFILE_UTILITY_TOOL",
            "--profiles-dir", str(PROFILES_DIR),
            "--json",
        ]).stdout)
        assert sc_acme["ok"] and sc_acme["spec_loaded"] is False, f"R8 leak: acme-calculator auto-attached spec: {sc_acme}"

        # R8 negative 2: EXPLICITLY passing wrong-product utility_fixture spec against acme-calculator -> 0 confirmed_covered!
        sc_acme_explicit = json.loads(run_cmd([
            str(CLI), "spec-check", str(deb_unrelated),
            "--profile", "PROFILE_UTILITY_TOOL",
            "--requirements", str(PROFILES_DIR / "apps" / "utility_fixture" / "main" / "requirements.json"),
            "--profiles-dir", str(PROFILES_DIR),
            "--json",
        ]).stdout)
        assert sc_acme_explicit["ok"] and sc_acme_explicit["product_identity_matched"] is False, sc_acme_explicit
        assert sc_acme_explicit["confirmed_covered_ids"] == [], sc_acme_explicit

        # R8 negative 3 (Real Wine): --corrupt-pdf fails TC-OFF-003 (INVALID_PDF_HEADER) -> req_pdf_id MUST NOT be in executed_passed_ids!
        deb_office_corrupt_pdf = build_deb(td / "deb-office-corrupt-pdf", "wv-pilot-office", "--office-editor --corrupt-pdf")
        p_corrupt_pdf = run_cmd([
            str(CLI), "run", str(deb_office_corrupt_pdf),
            "--profile", "PROFILE_OFFICE",
            "--requirements", str(reviewed_office_req),
            "--profiles-dir", str(PROFILES_DIR),
            "--report-dir", str(td / "reports-office-corrupt-pdf"),
            "--ready-timeout-ms", "15000", "--exit-timeout-ms", "10000",
            "--json",
        ], check=False)
        corrupt_out = json.loads(p_corrupt_pdf.stdout)
        assert p_corrupt_pdf.returncode != 0 and corrupt_out["verdict"] == "FAIL", corrupt_out
        corrupt_res = json.loads((Path(corrupt_out["report_dir"]) / "result.json").read_text(encoding="utf-8"))
        corrupt_cases = {c["case_id"]: c for c in corrupt_res["cases"]}
        assert corrupt_cases["TC-OFF-003"]["status"] == "FAIL" and corrupt_cases["TC-OFF-003"]["reason_code"] == "INVALID_PDF_HEADER", corrupt_cases["TC-OFF-003"]
        corrupt_passed_reqs = corrupt_res["plan"]["requirements_coverage"].get("executed_passed_ids", [])
        assert req_doc_id in corrupt_passed_reqs and req_pdf_id not in corrupt_passed_reqs, \
            f"R8 BUG: Corrupt PDF still marked {req_pdf_id} in executed_passed_ids={corrupt_passed_reqs}!"
        print(
            f"  PASS: R8 reviewed spec verified (exact_ids={[req_doc_id, req_pdf_id]}, "
            f"sync_affected=[{req_pdf_id}], wrong_spec_blocked=True, corrupt_pdf_excluded={req_pdf_id})"
        )

        # ------------------------------------------------------------------
        # Stage 2 (R1, R3, R5): Dual-Button Utility & Office HIGH -> Archive -> Approve + R1 Negative
        # ------------------------------------------------------------------
        print("[2/7] R1+R3+R5: Real Wine HIGH runs (dual-button Utility + Office) -> archive & approve...")
        with MinimalMockAiServer("PROFILE_UTILITY_TOOL") as ai:
            p_util = run_cmd([
                str(CLI), "run", str(deb_util),
                "--profile", "PROFILE_UTILITY_TOOL",
                "--requirements", str(PROFILES_DIR / "apps" / "utility_fixture" / "main" / "requirements.json"),
                "--profiles-dir", str(PROFILES_DIR),
                "--report-dir", str(td / "reports-util"),
                "--intensity", "HIGH", "--ai",
                "--ai-endpoint", ai.url, "--ai-model", "mock-vlm", "--max-explore-depth", "1",
                "--ready-timeout-ms", "15000", "--exit-timeout-ms", "10000",
                "--json",
            ])
        util_out = json.loads(p_util.stdout)
        assert util_out["verdict"] == "PASS", util_out
        util_rep = Path(util_out["report_dir"])
        util_res_json = json.loads((util_rep / "result.json").read_text(encoding="utf-8"))
        util_cov = util_res_json["plan"]["requirements_coverage"]
        assert len(util_cov.get("executed_passed_ids", [])) >= 2, util_cov
        util_stress = json.loads((util_rep / "replay_bundle" / "stress_result.json").read_text(encoding="utf-8"))
        util_recipe_raw = json.loads((util_rep / "replay_bundle" / "stress_recipe.json").read_text(encoding="utf-8"))
        assert util_recipe_raw["audit_status"] == "candidate_stress_recipe", util_recipe_raw
        u_step = util_stress["steps"][0]
        assert u_step["dispatched_count"] <= u_step["planned_count"], f"R3 runaway: {u_step}"
        assert u_step["dispatched_count"] >= u_step["min_required_count"], u_step
        per_target_list = u_step.get("per_target_counts", [])
        per_target = {t["name"]: t for t in per_target_list}
        assert "Ping Action" in per_target and "Second Action" in per_target, f"R5 missing dual buttons: {per_target_list}"
        assert per_target["Ping Action"]["dispatched_count"] >= per_target["Ping Action"]["min_required_count"], per_target_list
        assert per_target["Second Action"]["dispatched_count"] >= per_target["Second Action"]["min_required_count"], per_target_list
        assert per_target["Ping Action"]["dispatched_count"] <= per_target["Ping Action"]["planned_count"], per_target_list
        assert per_target["Second Action"]["dispatched_count"] <= per_target["Second Action"]["planned_count"], per_target_list
        normal_calls = (util_rep / "replay_bundle" / "wine_calls.jsonl").read_text(encoding="utf-8")
        assert '"evidence_status":"not_collected"' in normal_calls, normal_calls

        arch_util = json.loads(run_cmd([
            str(CLI), "archive-regression", str(util_rep), "--repo", str(repo_root), "--json"
        ]).stdout)
        assert arch_util["ok"], arch_util
        run_cmd([
            str(CLI), "approve-baseline", arch_util["archived_run_dir"],
            "--repo", str(repo_root), "--note", "Approved dual-button utility baseline", "--json"
        ])
        ptr_file = Path(arch_util["archived_run_dir"]).parent / "approved_baseline.json"
        ptr_before = json.loads(ptr_file.read_text(encoding="utf-8"))

        # R1 Negative on Real Wine: --profile-menu FAIL run can be archived, MUST be rejected by approve-baseline!
        deb_util_badmenu = build_deb(td / "deb-util-badmenu", "wv-pilot-util", "--profile-menu")
        p_bad = run_cmd([
            str(CLI), "run", str(deb_util_badmenu),
            "--profile", "PROFILE_UTILITY_TOOL",
            "--profiles-dir", str(PROFILES_DIR),
            "--report-dir", str(td / "reports-util-badmenu"),
            "--ready-timeout-ms", "15000", "--exit-timeout-ms", "10000",
            "--json",
        ], check=False)
        bad_out = json.loads(p_bad.stdout)
        assert bad_out["verdict"] == "FAIL", bad_out
        arch_bad = json.loads(run_cmd([
            str(CLI), "archive-regression", bad_out["report_dir"],
            "--repo", str(repo_root), "--change", "injected_profile_menu_fail", "--json"
        ]).stdout)
        assert arch_bad["ok"] and arch_bad["preserved_existing_approved_baseline"] is True, arch_bad
        ap_bad = run_cmd([
            str(CLI), "approve-baseline", arch_bad["archived_run_dir"],
            "--repo", str(repo_root), "--note", "must fail", "--json"
        ], check=False)
        assert ap_bad.returncode != 0, f"R1 BUG: FAIL run was approved! {ap_bad.stdout}"
        ptr_after = json.loads(ptr_file.read_text(encoding="utf-8"))
        assert ptr_after["run_id"] == ptr_before["run_id"] == util_out["run_id"], f"R1 BUG: pointer overwritten: {ptr_after}"
        assert ptr_after["approved_recipe_sha256"] == ptr_before["approved_recipe_sha256"], ptr_after
        print(
            f"  R1 POINTER CHECK: before_run_id={ptr_before['run_id']} sha={ptr_before['approved_recipe_sha256'][:12]} "
            f"-> rejected_fail_run={bad_out['run_id']} -> after_run_id={ptr_after['run_id']} sha={ptr_after['approved_recipe_sha256'][:12]}"
        )

        # R2 Negative on Real Wine: Compare two --profile-menu FAIL runs with mixed BASE-02 (MATCH_PASS) + TC-UTL-002 (MATCH_FAIL)
        p_bad2 = run_cmd([
            str(CLI), "run", str(deb_util_badmenu),
            "--profile", "PROFILE_UTILITY_TOOL",
            "--profiles-dir", str(PROFILES_DIR),
            "--report-dir", str(td / "reports-util-badmenu-2"),
            "--ready-timeout-ms", "15000", "--exit-timeout-ms", "10000",
            "--json",
        ], check=False)
        bad2_out = json.loads(p_bad2.stdout)
        assert bad2_out["verdict"] == "FAIL", bad2_out
        cmp_mixed_fail = json.loads(run_cmd([
            str(CLI), "compare", bad_out["report_dir"], bad2_out["report_dir"],
            "--cases", "BASE-02,TC-UTL-002",
            "--out", str(td / "cmp-mixed-fail"),
            "--json",
        ]).stdout)
        assert cmp_mixed_fail["ok"], cmp_mixed_fail
        assert cmp_mixed_fail["regression_gate_passed"] is False, f"R2 BUG: mixed MATCH_PASS+MATCH_FAIL passed gate: {cmp_mixed_fail}"
        assert cmp_mixed_fail.get("common_fail_cases") == ["TC-UTL-002"], cmp_mixed_fail
        print(
            f"  R2 MIXED-FAIL CHECK: per_case={ {c['case_id']: c['classification'] for c in cmp_mixed_fail['cases']} }, "
            f"common_fail_cases={cmp_mixed_fail['common_fail_cases']}, gate_passed={cmp_mixed_fail['regression_gate_passed']}"
        )

        # R5 Negative on Real Wine: Strip app_id/entry_id/recipe_sha256 from approved recipe and try cross-app replay -> 0 dispatch BLOCKED!
        stripped_rec = json.loads(Path(ptr_after["approved_recipe_path"]).read_text(encoding="utf-8"))
        for k in ("app_id", "entry_id", "recipe_sha256"):
            stripped_rec.pop(k, None)
        stripped_rec_path = td / "stripped_bad_recipe.json"
        stripped_rec_path.write_text(json.dumps(stripped_rec, indent=2), encoding="utf-8")
        p_strip = run_cmd([
            str(CLI), "replay-stress", str(stripped_rec_path), str(deb_unrelated),
            "--profiles-dir", str(PROFILES_DIR),
            "--report-dir", str(td / "reports-stripped-bad-recipe"),
            "--ready-timeout-ms", "15000", "--exit-timeout-ms", "10000",
            "--json",
        ], check=False)
        strip_out = json.loads(p_strip.stdout)
        assert p_strip.returncode != 0 and strip_out.get("verdict") != "PASS", f"R5 BUG: Stripped recipe ran! {strip_out}"
        assert strip_out.get("stress_steps", []) == [], f"R5 BUG: Stripped recipe dispatched stress! {strip_out}"
        print(
            f"  R5 BAD-RECIPE ZERO-DISPATCH CHECK: rc={p_strip.returncode}, verdict={strip_out.get('verdict')}, "
            f"run_status={strip_out.get('run_status')}, stress_steps={len(strip_out.get('stress_steps', []))}"
        )

        # Prepare F6 real sample document + captured visual baseline for wv-pilot-office fixture
        # (Stage 1 already proved TC-OFF-004 is BLOCKED when sample/baseline is missing!)
        assert corrupt_cases["TC-OFF-004"]["status"] == "BLOCKED", f"F6 BUG: TC-OFF-004 passed without baseline: {corrupt_cases['TC-OFF-004']}"
        pilot_profiles = td / "pilot_profiles"
        shutil.copytree(PROFILES_DIR, pilot_profiles)
        (pilot_profiles / "samples").mkdir(parents=True, exist_ok=True)
        (pilot_profiles / "needles").mkdir(parents=True, exist_ok=True)
        (pilot_profiles / "samples" / "office_chart_sample.docx").write_bytes(b"PK\x03\x04WineVerityF6SampleDocx")
        shutil.copy2(
            Path(corrupt_out["report_dir"]) / "assets" / "screenshots" / "base02_ready_s3.png",
            pilot_profiles / "needles" / "office_render_baseline_96dpi.png",
        )

        with MinimalMockAiServer("PROFILE_OFFICE") as ai:
            p_off = run_cmd([
                str(CLI), "run", str(deb_office),
                "--profile", "PROFILE_OFFICE",
                "--requirements", str(reviewed_office_req),
                "--profiles-dir", str(pilot_profiles),
                "--report-dir", str(td / "reports-office"),
                "--intensity", "HIGH", "--ai",
                "--ai-endpoint", ai.url, "--ai-model", "mock-vlm", "--max-explore-depth", "1",
                "--ready-timeout-ms", "15000", "--exit-timeout-ms", "10000",
                "--json",
            ])
        off_out = json.loads(p_off.stdout)
        assert off_out["verdict"] == "PASS", off_out
        off_rep = Path(off_out["report_dir"])
        off_res_json = json.loads((off_rep / "result.json").read_text(encoding="utf-8"))
        off_cases_map = {c["case_id"]: c for c in off_res_json["cases"]}
        assert off_cases_map["TC-OFF-004"]["status"] == "PASS", off_cases_map["TC-OFF-004"]
        off_passed_reqs = off_res_json["plan"]["requirements_coverage"].get("executed_passed_ids", [])
        assert sorted(off_passed_reqs) == sorted([req_doc_id, req_pdf_id]), off_passed_reqs
        off_stress = json.loads((off_rep / "replay_bundle" / "stress_result.json").read_text(encoding="utf-8"))
        o_step = off_stress["steps"][0]
        assert o_step["dispatched_count"] <= o_step["planned_count"], f"R3 runaway: {o_step}"
        assert o_step["dispatched_count"] >= o_step["min_required_count"], o_step

        arch_off = json.loads(run_cmd([
            str(CLI), "archive-regression", str(off_rep), "--repo", str(repo_root), "--json"
        ]).stdout)
        assert arch_off["ok"], arch_off
        run_cmd([
            str(CLI), "approve-baseline", arch_off["archived_run_dir"],
            "--repo", str(repo_root), "--note", "Approved office fixture B01+stress baseline", "--json"
        ])
        print(
            f"  PASS: Baselines approved (Utility: {u_step['dispatched_count']}/{u_step['planned_count']} "
            f"per_target={per_target}; Office: {o_step['dispatched_count']}/{o_step['planned_count']}; "
            f"R1 rejected FAIL approval)"
        )

        # ------------------------------------------------------------------
        # Stage 3 (R7): Bounded Diagnostic +relay,+timestamp on BOTH Normal & Fixed Stress Recipes
        # ------------------------------------------------------------------
        print("[3/7] R7: Bounded diagnostic +relay,+timestamp (normal + fixed stress recipes) with TC-* attribution...")
        p_util_tr = run_cmd([
            str(CLI), "run", str(deb_util),
            "--profile", "PROFILE_UTILITY_TOOL",
            "--requirements", str(PROFILES_DIR / "apps" / "utility_fixture" / "main" / "requirements.json"),
            "--profiles-dir", str(PROFILES_DIR),
            "--report-dir", str(td / "reports-util-trace"),
            "--trace-wine-api", "--trace-modules", "user32",
            "--change", "diagnostic_relay_user32_low",
            "--ready-timeout-ms", "20000", "--exit-timeout-ms", "10000",
            "--json",
        ])
        util_tr_rep = Path(json.loads(p_util_tr.stdout)["report_dir"])
        util_wt = json.loads((util_tr_rep / "replay_bundle" / "wine_tests.json").read_text(encoding="utf-8"))
        assert util_wt["observation_status"] == "observed", util_wt
        assert util_wt.get("trace_scan_stats", {}).get("monotonic_clock_aligned") is True, util_wt.get("trace_scan_stats")
        util_tc_links = [cid for t in util_wt["tests"] for cid in t.get("linked_case_ids", []) if cid.startswith("TC-")]
        assert "TC-UTL-002" in util_tc_links, f"R7: TC-UTL-002 not attributed in diagnostic trace: {util_wt}"
        for t in util_wt["tests"]:
            assert t["windows_baseline_status"] == "unverified_on_native_windows"
            assert t["defect_classification"] != "confirmed_wine_compat_bug"
            assert t["minimal_repro_extracted"] is False

        # Also run diagnostic +relay on the approved FIXED STRESS RECIPE for Utility (R7 requirement!)
        util_approved_ptr = json.loads((Path(arch_util["archived_run_dir"]).parent / "approved_baseline.json").read_text(encoding="utf-8"))
        util_approved_rec = json.loads(Path(util_approved_ptr["approved_recipe_path"]).read_text(encoding="utf-8"))
        assert util_approved_rec["audit_status"] == "approved_fixed_recipe", util_approved_rec
        p_util_st_tr = run_cmd([
            str(CLI), "replay-stress", util_approved_ptr["approved_recipe_path"], str(deb_util),
            "--profiles-dir", str(PROFILES_DIR),
            "--report-dir", str(td / "reports-util-stress-trace"),
            "--trace-wine-api", "--trace-modules", "user32",
            "--change", "diagnostic_relay_user32_stress",
            "--ready-timeout-ms", "20000", "--exit-timeout-ms", "10000",
            "--json",
        ])
        util_st_tr_rep = Path(json.loads(p_util_st_tr.stdout)["report_dir"])
        util_st_wt = json.loads((util_st_tr_rep / "replay_bundle" / "wine_tests.json").read_text(encoding="utf-8"))
        util_st_tc_links = [cid for t in util_st_wt["tests"] for cid in t.get("linked_case_ids", []) if cid.startswith("TC-")]
        assert "TC-UTL-004" in util_st_tc_links, f"R7: TC-UTL-004 stress not attributed: {util_st_wt}"

        arch_util_tr = json.loads(run_cmd([
            str(CLI), "archive-regression", str(util_tr_rep),
            "--repo", str(repo_root), "--change", "diagnostic_relay_user32_low", "--json"
        ]).stdout)
        assert arch_util_tr["preserved_existing_approved_baseline"] is True, arch_util_tr
        run_cmd([
            str(CLI), "archive-regression", str(util_st_tr_rep),
            "--repo", str(repo_root), "--change", "diagnostic_relay_user32_stress", "--json"
        ])

        # Diagnostic trace on Office (kernel32/kernelbase for TC-OFF-001 + user32 on fixed stress TC-OFF-005)
        p_off_tr = run_cmd([
            str(CLI), "run", str(deb_office),
            "--profile", "PROFILE_OFFICE",
            "--requirements", str(reviewed_office_req),
            "--profiles-dir", str(pilot_profiles),
            "--report-dir", str(td / "reports-off-trace"),
            "--trace-wine-api", "--trace-modules", "kernel32,kernelbase",
            "--change", "diagnostic_relay_kernel32",
            "--ready-timeout-ms", "20000", "--exit-timeout-ms", "10000",
            "--json",
        ])
        off_tr_rep = Path(json.loads(p_off_tr.stdout)["report_dir"])
        off_wt = json.loads((off_tr_rep / "replay_bundle" / "wine_tests.json").read_text(encoding="utf-8"))
        assert off_wt["observation_status"] == "observed", off_wt
        off_tc_links = [cid for t in off_wt["tests"] for cid in t.get("linked_case_ids", []) if cid.startswith("TC-")]
        assert "TC-OFF-001" in off_tc_links, f"R7: TC-OFF-001 not attributed in diagnostic trace: {off_wt}"
        arch_off_tr = json.loads(run_cmd([
            str(CLI), "archive-regression", str(off_tr_rep),
            "--repo", str(repo_root), "--change", "diagnostic_relay_kernel32", "--json"
        ]).stdout)
        assert arch_off_tr["preserved_existing_approved_baseline"] is True, arch_off_tr

        # R7 Round 6: Also run diagnostic +relay on the approved OFFICE FIXED STRESS RECIPE (user32 -> TC-OFF-005)
        off_approved_ptr = json.loads((Path(arch_off["archived_run_dir"]).parent / "approved_baseline.json").read_text(encoding="utf-8"))
        p_off_st_tr = run_cmd([
            str(CLI), "replay-stress", off_approved_ptr["approved_recipe_path"], str(deb_office),
            "--profiles-dir", str(PROFILES_DIR),
            "--report-dir", str(td / "reports-off-stress-trace"),
            "--trace-wine-api", "--trace-modules", "user32",
            "--change", "diagnostic_relay_user32_office_stress",
            "--ready-timeout-ms", "20000", "--exit-timeout-ms", "10000",
            "--json",
        ])
        off_st_tr_rep = Path(json.loads(p_off_st_tr.stdout)["report_dir"])
        off_st_wt = json.loads((off_st_tr_rep / "replay_bundle" / "wine_tests.json").read_text(encoding="utf-8"))
        assert off_st_wt.get("trace_scan_stats", {}).get("monotonic_clock_aligned") is True, off_st_wt.get("trace_scan_stats")
        off_st_tc_links = [cid for t in off_st_wt["tests"] for cid in t.get("linked_case_ids", []) if cid.startswith("TC-")]
        assert "TC-OFF-005" in off_st_tc_links, f"R7: TC-OFF-005 office stress not attributed: {off_st_wt}"
        run_cmd([
            str(CLI), "archive-regression", str(off_st_tr_rep),
            "--repo", str(repo_root), "--change", "diagnostic_relay_user32_office_stress", "--json"
        ])

        # Diagnostic runs MUST be excluded from performance baseline AND refused by approve-baseline (R1 + R7)
        cmp_tr = json.loads(run_cmd([
            str(CLI), "compare", arch_util["archived_run_dir"], arch_util_tr["archived_run_dir"], "--json"
        ]).stdout)
        assert cmp_tr["performance_comparable"] is False, cmp_tr
        assert "DIAGNOSTIC_TRACE_TIMING_EXCLUDED" in cmp_tr["performance_non_comparable_reason"], cmp_tr
        ap_diag = run_cmd([
            str(CLI), "approve-baseline", arch_util_tr["archived_run_dir"],
            "--repo", str(repo_root), "--note", "diag must fail", "--json"
        ], check=False)
        assert ap_diag.returncode != 0, "R1/R7 BUG: Diagnostic trace run was approved as baseline!"
        print(
            f"  PASS: R7 monotonic-aligned +relay attributed concrete business cases "
            f"(util_low={sorted(set(util_tc_links))}, util_stress={sorted(set(util_st_tc_links))}, "
            f"off_low={sorted(set(off_tc_links))}, off_stress={sorted(set(off_st_tc_links))})"
        )

        # ------------------------------------------------------------------
        # Stage 4 (R6): Change-Driven Selection (Mixed Uncovered + Single-Module + Multi-Module)
        # ------------------------------------------------------------------
        print("[4/7] R6: select-regression mixed uncovered (user32+dwrite), single-module (user32), & multi-module (user32+kernel32)...")
        sel_mixed = json.loads(run_cmd([
            str(CLI), "select-regression",
            "--repo", str(repo_root),
            "--changed-files", "dlls/user32/menu.c,dlls/dwrite/font.c",
            "--json",
        ]).stdout)
        assert sel_mixed["ok"] and sel_mixed["escalation_required"] is True, sel_mixed
        assert "dwrite" in sel_mixed.get("uncovered_modules", []), sel_mixed

        sel_single = json.loads(run_cmd([
            str(CLI), "select-regression",
            "--repo", str(repo_root),
            "--changed-files", "dlls/user32/menu.c",
            "--json",
        ]).stdout)
        assert sel_single["ok"] and sel_single["affected_wine_modules"] == ["user32"], sel_single
        single_local_c = [p for p in sel_single["wine_c_tests"] if p.startswith("tests/wine_native/")]
        assert single_local_c == ["tests/wine_native/user32_menu_focus_test.c"], f"R6 BUG: single-module selected extra C tests: {single_local_c}"

        sel = json.loads(run_cmd([
            str(CLI), "select-regression",
            "--repo", str(repo_root),
            "--changed-files", "dlls/user32/menu.c,dlls/kernel32/file.c",
            "--json",
        ]).stdout)
        assert sel["ok"], sel
        assert "user32" in sel["affected_wine_modules"] and "kernel32" in sel["affected_wine_modules"], sel
        selected_baselines = sel.get("selected_approved_baselines", [])
        assert len(selected_baselines) >= 2, f"Expected >=2 selected_approved_baselines: {sel}"
        print(
            f"  PASS: Mixed user32+dwrite escalated (uncovered={sel_mixed['uncovered_modules']}); "
            f"single user32 selected ONLY {single_local_c}; "
            f"user32+kernel32 selected {len(sel['wine_c_tests'])} Wine C test entries & "
            f"{len(selected_baselines)} approved baseline recipes dynamically"
        )

        # ------------------------------------------------------------------
        # Stage 5 (R6): Execute ONLY Dynamically Selected Native Wine-Format C Unit Tests!
        # ------------------------------------------------------------------
        print("[5/7] Phase 4+R6: Running ONLY selected local Wine C unit tests on real Wine 10.0...")
        wt_single_proc = run_cmd([str(WINE_NATIVE_SCRIPT), str(td / "wine_native_single"), *single_local_c])
        assert "EXECUTED_WINE_C_TEST=user32_menu_focus_test.exe" in wt_single_proc.stdout, wt_single_proc.stdout
        assert "EXECUTED_WINE_C_TEST=kernel32_doc_roundtrip_test.exe" not in wt_single_proc.stdout, wt_single_proc.stdout
        assert "0failures" in wt_single_proc.stdout.replace(" ", ""), wt_single_proc.stdout

        local_c_tests = [p for p in sel["wine_c_tests"] if p.startswith("tests/wine_native/")]
        assert "tests/wine_native/user32_menu_focus_test.c" in local_c_tests, local_c_tests
        assert "tests/wine_native/kernel32_doc_roundtrip_test.c" in local_c_tests, local_c_tests
        wt_proc = run_cmd([str(WINE_NATIVE_SCRIPT), str(td / "wine_native_multi"), *local_c_tests])
        assert "EXECUTED_WINE_C_TEST=user32_menu_focus_test.exe" in wt_proc.stdout, wt_proc.stdout
        assert "EXECUTED_WINE_C_TEST=kernel32_doc_roundtrip_test.exe" in wt_proc.stdout, wt_proc.stdout
        assert "0failures" in wt_proc.stdout.replace(" ", ""), wt_proc.stdout
        print(f"  PASS: Single-module ran ONLY user32_menu_focus_test.exe; multi-module ran {local_c_tests} with 0 failures")

        # ------------------------------------------------------------------
        # Stage 6 (R2, R3, R5): Dynamically Replay Selected Approved Recipes & Scoped Compare
        # ------------------------------------------------------------------
        print("[6/7] R2+R3+R5: Offline replay-stress from select-regression outputs + shifted-button relocation + scoped compare...")
        deb_by_app = {
            "wv-pilot-util": deb_util,
            "wv-pilot-office": deb_office,
        }
        approved_util_dir = None
        approved_util_recipe = None
        approved_util_sha = None

        for sb in selected_baselines:
            app_id = sb["app_id"]
            assert app_id in deb_by_app, f"Unexpected selected app_id={app_id}"
            target_deb = deb_by_app[app_id]
            recipe_path = sb["approved_recipe_path"]
            recipe_sha = sb["approved_recipe_sha256"]
            base_dir = sb["approved_run_dir"]
            target_cases = sb["target_case_ids"]
            assert target_cases, f"No target_case_ids in selected_approved_baseline: {sb}"
            if app_id == "wv-pilot-util":
                approved_util_dir = base_dir
                approved_util_recipe = recipe_path
                approved_util_sha = recipe_sha

            # Shift both utility buttons at runtime (same .deb payload SHA-256!) to prove semantic relocation
            replay_env = {"WV_FIXTURE_SHIFT_BUTTONS": "1"} if app_id == "wv-pilot-util" else None
            rep_p = run_cmd([
                str(CLI), "replay-stress", recipe_path, str(target_deb),
                "--expected-recipe-sha256", recipe_sha,
                "--profiles-dir", str(PROFILES_DIR),
                "--report-dir", str(td / f"replay-{app_id}"),
                "--ready-timeout-ms", "15000", "--exit-timeout-ms", "10000",
                "--change", "post_fix_fixed_stress_replay",
                "--json",
            ], extra_env=replay_env)
            rep = json.loads(rep_p.stdout)
            assert rep["verdict"] == "PASS", rep
            assert rep["execution_mode"] == "fixed_stress_replay", rep
            step0 = rep["stress_steps"][0]
            assert step0["dispatched_count"] <= step0["planned_count"], f"R3 runaway in replay: {step0}"
            assert step0["dispatched_count"] >= step0["min_required_count"], step0
            if app_id == "wv-pilot-util":
                pt = {t["name"]: t for t in step0.get("per_target_counts", [])}
                assert "Ping Action" in pt and "Second Action" in pt, f"R5 BUG: missing dual buttons in replay: {step0}"
                assert pt["Ping Action"]["dispatched_count"] >= pt["Ping Action"]["min_required_count"], pt
                assert pt["Second Action"]["dispatched_count"] >= pt["Second Action"]["min_required_count"], pt
                assert pt["Ping Action"]["dispatched_count"] <= pt["Ping Action"]["planned_count"], pt
                assert pt["Second Action"]["dispatched_count"] <= pt["Second Action"]["planned_count"], pt

            cmp = json.loads(run_cmd([
                str(CLI), "compare", base_dir, rep["report_dir"],
                "--cases", ",".join(target_cases),
                "--out", str(td / f"cmp-{app_id}"),
                "--json",
            ]).stdout)
            assert cmp["ok"], cmp
            assert cmp["regression_gate_passed"] is True, f"R2 BUG: valid replay failed gate: {cmp}"
            assert cmp["functional_comparable"] is True, cmp
            for tc_id in target_cases:
                matches = [c for c in cmp["cases"] if c["case_id"] == tc_id]
                assert len(matches) == 1, f"Missing target case {tc_id} in compare"
                assert matches[0]["rule_comparable"] is True, matches[0]
                assert matches[0]["classification"] == "MATCH_PASS", matches[0]
            print(
                f"  PASS [{app_id}]: planned={step0['planned_count']}, actual={step0['dispatched_count']}, "
                f"per_target={step0.get('per_target_counts', {})}, "
                f"cases={target_cases} -> MATCH_PASS (rule_comparable=True, gate_passed=True)"
            )

        # ------------------------------------------------------------------
        # Stage 7 (R2): Inject Real-Wine Stress Hang Regression & Prove Release Gate Blocks It!
        # ------------------------------------------------------------------
        print("[7/7] R2: Inject real-Wine stress hang (WV_FIXTURE_HANG_AFTER_CLICKS=18) -> prove DIVERGED_B_FAIL blocks release...")
        assert approved_util_dir and approved_util_recipe and approved_util_sha
        reg_p = run_cmd([
            str(CLI), "replay-stress", approved_util_recipe, str(deb_util),
            "--expected-recipe-sha256", approved_util_sha,
            "--profiles-dir", str(PROFILES_DIR),
            "--report-dir", str(td / "replay-util-regressed"),
            "--ready-timeout-ms", "15000", "--exit-timeout-ms", "10000",
            "--change", "injected_stress_hang_regression",
            "--json",
        ], check=False, extra_env={"WV_FIXTURE_HANG_AFTER_CLICKS": "18"})
        reg_out = json.loads(reg_p.stdout)
        assert reg_p.returncode != 0 and reg_out["verdict"] == "FAIL", f"Injected hang did not FAIL: {reg_out}"

        cmp_reg = json.loads(run_cmd([
            str(CLI), "compare", approved_util_dir, reg_out["report_dir"],
            "--cases", "TC-UTL-004",
            "--out", str(td / "cmp-util-regressed"),
            "--json",
        ]).stdout)
        assert cmp_reg["ok"], cmp_reg
        utl4 = [c for c in cmp_reg["cases"] if c["case_id"] == "TC-UTL-004"][0]
        assert utl4["rule_comparable"] is True, f"R2 BUG: regressed TC-UTL-004 became NON_COMPARABLE: {utl4}"
        assert utl4["classification"] == "DIVERGED_B_FAIL", utl4
        assert cmp_reg["first_divergence_case_id"] == "TC-UTL-004", cmp_reg
        assert cmp_reg["regression_gate_passed"] is False, f"R2 BUG: release gate failed to block DIVERGED_B_FAIL: {cmp_reg}"
        print(
            f"  PASS: Injected stress hang caught as {utl4['classification']} "
            f"(rule_comparable=True, first_divergence={cmp_reg['first_divergence_case_id']}, "
            f"regression_gate_passed=False -> RELEASE BLOCKED!)"
        )

    print("\nALL 7 ROUND-6 CLOSED-LOOP PILOT STAGES PASSED ON REAL WINE 10.0!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
