"""Isolate WebGL2 shutdown errors with SwiftShader. No hardware budget verdict."""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[2]
DRIVER = ROOT / "tests/wasm_budget_2d/chrome_verify.mjs"
TIERS = ("tier_a", "tier_b")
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


def variants(source):
    """Refuse changed timing or ambiguous insertion points before writing any files."""
    flag = "'--enable-webgl',"
    scheduled = "renderFrame" in source or "const warm =" in source
    draw = "await renderFrame()" if scheduled else "b.render()"
    names = ["initSnap", "midSnap", "ctrlEndSnap", "restartSnap", "ruleBSnap"]
    if scheduled:
        names.append("warm")
    renders = [f"const {name} = {draw};" for name in names]
    read = "const initRb = await b.readbackRgba();"
    shut = "const shut = b.shutdown();"
    anchors = [flag, renders[0], read, *renders[1:], shut]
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
    data = json.loads(raw)
    heap = data["heap"]
    gpu = [data["liveResources"], data["pendingDeferred"]]
    counts = gpu + [heap["activeCount"], heap["activeBytes"], heap["invalidDeallocations"]]
    if (any(type(x) is not int or x < 0 for x in counts)
            or data["deviceClean"] is not all(x == 0 for x in gpu)
            or data["ok"] is not all(x == 0 for x in counts)):
        raise ValueError("inconsistent shutdown counters")
    return data


def classify(label, tier, code, log, report):
    """Only intentional early exits may use the PROBE marker."""
    first = log.strip().partition("\n")[0].strip()
    probe = "Error: Error: PROBE "
    leak = "Error: Error: ASSERT: shutdown leak: "
    if code == 1 and first.startswith(probe) and label in EARLY:
        return dict(status="probe", shutdown=shutdown(first[len(probe):]))
    if code == 1 and first.startswith(leak):
        return dict(status="driver_error", shutdown=shutdown(first[len(leak):]))
    if code == 1 and first.startswith(("Error: Error: ", "AssertionError")) and not first.startswith(probe):
        return dict(status="driver_error", error=first)
    if code == 0 and label not in EARLY:
        data = json.loads(report.read_text(encoding="utf-8"))
        if data["tier"] == tier and data["ok"] is True and data["shutdownAllClean"] is True:
            return dict(status="clean")
    raise ValueError(first or "unexpected driver exit or missing result")


def run_case(args, label, tier):
    name = f"{label}-{tier}"
    profile = args.output / name
    report = args.output / f"{name}.json"
    log = args.output / f"{name}.log"
    cmd = ["node", args.output / f"{label}.mjs", "--chrome", args.chrome, "--site-dir", args.site,
           "--tier", tier, "--profile-dir", profile, "--report-json", report, "--frames-dir", profile / "frames"]
    result = dict(variant=label, tier=tier, exit_code=None)
    try:
        with log.open("xb") as stream:
            proc = subprocess.run(cmd, stdout=stream, stderr=subprocess.STDOUT, timeout=120)
        result["exit_code"] = proc.returncode
        result.update(classify(label, tier, proc.returncode, log.read_text("utf-8", errors="replace"), report))
    except (subprocess.TimeoutExpired, OSError, ValueError, KeyError, TypeError) as exc:
        result.update(status="tool_error", error=str(exc))
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--site", type=Path, help="trusted local budget site containing host.html")
    parser.add_argument("--chrome", type=Path, help="Chrome executable")
    parser.add_argument("--output", type=Path, required=True, help="new or empty directory outside the repository")
    parser.add_argument("--driver", type=Path, default=DRIVER, help="unmodified chrome_verify.mjs")
    parser.add_argument("--prepare-only", action="store_true", help="generate drivers without launching Node or Chrome")
    args = parser.parse_args(argv)
    try:
        out = args.output = args.output.resolve()
        if out.is_relative_to(ROOT) or (out.exists() and (not out.is_dir() or any(out.iterdir()))):
            raise ValueError("--output must be an empty directory outside the repository")
        if not args.prepare_only:
            if not args.chrome or not args.chrome.is_file() or not args.site or not (args.site / "host.html").is_file():
                raise ValueError("execution requires --chrome and --site containing host.html")
            args.chrome = args.chrome.resolve()
            args.site = args.site.resolve()
            if out.is_relative_to(args.site):
                raise ValueError("keep diagnostic profiles outside the served site")
        raw = args.driver.read_bytes()
        scripts = variants(raw.decode("utf-8").replace("\r\n", "\n"))
        out.mkdir(parents=True, exist_ok=True)
        for name, text in scripts.items():
            (out / f"{name}.mjs").write_text(text, encoding="utf-8", newline="\n")
        cases = []
        if not args.prepare_only:
            for name in scripts:
                for tier in TIERS:
                    result = run_case(args, name, tier)
                    cases.append(result)
                    print(name, tier, result["status"], flush=True)
        summary = dict(scope="swiftshader_shutdown_diagnostic", prepare_only=args.prepare_only,
                       driver_sha256=hashlib.sha256(raw).hexdigest(), variants=list(scripts), tiers=TIERS, cases=cases)
        (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
        if any(c["status"] == "tool_error" for c in cases):
            return 2
        return int(any(c["status"] == "driver_error" or (c["status"] == "probe" and not c["shutdown"]["ok"])
                       for c in cases))
    except (OSError, ValueError) as exc:
        print(f"probe_shutdown: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
