"""N02 CPU-only Windows x64 MSVC ASan. Run in an x64 developer prompt."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[2]
SUST = runpy.run_path(str(ROOT / "tests/sust01_container_san/verify.py"))
DEFECTS = {"asan_hbo": "heap-buffer-overflow", "asan_uaf": "heap-use-after-free",
           "asan_nova_uaf": "heap-use-after-free"}
DLL = "clang_rt.asan_dynamic-x86_64.dll"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def validate_probe(mode, code, text):
    if mode == "clean":
        require(code == 0 and text.strip() == "SUST01_SAN_PROBE mode=clean ok=1 leaks=0",
                "clean ASan probe failed or emitted unexpected diagnostics")
        return
    expected = DEFECTS[mode]
    require(code == 86 and re.findall(r"ERROR: AddressSanitizer: (\S+)", text) == [expected]
            and f"SUMMARY: AddressSanitizer: {expected} " in text
            and "sust01_san_probe.cpp:" in text and "ABORTING" in text
            and "DEFECT_NOT_CAUGHT" not in text, f"{mode}: missing live ASan {expected}, exit={code}")


def validate_suite(name, code, text):
    require(code == 0 and "AddressSanitizer" not in text, f"{name} failed, exit={code}")
    data = SUST["parse_suite_output"](text, name)
    require(text.splitlines() == data["normalized"], f"{name}: extra or reordered output")
    suites, summary = data["suites"], data["summary"]
    require(len(suites) == 8 and summary["suites"] == "8"
            and all(row["cases"] == "1" and int(row["checks"]) > 0 for row in suites.values())
            and sum(int(row["checks"]) for row in suites.values()) == int(summary["checks"])
            and re.fullmatch("[0-9a-f]{16}", summary["overall_hash"]), f"{name}: incomplete SUST01 run")
    return data


def run(out, asan_root, report):
    require(sys.platform == "win32" and os.environ.get("VSCMD_ARG_TGT_ARCH") == "x64",
            "requires Windows x64 MSVC developer environment (vcvars64.bat)")
    compiler = shutil.which("cl.exe")
    require(compiler and os.environ.get("VCToolsInstallDir"), "missing MSVC compiler directory")
    vc = Path(os.environ["VCToolsInstallDir"]).resolve()
    require(Path(compiler).resolve().is_relative_to(vc), "cl.exe is outside VCToolsInstallDir")
    sdk = asan_root.resolve() if asan_root is not None else vc
    lib, tools = sdk / "lib/x64", sdk / "bin/Hostx64/x64"
    symbolizer = tools / "llvm-symbolizer.exe"
    required = [Path(compiler), tools / DLL, symbolizer, lib / "clang_rt.asan_dynamic-x86_64.lib",
                lib / "clang_rt.asan_dynamic_runtime_thunk-x86_64.lib", lib / "vcasan.lib"]
    for path in required:
        require(path.is_file(), f"missing x64 ASan component {path}, check --asan-root")
    report["toolchain"] = {str(path): digest(path) for path in required}
    report["purity"] = SUST["check_stl_purity"]()
    sources = set(SUST["PROBE_COMPILE_SOURCES"] + SUST["TEST_COMPILE_SOURCES"] + SUST["OWN_SOURCES"])
    report["sources"] = {p.relative_to(ROOT).as_posix(): digest(p) for p in sorted(sources)}
    shutil.copyfile(tools / DLL, out / DLL)
    env = dict(os.environ, TEMP=str(out), TMP=str(out), ASAN_SYMBOLIZER_PATH=str(symbolizer),
               ASAN_OPTIONS="halt_on_error=1:abort_on_error=0:exitcode=86", LIB=f"{lib};{os.environ['LIB']}")
    for var in ("CL", "_CL_", "LINK", "_LINK_", "ASAN_SAVE_DUMPS"):
        env.pop(var, None)

    def execute(name, command):
        log = out / f"{name}.log"
        with log.open("wb") as fh:
            proc = subprocess.run(command, cwd=out, env=env, stdout=fh, stderr=subprocess.STDOUT, timeout=180)
        report["commands"].append(dict(name=name, argv=command, exit_code=proc.returncode,
                                       log=log.name, sha256=digest(log)))
        return proc.returncode, log.read_text(encoding="utf-8", errors="replace")

    def build(name, files, sanitize):
        exe = out / (name + ".exe")
        args = [compiler, "/nologo", "/std:c++20", "/W4", "/WX", "/EHs-c-", "/GR-", "/utf-8",
                "/O2", "/MD", "/Zi", f"/Fd:{name}-compile.pdb", f"/Fe:{exe}"]
        if sanitize:
            args.append("/fsanitize=address")
        args.extend(f"/I{ROOT / folder}" for folder in
                    ("engine/foundation", "engine/scene", "tests/sust01_container_san"))
        code, _ = execute("build-" + name, [*args, *map(str, files), "/link", "/INCREMENTAL:NO", "/DEBUG:FULL"])
        require(code == 0 and exe.is_file(), f"see build-{name}.log")
        binary = exe.read_bytes()
        offset = int.from_bytes(binary[60:64], "little")
        require(binary[:2] == b"MZ" and binary[offset:offset + 6] == b"PE\0\0\x64\x86"
                and (DLL.encode() in binary.lower()) == sanitize, f"{name}: wrong machine or ASan linkage")
        report["binaries"][name] = digest(exe)
        return str(exe)

    probe = build("probe", SUST["PROBE_COMPILE_SOURCES"], True)
    for mode in ("clean", *DEFECTS):
        validate_probe(mode, *execute(mode, [probe, mode]))
        report["probes"][mode] = "PASS" if mode == "clean" else "LIVE"
    for name in ("release", "asan"):
        exe = build(name, SUST["TEST_COMPILE_SOURCES"], name == "asan")
        report[name] = validate_suite(name, *execute(name, [exe]))
    require(report["release"] == report["asan"], "SUST01 release and ASan outputs differ")
    require(all(digest(ROOT / rel) == sha for rel, sha in report["sources"].items()),
            "SUST01 sources changed during verification")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--output", type=Path, required=True, help="Fresh out-of-tree evidence directory")
    parser.add_argument("--asan-root", type=Path, default=os.environ.get("NOVA_MSVC_ASAN_ROOT"),
                        help="MSVC ASan root containing lib/x64 and bin/Hostx64/x64 (default VCToolsInstallDir)")
    args = parser.parse_args(argv)
    out = args.output.resolve()
    if out.is_relative_to(ROOT) or (out.exists() and (not out.is_dir() or any(out.iterdir()))):
        parser.error("requires a fresh out-of-tree --output")
    out.mkdir(parents=True, exist_ok=True)
    report = {"scope": "N02 Windows x64 MSVC SUST01 CPU memory", "status": "FAIL",
              "commands": [], "binaries": {}, "probes": {}}
    try:
        run(out, args.asan_root, report)
        report["status"] = "PASS"
    except (RuntimeError, KeyError, ValueError, OSError, subprocess.SubprocessError) as exc:
        report["error"] = str(exc)
    path = out / "summary.json"
    path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"{report['scope']} {report['status']} {report.get('error', '')} {path}")
    return int(report["status"] != "PASS")


if __name__ == "__main__":
    raise SystemExit(main())
