#!/usr/bin/env python3
"""Real Wine 10.0 end-to-end acceptance for M1b domain actions (Office B01/B04, Browser Mock HTTP/Download, Media Resize, Service Port Scan)."""

import json
import subprocess
import sys
import tempfile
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


def run_cli(deb: Path, reports_dir: Path, profile_id: str, extra_cli=None):
    cmd = [
        str(CLI), "run", str(deb),
        "--profile", profile_id,
        "--profiles-dir", str(PROFILES_DIR),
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
    report_dir = Path(data["report_dir"])
    res = json.loads((report_dir / "result.json").read_text(encoding="utf-8"))
    cases = {c["case_id"]: c for c in res["cases"]}
    return proc.returncode, res, cases, report_dir


def main() -> int:
    assert CLI.is_file(), f"Missing CLI binary: {CLI}"
    assert FIXTURE_EXE.is_file(), f"Missing fixture exe: {FIXTURE_EXE}"

    with tempfile.TemporaryDirectory(prefix="wv-m1b-accept-") as tmp:
        td = Path(tmp)

        # [1/5] Office B01 + B04 positive on real Wine 10.0
        print("[1/5] Real Wine Office B01 (Chinese UTF-8 roundtrip .docx) + PDF export...")
        deb_office = build_deb(td / "deb-office", "wv-office-ok", "--office-editor")
        rc, res, cases, _ = run_cli(deb_office, td / "rep-office-ok", "PROFILE_OFFICE")
        if rc != 0 or res["verdict"] != "PASS":
            raise AssertionError(
                f"Office positive failed: rc={rc}, verdict={res['verdict']}, "
                f"cases={[(k, v['status'], v['reason_code'], v['detail']) for k, v in cases.items()]}"
            )
        assert cases["TC-OFF-001"]["status"] == "PASS", cases["TC-OFF-001"]
        assert cases["TC-OFF-002"]["status"] == "PASS", cases["TC-OFF-002"]
        assert cases["TC-OFF-003"]["status"] == "PASS", cases["TC-OFF-003"]
        assert cases["TC-OFF-004"]["status"] == "PASS", cases["TC-OFF-004"]
        print(f"  PASS: Office B01+B04 ({cases['TC-OFF-001']['detail']})")

        # [2/5] Office anti-fake B01 (--corrupt-save) & B04 P2 isolation (--corrupt-pdf)
        print("[2/5] Real Wine Office anti-fake B01 (--corrupt-save) & B04 P2 isolation (--corrupt-pdf)...")
        deb_corrupt_save = build_deb(td / "deb-office-bad-save", "wv-office-badsave", "--office-editor --corrupt-save")
        rc, res, cases, _ = run_cli(deb_corrupt_save, td / "rep-office-badsave", "PROFILE_OFFICE")
        assert rc != 0 and res["verdict"] == "FAIL", f"Expected FAIL on corrupt-save: {res['verdict']}"
        assert cases["TC-OFF-001"]["status"] == "FAIL", cases["TC-OFF-001"]
        assert cases["TC-OFF-001"]["reason_code"] == "DOCUMENT_TOKEN_MISMATCH", cases["TC-OFF-001"]
        print("  PASS: Anti-fake B01 caught DOCUMENT_TOKEN_MISMATCH")

        deb_corrupt_pdf = build_deb(td / "deb-office-bad-pdf", "wv-office-badpdf", "--office-editor --corrupt-pdf")
        rc, res, cases, _ = run_cli(deb_corrupt_pdf, td / "rep-office-badpdf", "PROFILE_OFFICE")
        assert rc != 0 and res["verdict"] == "FAIL"
        assert cases["TC-OFF-001"]["status"] == "PASS", cases["TC-OFF-001"]
        assert cases["TC-OFF-002"]["status"] == "PASS", cases["TC-OFF-002"]
        assert cases["TC-OFF-003"]["status"] == "FAIL", cases["TC-OFF-003"]
        assert cases["TC-OFF-003"]["reason_code"] == "INVALID_PDF_HEADER", cases["TC-OFF-003"]
        assert cases["TC-OFF-003"]["severity"] == "P2", cases["TC-OFF-003"]
        print("  PASS: B04 P2 export failure isolated while P0/P1 office cases passed")

        # [3/5] Real Wine Browser Mock HTTP + Download SHA-256
        print("[3/5] Real Wine Browser Mock HTTP (/wv-health) + Download SHA-256 (/wv-sample.bin)...")
        deb_browser = build_deb(td / "deb-browser", "wv-browser-ok", "--browser-mock")
        rc, res, cases, _ = run_cli(deb_browser, td / "rep-browser-ok", "PROFILE_BROWSER_NET")
        if rc != 0 or res["verdict"] != "PASS":
            raise AssertionError(
                f"Browser failed: rc={rc}, verdict={res['verdict']}, "
                f"cases={[(k, v['status'], v['reason_code'], v['detail']) for k, v in cases.items()]}"
            )
        assert cases["TC-NET-001"]["status"] == "PASS", cases["TC-NET-001"]
        assert cases["TC-NET-002"]["status"] == "PASS", cases["TC-NET-002"]
        assert cases["TC-NET-003"]["status"] == "PASS", cases["TC-NET-003"]
        print(f"  PASS: Browser Mock HTTP + SHA-256 ({cases['TC-NET-002']['detail']})")

        # [4/5] Real Wine Media Graphics window resize (960x600 -> 1280x800)
        print("[4/5] Real Wine Media Graphics XCB window resize...")
        deb_media = build_deb(td / "deb-media", "wv-media-ok", "")
        rc, res, cases, _ = run_cli(deb_media, td / "rep-media-ok", "PROFILE_MEDIA_GRAPHICS")
        if rc != 0 or res["verdict"] != "PASS":
            raise AssertionError(
                f"Media failed: rc={rc}, verdict={res['verdict']}, "
                f"cases={[(k, v['status'], v['reason_code'], v['detail']) for k, v in cases.items()]}"
            )
        assert cases["TC-MED-002"]["status"] == "PASS", cases["TC-MED-002"]
        print(f"  PASS: Media window resize ({cases['TC-MED-002']['detail']})")

        # [5/5] Real Wine Service Daemon listening TCP port scan
        print("[5/5] Real Wine Service Daemon listening socket detection via /proc...")
        deb_svc = build_deb(td / "deb-svc", "wv-svc-ok", "--service-listen")
        rc, res, cases, svc_rep = run_cli(deb_svc, td / "rep-svc-ok", "PROFILE_SERVICE_DAEMON")
        if rc != 0 or res["verdict"] != "PASS":
            raise AssertionError(
                f"Service failed: rc={rc}, verdict={res['verdict']}, "
                f"cases={[(k, v['status'], v['reason_code'], v['detail']) for k, v in cases.items()]}"
            )
        assert cases["TC-SVC-001"]["status"] == "PASS", cases["TC-SVC-001"]
        assert cases["TC-SVC-002"]["status"] == "PASS", cases["TC-SVC-002"]
        ev_text = (svc_rep / "events.jsonl").read_text(encoding="utf-8")
        assert "tcp:" in ev_text, f"Expected real tcp: listening endpoint in events.jsonl:\n{ev_text}"
        print(f"  PASS: Service listening port detected ({cases['TC-SVC-002']['detail']})")

    print("ALL 5 REAL-WINE M1b DOMAIN ACCEPTANCE SCENARIOS PASSED!")
    return 0


if __name__ == "__main__":
    sys.exit(main())
