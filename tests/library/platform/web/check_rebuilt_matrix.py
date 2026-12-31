"""Compare two independently pinned Web rebuilds. Never issue a mobile or original b3 verdict."""
from __future__ import annotations

import argparse
from hashlib import sha256
import io
import json
from pathlib import Path
import re
import sys
import tempfile
import zipfile

PLATFORM = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(PLATFORM), str(PLATFORM.parent / "audit"), str(PLATFORM / "mobile_web")]
import check_deployment
import check_mobile_matrix
import check_shipping_isolation
import verify_mobile

require = check_deployment.require
DEV_MARKERS = {"DEV_INSPECT_SYMBOL", "SOURCES_JSON_FILE", "DELIVERY_SOURCE_MAP", "DELIVERY_NON_SHIPPING_PROFILE"}


def check_findings(key, report, *, historical):
    _, profile, language = key.split("/")
    findings = report["findings"]
    if profile == "development":
        require(report["status"] == "FAILED" and DEV_MARKERS <= {f["ruleId"] for f in findings},
                f"missing development controls in {key}")
        return
    if not historical:
        require(report["status"] == "PASSED" and not findings, f"shipping contamination in {key}")
        return
    require(report["status"] == "FAILED" and all(f["ruleId"] == "DEV_SOURCE_MAP_REF" for f in findings),
            f"unexpected historical result for {key}")
    pairs = {(f["location"], f["match"]) for f in findings}
    expected = {("nova.wasm", "sources.json")}
    if language == "managed":
        expected = set()
        for pattern, marker in ((r"_framework/dotnet\.native\.[\w-]+\.wasm", "sources.json"),
                                (r"_framework/dotnet\.runtime\.[\w-]+\.js", "//# sourceMappingURL=")):
            names = [name for name, value in pairs if value == marker and re.fullmatch(pattern, name)]
            require(len(names) == 1, f"missing historical marker {marker}")
            expected.update((names[0] + suffix, marker) for suffix in ("", ".gz"))
    require(len(findings) == len(expected) and pairs == expected, f"historical residuals changed in {key}")


def load(matrix, pin):
    raw = matrix.read_bytes()
    require(sha256(raw).hexdigest() == pin, "matrix digest mismatch")
    data = json.loads(raw, object_pairs_hook=check_deployment.distinct)
    targets = ("windows", "web") if "windows/shipping/native" in data["builds"] else ("web",)
    check_deployment.check(matrix, pin, targets=targets)
    info = verify_mobile.load_frozen_web_matrix(matrix, pin)
    gate = verify_mobile.verify_gate(matrix, pin, [])
    require(gate["verdict"] == "BLOCKED" and set(gate["missing"]) == set(verify_mobile.REQUIRED_TARGETS),
            "empty device results must block both targets")
    mobile = check_mobile_matrix.evaluate_mobile_matrix(matrix, pin)
    require(mobile["verdict"] == "BLOCKED" and mobile["physicalExecution"] == "not_run"
            and mobile["notRunCells"] == mobile["totalCells"] == 8, "mobile gate changed")
    return data["project"], info


def audit(info, *, historical):
    rows = {}
    for key, build in info["builds"].items():
        meta = info["archives"][key]
        raw = (Path(info["packageRoot"]) / meta["file"]).read_bytes()
        require(sha256(raw).hexdigest() == meta["sha256"], f"archive changed during replay: {key}")
        with tempfile.TemporaryDirectory() as temp, zipfile.ZipFile(io.BytesIO(raw)) as archive:
            app = Path(temp).resolve()
            for name, digest in build["files"].items():
                path = app / name
                require(path.resolve().is_relative_to(app), "invalid app path")
                data = archive.read("app/" + name)
                require(sha256(data).hexdigest() == digest, f"wrong file {name}")
                path.parent.mkdir(parents=True, exist_ok=True)
                with path.open("xb") as stream:
                    stream.write(data)
            report = check_shipping_isolation.audit_web_dir(app)
        check_findings(key, report, historical=historical)
        rows[key] = {"files": len(build["files"]), "findings": len(report["findings"]),
                     "receipt": build["receipt"], "isolation": report["status"]}
    return rows


def exercise_mobile_fixtures(info):
    """Use the existing synthetic events against real deployment identities. Discard all sessions."""
    import test_cdp_capture as capture
    import test_touch_rotation_lifecycle as touch
    import test_webgl2_capabilities as gl

    key = "web/shipping/managed"
    build, pin = info["builds"][key], info["matrixPin"]
    collector = capture.cc.CdpEventCollector()
    collector.feed_all(capture._make_cdp_trace(key, build))
    session = capture.cc.assemble_session(info, capture._make_http_capture(pin, key, build), collector,
                                          expected_package_key=key)
    with tempfile.TemporaryDirectory() as temp:
        verdict = capture.cc.write_pinned_session(session, Path(temp) / "fixture.json", info)["verdict"]
        require(verdict["status"] == "PASSED" and verdict["matrixPin"] == pin, "CDP fixture mismatch")
    for make, verify in ((touch._make_valid_log, touch.trl.verify_capture_log_data),
                         (gl._make_valid_report, gl.wgl.verify_capability_report_data)):
        for target in verify_mobile.REQUIRED_TARGETS:
            result = verify(make(pin, key, build, target), matrix_info=info)
            require(result["status"] == "PASSED" and result["matrixBound"], f"fixture mismatch for {target}")


def compare(before, before_pin, after, after_pin):
    old_project, old = load(before, before_pin)
    new_project, new = load(after, after_pin)
    require(old_project == new_project and old["kit"] != new["kit"], "need the same project and two different kits")
    for key in verify_mobile.REQUIRED_PACKAGES:
        for field in ("content", "assets", "tools"):
            require(old["builds"][key][field] == new["builds"][key][field], f"{field} changed in {key}")
    for info in (old, new):
        exercise_mobile_fixtures(info)
    return {"scope": "rebuilt desktop Web only", "physicalExecution": "not_run", "mobileGate": "BLOCKED",
            "syntheticChecks": ["CDP", "touch and rotation", "WebGL2"],
            "historicalPin": before_pin, "currentPin": after_pin,
            "historical": audit(old, historical=True), "current": audit(new, historical=False)}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--historical", type=Path, required=True)
    parser.add_argument("--historical-pin", required=True)
    parser.add_argument("--current", type=Path, required=True)
    parser.add_argument("--current-pin", required=True)
    args = parser.parse_args()
    print(json.dumps(compare(args.historical, args.historical_pin, args.current, args.current_pin), indent=2))
