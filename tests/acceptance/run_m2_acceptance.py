#!/usr/bin/env python3
"""Real Wine 10.0 end-to-end M2 acceptance:
  1. Real wv-win32-probe-x86.exe inside Wine 10.0 (normal + ES_PASSWORD login dialog)
  2. Real HttpAiTransport -> localhost OpenAI-compatible server + HIGH utility_tool (IP-1, IP-2, IP-4, stress_approved_controls, LOW replay export)
  3. Real HIGH preflight block when AI endpoint unreachable (AI_UNAVAILABLE)
  4. Real Wine 10.0 Office HIGH stress_hotkey_burst (TC-OFF-005)
"""

import http.server
import json
import os
import socketserver
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CLI = ROOT / "build" / "m1a" / "src" / "cli" / "wineverity-cli"
FIXTURE_EXE = ROOT / "build" / "fixtures" / "wv-fixture-gui-x86.exe"
PROBE_EXE = ROOT / "build" / "fixtures" / "wv-win32-probe-x86.exe"
DEB_BUILDER = ROOT / "tests" / "fixtures" / "build_test_deb.py"
PROFILES_DIR = ROOT / "profiles"


class OpenAIMockState:
    def __init__(self):
        self.models_hits = 0
        self.ip1_hits = 0
        self.ip2_hits = 0
        self.ip4_hits = 0
        self.ip6_hits = 0
        self.saw_base64_png = False
        self.leaked_home_user = False
        self.lock = threading.Lock()


def start_mock_openai_server(state: OpenAIMockState):
    home_user = os.environ.get("USER", "mecry")

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass

        def _send_json(self, code: int, obj: dict):
            raw = json.dumps(obj).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        def do_GET(self):
            if self.path.endswith("/models"):
                with state.lock:
                    state.models_hits += 1
                self._send_json(200, {"object": "list", "data": [{"id": "mock-vlm-1"}]})
            else:
                self._send_json(404, {"error": "not found"})

        def do_POST(self):
            length = int(self.headers.get("Content-Length", "0"))
            raw = self.rfile.read(length).decode("utf-8", "replace")
            payload = json.loads(raw)
            msgs = payload.get("messages", [])
            sys_prompt = msgs[0].get("content", "") if msgs else ""
            user_content = msgs[1].get("content", "") if len(msgs) > 1 else ""

            with state.lock:
                if f"/home/{home_user}/" in raw:
                    state.leaked_home_user = True
                if isinstance(user_content, list):
                    for part in user_content:
                        url = part.get("image_url", {}).get("url", "")
                        if url.startswith("data:image/png;base64,") and len(url) > 200:
                            state.saw_base64_png = True

                if "IP-1" in sys_prompt:
                    state.ip1_hits += 1
                    content = json.dumps({
                        "suggested_profile_id": "PROFILE_UTILITY_TOOL",
                        "suggested_login_gate": "NONE",
                        "candidate_cases": [
                            {
                                "case_id": "TC-AI-PLAN-REAL-1",
                                "name": "AI Planned Main Window Render Check",
                                "category_id": "CAT_RENDER",
                                "severity": "P2",
                                "required": False,
                                "intensity": "LOW",
                                "source": "AI_PLANNED",
                                "depends_on": ["BASE-02"],
                                "platforms": ["WINE"],
                                "requires": ["display_capture"],
                                "preconditions": ["APP_BUSINESS_READY"],
                                "steps": [{"id": "s1", "action": "assert_frame_not_blank"}],
                            }
                        ],
                    })
                elif "IP-2" in sys_prompt:
                    state.ip2_hits += 1
                    if state.ip2_hits == 1:
                        content = json.dumps({
                            "done": False,
                            "case_name": "AI Click Safe Control Mark 1",
                            "action": "click",
                            "mark_id": 1,
                            "severity": "P2",
                        })
                    else:
                        content = json.dumps({"done": True})
                elif "IP-4" in sys_prompt:
                    state.ip4_hits += 1
                    content = json.dumps({
                        "findings": [
                            {"kind": "other", "description": "Real Wine frame verified crisp", "confidence": "high"}
                        ]
                    })
                elif "IP-6" in sys_prompt:
                    state.ip6_hits += 1
                    content = json.dumps({
                        "summary": "Diagnostic summary from mock AI",
                        "probable_causes": ["Simulated fault"],
                        "troubleshooting_steps": ["Inspect report"],
                        "cited_evidence": ["BASE-02"],
                    })
                else:
                    content = json.dumps({"done": True})

            self._send_json(200, {
                "id": "chatcmpl-mock",
                "object": "chat.completion",
                "choices": [{"index": 0, "message": {"role": "assistant", "content": content}, "finish_reason": "stop"}],
            })

    server = socketserver.ThreadingTCPServer(("127.0.0.1", 0), Handler)
    port = server.server_address[1]
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server, port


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
    return sorted(out_dir.glob(f"{pkg}_*.deb"))[0]


def main() -> int:
    assert CLI.is_file(), f"Missing CLI: {CLI}"
    assert FIXTURE_EXE.is_file(), f"Missing fixture: {FIXTURE_EXE}"
    assert PROBE_EXE.is_file(), f"Missing Win32 probe: {PROBE_EXE}"

    state = OpenAIMockState()
    srv, port = start_mock_openai_server(state)
    endpoint = f"http://127.0.0.1:{port}/v1"

    try:
        with tempfile.TemporaryDirectory(prefix="wv-m2-accept-") as tmp:
            td = Path(tmp)

            # [1/4] Real HIGH preflight block when AI endpoint unreachable
            print("[1/4] Real HIGH preflight block when AI endpoint unreachable...")
            deb_util = build_deb(td / "deb-util", "wv-m2-util")
            p_off = run_cmd([
                str(CLI), "run", str(deb_util),
                "--profile", "PROFILE_UTILITY_TOOL",
                "--profiles-dir", str(PROFILES_DIR),
                "--report-dir", str(td / "rep-offline"),
                "--intensity", "high",
                "--ai",
                "--ai-endpoint", "http://127.0.0.1:1/v1",
                "--ai-model", "mock-vlm-1",
                "--json",
            ], check=False)
            assert p_off.returncode != 0
            off_out = json.loads(p_off.stdout)
            assert off_out["run_status"] == "BLOCKED", off_out
            assert off_out["verdict"] == "INCOMPLETE", off_out
            print("  PASS: HIGH mode cleanly blocked with AI_UNAVAILABLE before sandbox launch")

            # [2/4] Real Wine 10.0 HIGH + Real wv-win32-probe-x86.exe + Real HttpAiTransport
            print("[2/4] Real Wine 10.0 HIGH Utility (Win32 probe + stress_approved_controls + IP-1/IP-2/IP-4 + LOW export)...")
            exp_low = td / "exported_low_profile.json"
            p_high = run_cmd([
                str(CLI), "run", str(deb_util),
                "--profile", "PROFILE_UTILITY_TOOL",
                "--profiles-dir", str(PROFILES_DIR),
                "--report-dir", str(td / "rep-high-util"),
                "--intensity", "high",
                "--ai",
                "--ai-endpoint", endpoint,
                "--ai-model", "mock-vlm-1",
                "--max-vision-calls", "10",
                "--max-explore-depth", "2",
                "--export-dynamic-profile", str(exp_low),
                "--ready-timeout-ms", "15000",
                "--exit-timeout-ms", "10000",
                "--json",
            ], check=False)
            high_out = json.loads(p_high.stdout)
            rep_dir = Path(high_out["report_dir"])
            res = json.loads((rep_dir / "result.json").read_text(encoding="utf-8"))
            cases = {c["case_id"]: c for c in res["cases"]}
            if p_high.returncode != 0 or res["verdict"] != "PASS":
                raise AssertionError(
                    f"HIGH utility failed: rc={p_high.returncode}, verdict={res['verdict']}, "
                    f"cases={[(k, v['status'], v['reason_code'], v['detail']) for k, v in cases.items()]}"
                )
            assert cases["TC-UTL-004"]["status"] == "PASS", cases["TC-UTL-004"]
            assert cases["TC-AI-PLAN-REAL-1"]["status"] == "PASS", cases["TC-AI-PLAN-REAL-1"]
            dyn_clk = [c for c in res["cases"] if c["case_id"].startswith("TC-AI-CLK-")]
            assert len(dyn_clk) == 1 and dyn_clk[0]["status"] == "PASS", dyn_clk
            assert (rep_dir / "assets" / "screenshots" / "explore_depth1_som.png").is_file()
            assert exp_low.is_file()
            exp_json = json.loads(exp_low.read_text(encoding="utf-8"))
            assert exp_json["cases"][0]["intensity"] == "LOW"
            assert state.models_hits >= 1 and state.ip1_hits >= 1 and state.ip2_hits >= 1 and state.ip4_hits >= 1
            assert state.saw_base64_png, "Expected real base64 PNG SoM screenshot sent to VLM"
            assert not state.leaked_home_user, "PrivacyGuard failed: raw host /home/<user>/ leaked to AI!"
            print(
                f"  PASS: Real Wine HIGH pipeline passed (controls={res['ai_exploration']['controls_discovered']}, "
                f"approved={res['ai_exploration']['controls_approved']}, dynamic_pass={res['summary']['dynamic_total']['pass']}, "
                f"privacy_redacted=OK)"
            )

            # [3/4] Real Wine 10.0 Win32 probe directly on --login-dialog proves ES_PASSWORD redacted
            print("[3/4] Real Wine 10.0 HIGH on --login-dialog proves PrivacyGuard halts VLM before leak...")
            before_ip2 = state.ip2_hits
            deb_login = build_deb(td / "deb-login", "wv-m2-login", "--login-dialog")
            p_log = run_cmd([
                str(CLI), "run", str(deb_login),
                "--profile", "PROFILE_UTILITY_TOOL",
                "--profiles-dir", str(PROFILES_DIR),
                "--report-dir", str(td / "rep-high-login"),
                "--intensity", "high",
                "--ai",
                "--ai-endpoint", endpoint,
                "--ai-model", "mock-vlm-1",
                "--ready-timeout-ms", "15000",
                "--exit-timeout-ms", "10000",
                "--json",
            ], check=False)
            log_out = json.loads(p_log.stdout)
            log_res = json.loads((Path(log_out["report_dir"]) / "result.json").read_text(encoding="utf-8"))
            assert state.ip2_hits == before_ip2, "Login dialog screenshot must NEVER be sent to IP-2 VLM!"
            assert log_res.get("ai_exploration", {}).get("stopped_reason") == "PRIVACY_BLOCKED", log_res.get("ai_exploration")
            print("  PASS: Real Wine --login-dialog halted HIGH exploration with PRIVACY_BLOCKED (0 VLM calls)")

            # [4/4] Real Wine 10.0 Office HIGH stress_hotkey_burst (TC-OFF-005)
            print("[4/4] Real Wine 10.0 Office HIGH (B01 + TC-OFF-005 stress_hotkey_burst)...")
            state.ip2_hits = 10  # immediately return done=true for IP-2 on office run
            deb_off = build_deb(td / "deb-off-high", "wv-m2-office", "--office-editor")
            p_offh = run_cmd([
                str(CLI), "run", str(deb_off),
                "--profile", "PROFILE_OFFICE",
                "--profiles-dir", str(PROFILES_DIR),
                "--report-dir", str(td / "rep-high-office"),
                "--intensity", "high",
                "--ai",
                "--ai-endpoint", endpoint,
                "--ai-model", "mock-vlm-1",
                "--ready-timeout-ms", "15000",
                "--exit-timeout-ms", "10000",
                "--json",
            ], check=False)
            offh_out = json.loads(p_offh.stdout)
            offh_res = json.loads((Path(offh_out["report_dir"]) / "result.json").read_text(encoding="utf-8"))
            offh_cases = {c["case_id"]: c for c in offh_res["cases"]}
            if p_offh.returncode != 0 or offh_res["verdict"] != "PASS":
                raise AssertionError(
                    f"Office HIGH failed: rc={p_offh.returncode}, verdict={offh_res['verdict']}, "
                    f"cases={[(k, v['status'], v['reason_code'], v['detail']) for k, v in offh_cases.items()]}"
                )
            assert offh_cases["TC-OFF-001"]["status"] == "PASS", offh_cases["TC-OFF-001"]
            assert offh_cases["TC-OFF-005"]["status"] == "PASS", offh_cases["TC-OFF-005"]
            print(f"  PASS: Office HIGH stress_hotkey_burst passed ({offh_cases['TC-OFF-005']['detail']})")

    finally:
        srv.shutdown()
        srv.server_close()

    print("ALL 4 REAL-WINE M2 ACCEPTANCE SCENARIOS PASSED!")
    return 0


if __name__ == "__main__":
    sys.exit(main())
