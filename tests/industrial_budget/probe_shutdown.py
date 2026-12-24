"""Isolate WebGL2 shutdown errors with SwiftShader. No hardware budget verdict."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import stat
import subprocess
import sys

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parents[2]
DRIVER = ROOT / "tests/wasm_budget_2d/chrome_verify.mjs"
TIERS = ("tier_a", "tier_b")
VARIANTS = ("original", "raf", "startup", "first", "delayed")
EARLY = {"startup", "first"}
RENDER = "await new Promise((resolve, reject) => requestAnimationFrame(() => { try { resolve(b.render()); } catch (e) { reject(e); } }))"
FRAME_HELPER = """const renderFrame = () => new Promise((resolve, reject) => {
            requestAnimationFrame(() => {
              try { resolve(b.render()); } catch (e) { reject(e); }
            });
          });"""
PROBE = """await new Promise(requestAnimationFrame); await new Promise(requestAnimationFrame);
          throw new Error("PROBE " + JSON.stringify(b.shutdown()));
          """
_SHUTDOWN_CHECK = "check(shut.ok === true, 'shutdown leak: ' + JSON.stringify(shut));"
_MAX_U64 = (1 << 64) - 1
_SHUTDOWN_KEYS = frozenset(("ok", "deviceClean", "liveResources", "pendingDeferred", "heap"))
_HEAP_KEYS = frozenset(("activeCount", "activeBytes", "invalidDeallocations"))
_DISHONEST_REPORT_KEYS = ("blocked", "blockers", "skipped", "untested", "mock", "simulated", "extrapolated")
_ZERO_LEAK_REPORT_KEYS = (
    "liveResources", "pendingDeferred", "activeCount", "activeBytes",
    "invalidDeallocations", "leaks", "errors", "failures",
)
_CONTRADICTORY_LOG_MARKERS = (
    "Error:", "AssertionError", "ASSERT:", "PROBE ", "shutdown leak", "FAIL", "Traceback",
)


def _is_reparse(path: Path) -> bool:
    if path.is_symlink():
        return True
    if hasattr(path, "is_junction") and path.is_junction():
        return True
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    if reparse_flag:
        try:
            attrs = getattr(os.lstat(path), "st_file_attributes", 0)
            if attrs & reparse_flag:
                return True
        except OSError:
            pass
    return False


def _validate_path(raw_path, name: str) -> Path:
    if isinstance(raw_path, Path):
        raw = str(raw_path)
        path = raw_path
    elif type(raw_path) is str:
        raw = raw_path
        if not raw or not raw.strip() or "\x00" in raw:
            raise ValueError(f"--{name} must be a non-empty NUL-free path")
        path = Path(raw)
    else:
        raise ValueError(f"--{name} must be a path")
    if not raw or raw != raw.strip() or "\x00" in raw or ".." in path.parts:
        raise ValueError(f"--{name} contains invalid or traversal path components")
    if path.drive and not path.root:
        raise ValueError(f"--{name} must not be a drive-relative path")
    non_drive_parts = path.parts[1:] if path.drive else path.parts
    if any(":" in part for part in non_drive_parts):
        raise ValueError(f"--{name} must not contain alternate data stream syntax")
    abs_path = Path(os.path.abspath(path))
    for anc in (abs_path, *abs_path.parents):
        if sys.platform == "darwin" and str(anc) in ("/var", "/tmp"):
            continue
        if _is_reparse(anc):
            raise ValueError(f"--{name} must not use symlinks or junctions")
    return abs_path.resolve()


def _reject_constant(token: str):
    raise ValueError(f"non-finite JSON constant: {token}")


def _reject_duplicate_keys(pairs):
    obj = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte in JSON key")
        if key in obj:
            raise ValueError(f"duplicate JSON key: {key!r}")
        obj[key] = value
    return obj


def _strict_loads(text) -> dict:
    if type(text) is not str or "\x00" in text:
        raise ValueError("JSON payload must be a NUL-free string")
    data = json.loads(
        text,
        parse_constant=_reject_constant,
        object_pairs_hook=_reject_duplicate_keys,
    )
    if type(data) is not dict:
        raise ValueError("JSON root must be an object")
    return data


def _validate_shutdown_dict(data) -> dict:
    if type(data) is not dict or set(data) != _SHUTDOWN_KEYS:
        raise ValueError("unexpected shutdown counter schema")
    heap = data["heap"]
    if type(heap) is not dict or set(heap) != _HEAP_KEYS:
        raise ValueError("unexpected shutdown heap schema")
    if type(data["deviceClean"]) is not bool or type(data["ok"]) is not bool:
        raise ValueError("shutdown status flags must be booleans")
    gpu = [data["liveResources"], data["pendingDeferred"]]
    counts = gpu + [heap["activeCount"], heap["activeBytes"], heap["invalidDeallocations"]]
    if (any(type(x) is not int or x < 0 or x > _MAX_U64 for x in counts)
            or data["deviceClean"] is not all(x == 0 for x in gpu)
            or data["ok"] is not all(x == 0 for x in counts)):
        raise ValueError("inconsistent shutdown counters")
    return data


def _validate_clean_report(data: dict, tier: str) -> None:
    if data.get("tier") != tier or data.get("ok") is not True or data.get("shutdownAllClean") is not True:
        raise ValueError("report did not confirm clean shutdown")
    for key in _DISHONEST_REPORT_KEYS:
        if key in data and data[key]:
            raise ValueError(f"dishonest or blocked report field set: {key}")
    for key in _ZERO_LEAK_REPORT_KEYS:
        if key in data:
            val = data[key]
            if type(val) is not int or val != 0:
                raise ValueError(f"non-zero leak or error metric in clean report: {key}")
    if "shutdown" in data:
        shut = _validate_shutdown_dict(data["shutdown"])
        if shut["ok"] is not True:
            raise ValueError("clean report embedded non-clean shutdown counters")
    if "gpuReadback" in data:
        rb = data["gpuReadback"]
        if type(rb) is not dict:
            raise ValueError("invalid gpuReadback section")
        for key in ("glError", "initialVsRestartedDiffPixels"):
            if key in rb and (type(rb[key]) is not int or rb[key] != 0):
                raise ValueError(f"non-zero gpuReadback.{key} in clean report")
    if "chineseHud" in data:
        hud = data["chineseHud"]
        if type(hud) is not dict:
            raise ValueError("invalid chineseHud section")
        if "domOverflowCount" in hud and (type(hud["domOverflowCount"]) is not int or hud["domOverflowCount"] != 0):
            raise ValueError("non-zero chineseHud.domOverflowCount in clean report")
    if "warmSubmit" in data:
        warm = data["warmSubmit"]
        if type(warm) is not dict:
            raise ValueError("invalid warmSubmit section")
        if "drawPolls" in warm and (type(warm["drawPolls"]) is not int or warm["drawPolls"] != 0):
            raise ValueError("non-zero warmSubmit.drawPolls in clean report")


def variants(source):
    """Refuse changed timing or ambiguous insertion points before writing any files."""
    if type(source) is not str or not source or "\x00" in source:
        raise ValueError("Chrome driver source must be a non-empty NUL-free string")
    if "PROBE " in source:
        raise ValueError("Chrome driver source already contains PROBE marker")
    flag = "'--enable-webgl',"
    scheduled = "renderFrame" in source or "const warm =" in source
    draw = "await renderFrame()" if scheduled else "b.render()"
    names = ["initSnap", "midSnap", "ctrlEndSnap", "restartSnap", "ruleBSnap"]
    if scheduled:
        names.append("warm")
    renders = [f"const {name} = {draw};" for name in names]
    read = "const initRb = await b.readbackRgba();"
    shut = "const shut = b.shutdown();"
    anchors = [flag, renders[0], read, *renders[1:], shut, _SHUTDOWN_CHECK]
    lines = [line.strip() for line in source.splitlines()]
    positions = [source.find(a) for a in anchors]
    if (any(source.count(a) != 1 or lines.count(a) != 1 for a in anchors) or positions != sorted(positions)
            or source.count("b.render(") != (1 if scheduled else len(renders)) or source.count("b.shutdown(") != 1
            or "--use-angle" in source or "--use-gl=" in source or "--enable-unsafe-swiftshader" in source):
        raise ValueError("unexpected Chrome driver anchors or renderer flags")
    base = source.replace(flag, flag + " '--use-gl=angle','--use-angle=swiftshader','--enable-unsafe-swiftshader',")
    if scheduled:
        if (source.count(FRAME_HELPER) != 1 or source.index(FRAME_HELPER) > positions[1]
                or source.count("renderFrame") != len(renders) + 1 or source.count("requestAnimationFrame") != 1):
            raise ValueError("unexpected Chrome frame helper or extra frame scheduling")
        # Keep the current driver unchanged for RAF, including its C10 warm draw.
        # The original label always denotes the synchronous control.
        raf = base
        original = base.replace(FRAME_HELPER, "").replace(draw, "b.render()")
        before_render = renders[0]
    else:
        if "requestAnimationFrame" in source:
            raise ValueError("unexpected requestAnimationFrame in synchronous Chrome driver")
        original = base
        raf = original.replace(draw, RENDER)
        before_render = renders[0].replace(draw, RENDER)
    return {
        "original": original,
        "raf": raf,
        "startup": raf.replace(before_render, PROBE + before_render),
        "first": raf.replace(read, PROBE + read),
        "delayed": raf.replace(shut, "await new Promise(r => setTimeout(r, 500)); " + shut),
    }


def shutdown(raw):
    return _validate_shutdown_dict(_strict_loads(raw))


def classify(label, tier, code, log, report):
    """Only intentional early exits may use the PROBE marker."""
    if type(label) is not str or label not in VARIANTS:
        raise ValueError(f"unknown variant: {label!r}")
    if type(tier) is not str or tier not in TIERS:
        raise ValueError(f"unknown tier: {tier!r}")
    if type(code) is not int:
        raise ValueError(f"invalid exit code: {code!r}")
    if type(log) is not str or "\x00" in log:
        raise ValueError("invalid driver log")
    first = log.strip().partition("\n")[0].strip()
    probe = "Error: Error: PROBE "
    leak = "Error: Error: ASSERT: shutdown leak: "
    if code == 1 and first.startswith(probe) and label in EARLY:
        return dict(status="probe", shutdown=shutdown(first[len(probe):]))
    if code == 1 and first.startswith(leak):
        counters = shutdown(first[len(leak):])
        if counters["ok"] is not False:
            raise ValueError("shutdown leak assertion reported clean counters")
        return dict(status="driver_error", shutdown=counters)
    if code == 1 and first.startswith(("Error: Error: ", "AssertionError")) and not first.startswith(probe):
        return dict(status="driver_error", error=first)
    if code == 0 and label not in EARLY:
        if any(marker in line for line in log.splitlines() for marker in _CONTRADICTORY_LOG_MARKERS):
            raise ValueError("contradictory failure or leak marker in exit-0 log")
        if not isinstance(report, Path):
            raise ValueError("missing report path")
        safe_report = _validate_path(report, "report")
        if not safe_report.is_file():
            raise ValueError("missing report file")
        data = _strict_loads(safe_report.read_text(encoding="utf-8"))
        _validate_clean_report(data, tier)
        return dict(status="clean")
    raise ValueError(first or "unexpected driver exit or missing result")


def run_case(args, label, tier):
    if type(label) is not str or label not in VARIANTS or type(tier) is not str or tier not in TIERS:
        raise ValueError(f"invalid probe case ({label!r}, {tier!r})")
    name = f"{label}-{tier}"
    profile = args.output / name
    report = args.output / f"{name}.json"
    log = args.output / f"{name}.log"
    cmd = ["node", args.output / f"{label}.mjs", "--chrome", args.chrome, "--site-dir", args.site,
           "--tier", tier, "--profile-dir", profile, "--report-json", report, "--frames-dir", profile / "frames"]
    result = dict(variant=label, tier=tier, exit_code=None)
    try:
        if _is_reparse(args.output):
            raise ValueError("output directory became a symlink or junction")
        with log.open("xb") as stream:
            proc = subprocess.run(cmd, stdout=stream, stderr=subprocess.STDOUT, timeout=120)
        if type(proc.returncode) is not int:
            raise ValueError("invalid subprocess return code")
        result["exit_code"] = proc.returncode
        if report.exists() or _is_reparse(report):
            safe_report = _validate_path(report, "report")
            if safe_report.parent != args.output:
                raise ValueError("report path escapes output directory")
        if _is_reparse(log):
            raise ValueError("log file became a symlink or junction")
        result.update(classify(label, tier, proc.returncode, log.read_text("utf-8", errors="replace"), report))
    except (subprocess.TimeoutExpired, OSError, ValueError, KeyError, TypeError) as exc:
        result.update(status="tool_error", error=str(exc))
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--site", type=str, help="trusted local budget site containing host.html")
    parser.add_argument("--chrome", type=str, help="Chrome executable")
    parser.add_argument("--output", type=str, required=True, help="new or empty directory outside the repository")
    parser.add_argument("--driver", type=str, default=str(DRIVER), help="unmodified chrome_verify.mjs")
    parser.add_argument("--prepare-only", action="store_true", help="generate drivers without launching Node or Chrome")
    args = parser.parse_args(argv)
    try:
        out = args.output = _validate_path(args.output, "output")
        if out.is_relative_to(ROOT) or ROOT.is_relative_to(out) or (out.exists() and (not out.is_dir() or any(out.iterdir()))):
            raise ValueError("--output must be an empty directory outside the repository")
        driver = args.driver = _validate_path(args.driver, "driver")
        if not driver.is_file():
            raise ValueError("--driver must be an existing file")
        if not args.prepare_only:
            if not args.chrome or not args.site:
                raise ValueError("execution requires --chrome and --site containing host.html")
            args.chrome = _validate_path(args.chrome, "chrome")
            args.site = _validate_path(args.site, "site")
            host_html = _validate_path(args.site / "host.html", "site/host.html")
            if not args.chrome.is_file() or not args.site.is_dir() or not host_html.is_file() or host_html.parent != args.site:
                raise ValueError("execution requires --chrome and --site containing host.html")
            if out.is_relative_to(args.site) or args.site.is_relative_to(out):
                raise ValueError("keep diagnostic profiles outside the served site")
        raw = driver.read_bytes()
        scripts = variants(raw.decode("utf-8").replace("\r\n", "\n"))
        out.mkdir(parents=True, exist_ok=True)
        if _is_reparse(out):
            raise ValueError("--output must not be a symlink or junction")
        for name, text in scripts.items():
            with (out / f"{name}.mjs").open("x", encoding="utf-8", newline="\n") as handle:
                handle.write(text)
        cases = []
        if not args.prepare_only:
            for name in scripts:
                for tier in TIERS:
                    result = run_case(args, name, tier)
                    cases.append(result)
                    print(name, tier, result["status"], flush=True)
        summary = dict(scope="swiftshader_shutdown_diagnostic", prepare_only=args.prepare_only,
                       driver_sha256=hashlib.sha256(raw).hexdigest(), variants=list(scripts), tiers=TIERS, cases=cases)
        with (out / "summary.json").open("x", encoding="utf-8", newline="\n") as handle:
            handle.write(json.dumps(summary, indent=2, allow_nan=False) + "\n")
        if any(c["status"] not in ("clean", "probe", "driver_error") for c in cases):
            return 2
        return int(any(c["status"] == "driver_error" or (c["status"] == "probe" and not c["shutdown"]["ok"])
                       for c in cases))
    except (OSError, ValueError) as exc:
        print(f"probe_shutdown: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
