"""50-consecutive-cycle real daScript 0.6.6 hot-reload torture verifier (Emscripten wasm32)."""
import sys

sys.dont_write_bytecode = True

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
MODULE = ROOT / "engine/modules/dascript/reload"
RELOAD = ROOT / "engine/scripting/reload"
BASE = Path("C:/AA/.temp/NovaEngine")
DEFAULT_OUT = BASE / "e2e-suite-7"
LOCK = runpy.run_path(str(MODULE.parent / "verify.py"))
TC = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT") or BASE / "TASK-008-03/toolchain")
EM = TC / "emsdk/install/emscripten"
DEP = Path(os.environ.get("DASCRIPT_DIR") or LOCK["DAS"]).resolve()
DAS_CACHE = Path(os.environ.get("NOVA_DAS_CACHE") or LOCK["CACHE"]).resolve()
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -ffp-contract=off".split()
INCLUDES = ["-I" + str(p) for p in (MODULE, RELOAD, ROOT / "engine/foundation", ROOT / "engine/reflection")]


def check(condition, message):
    if not condition:
        raise RuntimeError(str(message))


def ensure_outside_repo(out_dir: Path):
    resolved = out_dir.resolve()
    repo_root = ROOT.resolve()
    git_root = next((p for p in (repo_root, *repo_root.parents) if (p / ".git").exists()), repo_root)
    check(not resolved.is_relative_to(repo_root), f"output directory must be outside GameEngine: {resolved}")
    check(not resolved.is_relative_to(git_root), f"output directory must be outside git root: {resolved}")


def setup(out_dir: Path):
    check(TC.is_dir(), f"toolchain root missing: {TC}")
    paths = [str(p) for p in (EM, EM.parent / "bin", TC) if p.is_dir()]
    paths += [p for p in os.environ.get("PATH", "").split(os.pathsep) if p and not p.upper().startswith("F:")]
    em_cache_raw = os.environ.get("EM_CACHE", "").strip()
    cache = Path(em_cache_raw).resolve() if em_cache_raw else (out_dir / "em-cache")
    ensure_outside_repo(cache)
    out_dir.mkdir(parents=True, exist_ok=True)
    cache.mkdir(parents=True, exist_ok=True)
    if not (cache / "sysroot_install.stamp").exists() and (EM / "cache/sysroot_install.stamp").exists():
        shutil.copytree(EM / "cache/sysroot", cache / "sysroot", dirs_exist_ok=True)
        shutil.copyfile(EM / "cache/sysroot_install.stamp", cache / "sysroot_install.stamp")
    os.environ.update(
        PATH=os.pathsep.join(paths),
        TMP=str(out_dir),
        TEMP=str(out_dir),
        TMPDIR=str(out_dir),
        EM_CACHE=str(cache),
        EM_CONFIG=str(TC / "emsdk/.emscripten"),
        PYTHONDONTWRITEBYTECODE="1",
        BINARYEN_CORES="4",
    )


def parse_metric_line(line: str):
    parts = line.split()
    check(parts and parts[0] == "METRIC", f"bad metric line: {line}")
    result = {}
    for token in parts[1:]:
        key, sep, val = token.partition("=")
        check(sep == "=" and key and val and key not in result, f"bad or duplicate metric token: {token}")
        result[key] = val
    check(result.get("target") == "wasm32", f"bad target: {line}")
    for field in ("w1_bytes", "w50_bytes", "wmax_bytes", "steady_bytes", "global_peak_bytes",
                  "wasm_linear_w1", "wasm_linear_w50", "wasm_linear_max"):
        check(re.fullmatch(r"[0-9]+", result.get(field, "")), f"missing or invalid {field}: {line}")
    check(re.fullmatch(r"[0-9]+\.[0-9]{3}", result.get("elapsed_ms", "")), f"invalid elapsed time: {line}")

    w1 = int(result["w1_bytes"])
    w50 = int(result["w50_bytes"])
    wmax = int(result["wmax_bytes"])
    steady = int(result["steady_bytes"])
    check(0 < steady <= w50 <= w1, f"invalid steady or W50 > W1: {line}")
    # The peak includes cycle 1 and may never exceed it.
    check(wmax == w1 <= int(result["global_peak_bytes"]), f"invalid peak: {line}")
    check(0 < int(result["wasm_linear_w1"]) <= int(result["wasm_linear_w50"]) == int(result["wasm_linear_max"]),
          f"invalid wasm linear memory: {line}")
    return result


def split_run(output: str):
    lines = [line.strip() for line in output.splitlines() if line.strip()]
    check("FAIL" not in output, "runtime failure detected")
    metric_lines = [line for line in lines if line.startswith("METRIC ")]
    check(len(metric_lines) == 1, f"expected 1 METRIC line, got {len(metric_lines)}")
    return [line for line in lines if not line.startswith("METRIC ")], parse_metric_line(metric_lines[0])


class Build:
    def __init__(self, out_dir: Path):
        self.target = "wasm"
        self.out = out_dir / "verified" / self.target
        self.out.mkdir(parents=True, exist_ok=True)
        self.cxx = EM / "em++.bat" if (EM / "em++.bat").is_file() else "em++"
        self.commands = []
        self.archives = [DAS_CACHE / self.target / f"libnova_das_{name}.a" for name in ("full", "uriparser")]

    def run(self, name, *args, cwd=None):
        cmd = list(map(str, args))
        cmd[0] = shutil.which(cmd[0]) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd.exe", "/c", *cmd]
        self.commands.append(cmd)
        (self.out / "commands.json").write_text(json.dumps(self.commands, indent=2), encoding="utf-8")
        print(self.target, name, flush=True)
        log = self.out / (name + ".log")
        with log.open("wb") as file:
            status = subprocess.run(cmd, cwd=cwd or self.out, stdout=file, stderr=subprocess.STDOUT, timeout=600)
        text = log.read_text(encoding="utf-8", errors="replace").strip()
        check(status.returncode == 0, str(log) + "\n" + text[-3500:])
        return text

    def archive_hashes(self):
        if "NOVA_VENDOR_LOCK" in os.environ:
            LOCK["check_archives"](DAS_CACHE / self.target, self.target)
        hashes = tuple(map(LOCK["digest"], self.archives))
        if "NOVA_VENDOR_LOCK" not in os.environ:
            check(hashes == LOCK["HASHES"][self.target], "vendor SHA-256 mismatch")
        return {path.name: digest for path, digest in zip(self.archives, hashes, strict=True)}

    def core(self):
        check(self.run("revision", "git", "rev-parse", "HEAD", cwd=DEP) == LOCK["REV"], "daScript revision mismatch")
        check(not self.run("status", "git", "status", "--porcelain", cwd=DEP), "modified vendor tree")
        self.libraries = self.archive_hashes()
        ver_str = self.run("compiler", self.cxx, "--version")
        check("emcc" in ver_str.lower() or "emscripten" in ver_str.lower(), "compiler version")
        emcmake = EM / "emcmake.bat" if (EM / "emcmake.bat").is_file() else "emcmake"
        prefix = [emcmake, "cmake"]
        for label, source, options in [
            ("core", RELOAD, ["-DNOVA_BUILD_REFLECTION_TESTS=OFF"]),
            ("vendor", ROOT / "probes/script", ["-DDASCRIPT_DIR=" + DEP.as_posix()]),
        ]:
            self.run(
                label,
                *prefix,
                "-G",
                "Ninja",
                "-S",
                source,
                "-B",
                label,
                "-DCMAKE_BUILD_TYPE=Release",
                "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                *options,
            )
        self.run("build", "cmake", "--build", "core", "--parallel", "4", "--target", "nova_script_reload")

    def bridge(self):
        db = json.loads((self.out / "vendor/compile_commands.json").read_text(encoding="utf-8"))
        recipe = next(row["command"] for row in db if row["file"].endswith("interp_bridge.cpp"))
        vendor = []
        for item in recipe.split():
            if item.startswith("-D") and not item.startswith("-Dnova_"):
                vendor.append(item.replace('\\"', '"'))
            elif item.startswith("-I"):
                vendor += ["-isystem", item[2:]]
        vendor += ["-fno-strict-aliasing", "-fwrapv", "-fwasm-exceptions", "-msimd128", "-mnontrapping-fptoint"]
        self.run("bridge", self.cxx, *FLAGS, *INCLUDES, *vendor, "-c", MODULE / "dascript_reload.cpp", "-o", "bridge.o")

    def exercise(self):
        consumer = [self.cxx, *FLAGS, *INCLUDES, "-fno-exceptions"]
        header = self.out / "header.cpp"
        header.write_text('#include "dascript_reload.hpp"\n', encoding="utf-8")
        trace = self.run("header", *consumer, "-H", "-fsyntax-only", header)
        check("dascript-886801f9" not in trace and "daScript/ast/" not in trace, "leaked vendor headers")
        self.run("consumer", *consumer, "-c", HERE / "test_stress_hot_reload.cpp", "-o", "consumer.o")
        scripts_out = self.out / "scripts"
        scripts_out.mkdir(exist_ok=True)
        for path in sorted((HERE / "scripts").glob("*.das")):
            shutil.copyfile(path, scripts_out / path.name)
        exe = self.out / "stress_hot_reload.js"
        flags = [
            "-fwasm-exceptions",
            "-sENVIRONMENT=node",
            "-sWASM_ASYNC_COMPILATION=0",
            "-sEXIT_RUNTIME=1",
            "-sALLOW_MEMORY_GROWTH=1",
            "-sINITIAL_MEMORY=33554432",
            "-sSTACK_SIZE=2097152",
            "--embed-file",
            "scripts",
        ]
        self.run(
            "link",
            self.cxx,
            "-O1",
            "-Wl,--gc-sections",
            "-Wl,-Map=stress_hot_reload.map",
            "consumer.o",
            "bridge.o",
            "core/libnova_script_reload.a",
            "core/reflection/libnova_reflection.a",
            "core/lib/libnova_foundation.a",
            *self.archives,
            *flags,
            "-o",
            exe,
        )
        output = self.run("results", "node", exe)
        print(output, flush=True)
        output_repeat = self.run("results_repeat", "node", exe)
        return output, output_repeat

    def audit(self, output: str, output_repeat: str):
        det_lines, metrics = split_run(output)
        repeat_lines, repeat_metrics = split_run(output_repeat)
        check(det_lines == repeat_lines, "runtime deterministic output diverged across repeated wasm32 runs")

        required = [
            "PASS PRECHECK classdb_parity=3 graph_negatives=2",
            "PASS CORE26_CONTRACT bad_tables=6 ver_mismatch=3 interrupted=4 retry_publish_once=1 only_new_active=1 dup_subs=0 leaks=0",
            "PASS TORTURE_50 cycles=50 commits=150 syntax_rb=50 type_rb=50 sig_rb=26 policy_rb=26 cancel_rb=11 panic_rb=150 drain_rej=50 tick_rej=100",
            "w50_le_w1=1 max_le_w1=1 steady_eq=1 peak_live_ctx=4",
            "end_live_ctx=0 leaked_ctx=0",
            "active=0 bytes=0 leaked_ctx=0 clean=1",
        ]
        det_text = "\n".join(det_lines)
        for marker in required:
            check(marker in det_text, f"missing required marker: {marker}")

        checkpoints = [line for line in det_lines if line.startswith("PASS CYCLE_CHECKPOINT ")]
        check(len(checkpoints) == 4, f"expected 4 cycle checkpoints, got {len(checkpoints)}")
        for cp in checkpoints:
            check("w_le_w1=1 steady_eq=1" in cp and "ctx_live=2 ctx_peak=4" in cp, f"bad checkpoint: {cp}")

        digest_match = re.search(r"^PASS DIGEST sha256=([0-9a-f]{64})$", det_text, re.M)
        check(digest_match is not None, "missing deterministic SHA-256 digest")

        summary_match = re.search(r"^SUMMARY checks=(\d+) active=0 bytes=0 leaked_ctx=0 clean=1$", det_text, re.M)
        check(summary_match is not None and int(summary_match[1]) > 0, "missing SUMMARY checks line")

        ctx_match = re.search(r"created_ctx=(\d+) destroyed_ctx=(\d+) end_live_ctx=0 leaked_ctx=0", det_text)
        check(ctx_match is not None and int(ctx_match[1]) == int(ctx_match[2]) and int(ctx_match[1]) > 0, "context mismatch")

        nm = EM.parent / "bin/llvm-nm.exe" if (EM.parent / "bin/llvm-nm.exe").is_file() else "llvm-nm"
        symbols = self.run("consumer-symbols", nm, "-C", "consumer.o", "core/libnova_script_reload.a")
        check(
            not re.search(r"\bdas::|std::(?:__\w+::)?(?:vector|basic_string|map|set|function|shared_ptr)<", symbols),
            "vendor or STL symbols in consumer or reload session",
        )

        markers = {b"libnova_das_full.a", b"compileDaScript", b"libnova_script_reload.a", b"bridge.o"}
        with (self.out / "stress_hot_reload.map").open("rb") as stream:
            for line in stream:
                markers = {item for item in markers if item not in line}
                if not markers:
                    break
        check(not markers, f"interpreter or session absent from map: {markers}")

        node = self.run("node", "node", "--version")
        imports = self.run(
            "imports",
            "node",
            "-e",
            "const m=new WebAssembly.Module(require('fs').readFileSync('stress_hot_reload.wasm'));"
            "console.log(JSON.stringify(WebAssembly.Module.imports(m)))",
        )
        check(json.loads(imports), "wasm imports empty")

        check(self.archive_hashes() == self.libraries, "vendor archives changed during verification")
        return dict(
            compiler=(self.out / "compiler.log").read_text(encoding="utf-8").splitlines()[0],
            node=node,
            libraries=self.libraries,
            binary=LOCK["digest"](self.out / "stress_hot_reload.wasm"),
            checks=int(summary_match[1]),
            digest=digest_match[1],
            contexts_created=int(ctx_match[1]),
            contexts_destroyed=int(ctx_match[2]),
            metrics=metrics,
            repeat_metrics=repeat_metrics,
            deterministic_lines=det_lines,
            deterministic_sha256=hashlib.sha256("\n".join(det_lines).encode("utf-8")).hexdigest(),
        )


def fingerprint():
    files = [
        file
        for directory in (RELOAD, MODULE, HERE)
        for file in directory.rglob("*")
        if file.suffix in {".cpp", ".h", ".hpp", ".das", ".py", ".txt"}
    ]
    return {file.relative_to(ROOT).as_posix(): LOCK["digest"](file) for file in sorted(files)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args()
    out_dir = args.output.resolve()
    ensure_outside_repo(out_dir)
    setup(out_dir)

    sources = fingerprint()
    project = (DEP / "CMakeLists.txt").read_text(encoding="utf-8")
    version = re.search(r"project\s*\(DAS VERSION ([0-9.]+)\)", project)
    check(version and version[1] == "0.6.6", "unexpected locked interpreter version")
    print("daScript", version[1], LOCK["REV"], flush=True)

    scan = runpy.run_path(str(ROOT / "scripts/check_docs.py"))["cpp_violations"]
    # Negative self-test for ADR-0012 zero-STL scanner.
    neg_vec = list(scan("neg_vec.cpp", "#include <vector>\nint main(){return 0;}\n"))
    neg_str = list(scan("neg_str.cpp", "void f() { std::string s; }\n"))
    check(bool(neg_vec) and bool(neg_str), "ADR-0012 negative self-test failed")

    for name in sources:
        path = ROOT / name
        if path.suffix in (".cpp", ".h", ".hpp") and RELOAD not in path.parents:
            text = path.read_text(encoding="utf-8")
            issues = list(scan(name, text))
            check(not issues and not re.search(r"\bstd\s*::", text), issues or name)
            if path.name != "dascript_reload.cpp":
                check(not re.search(r'#\s*include\s*[<"]daScript/|\bdas::', text), name)

    build = Build(out_dir)
    build.core()
    build.bridge()
    output, output_repeat = build.exercise()
    wasm_report = build.audit(output, output_repeat)
    check(sources == fingerprint(), "source tree changed during verification")

    report = dict(
        revision=LOCK["REV"],
        version=version[1],
        em_cache=os.environ.get("EM_CACHE", ""),
        sources=sources,
        targets={"wasm": wasm_report},
        parity=True,
        deterministic_sha256=wasm_report["deterministic_sha256"],
    )
    (out_dir / "summary.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(
        f"PASS wasm32 50-cycle real daScript 0.6.6 hot-reload torture | "
        f"checks={wasm_report['checks']} ctx={wasm_report['contexts_created']} "
        f"leaks=0 parity=1 sha256={wasm_report['deterministic_sha256']}",
        flush=True,
    )


if __name__ == "__main__":
    main()
