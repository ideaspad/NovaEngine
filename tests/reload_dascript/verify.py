"""Exercise the real daScript 0.6.6 compiler, ReloadSession, DasScriptHost2D, and Static Nano AOT contract on Emscripten wasm32 (ADR-0021)."""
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
RUNTIME2D = ROOT / "engine/runtime_2d"
TEMPLATES = ROOT / "templates/web"
BASE = Path("C:/AA/.temp/NovaEngine")
OUT = BASE / "RELOAD-DASCRIPT/reload-das-20261215"
LOCK = runpy.run_path(str(MODULE.parent / "verify.py"))
TC = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT") or BASE / "TASK-008-03/toolchain")
EM = TC / "emsdk/install/emscripten"
DEP = LOCK["DAS"]
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -ffp-contract=off".split()
INCLUDES = ["-I" + str(p) for p in (MODULE, RELOAD, ROOT / "engine/foundation", ROOT / "engine/reflection")]
R2D_INCLUDES = [
    "-I" + str(p)
    for p in (
        RUNTIME2D,
        ROOT / "engine/foundation",
        ROOT / "engine/input",
        ROOT / "engine/camera/2d",
        ROOT / "engine/rendering/rhi",
        HERE,
    )
]
FORBIDDEN_NANO_SYMBOLS = (
    b"das_yyparse",
    b"das2_yyparse",
    b"compileDaScript",
    b"Module_BuiltIn",
    b"simulateProgram",
    b"libnova_das_full.a",
)


def check(condition, message):
    if not condition:
        raise RuntimeError(str(message))


def setup(out_dir: Path):
    check(TC.drive.upper() == "C:" and TC.is_dir(), TC)
    paths = [str(EM), str(TC / "emsdk/install/bin"), str(TC)]
    paths += [
        p
        for p in os.environ["PATH"].split(";")
        if p and not p.upper().startswith("F:") and "w64devkit" not in p.lower()
    ]
    out_dir.mkdir(parents=True, exist_ok=True)
    em_cache_env = os.environ.get("EM_CACHE", "").strip()
    if em_cache_env:
        cache = Path(em_cache_env)
    else:
        cache = out_dir / "em-cache"
        cache.mkdir(exist_ok=True)
        # Keep compiler cache writes in the run directory, including native Wasm EH libraries.
        if not (cache / "sysroot_install.stamp").exists() and (EM / "cache/sysroot_install.stamp").exists():
            shutil.copytree(EM / "cache/sysroot", cache / "sysroot", dirs_exist_ok=True)
            shutil.copyfile(EM / "cache/sysroot_install.stamp", cache / "sysroot_install.stamp")
    os.environ.update(PATH=";".join(paths), TMP=str(out_dir), TEMP=str(out_dir), TMPDIR=str(out_dir),
                      EM_CACHE=str(cache), EM_CONFIG=str(TC / "emsdk/.emscripten"),
                      PYTHONDONTWRITEBYTECODE="1", BINARYEN_CORES="4")


class Build:
    def __init__(self, out_dir: Path):
        self.target = "wasm"
        self.out = out_dir / "verified" / self.target
        self.out.mkdir(parents=True, exist_ok=True)
        self.cxx = EM / "em++.bat"
        self.commands = []
        self.archives = [LOCK["CACHE"] / self.target / f"libnova_das_{name}.a" for name in ("full", "uriparser")]
        self.nano_archive = LOCK["CACHE"] / self.target / "libnova_das_nano.a"
        self.host_exe = LOCK["CACHE"] / "native/nova_daslang_host.exe"
        self.vendor_flags = []

    def run(self, name, *args, cwd=None):
        cmd = list(map(str, args))
        cmd[0] = shutil.which(cmd[0]) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd.exe", "/c", *cmd]
        self.commands.append(cmd)
        (self.out / "commands.json").write_text(json.dumps(self.commands, indent=2))
        print(self.target, name, flush=True)
        log = self.out / (name + ".log")
        with log.open("wb") as file:
            status = subprocess.run(cmd, cwd=cwd or self.out, stdout=file, stderr=subprocess.STDOUT, timeout=600)
        text = log.read_text(encoding="utf-8", errors="replace").strip()
        check(status.returncode == 0, str(log) + "\n" + text[-3500:])
        return text

    def core(self):
        check(self.run("revision", "git", "rev-parse", "HEAD", cwd=DEP) == LOCK["REV"], "daScript revision")
        check(not self.run("status", "git", "status", "--porcelain", cwd=DEP), "modified vendor tree")
        check(tuple(map(LOCK["digest"], self.archives)) == LOCK["HASHES"][self.target], "vendor SHA-256")
        check(self.nano_archive.is_file(), f"missing {self.nano_archive}")
        check(self.host_exe.is_file(), f"missing {self.host_exe}")
        check("3.1.41" in self.run("compiler", self.cxx, "--version"), "compiler")
        prefix = [EM / "emcmake.bat", "cmake"]
        for label, source, options in [
                ("core", RELOAD, ["-DNOVA_BUILD_REFLECTION_TESTS=OFF"]),
                ("vendor", ROOT / "probes/script", ["-DDASCRIPT_DIR=" + DEP.as_posix()])]:
            self.run(label, *prefix, "-G", "Ninja", "-S", source, "-B", label,
                     "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", *options)
        self.run("build", "cmake", "--build", "core", "--parallel", "4", "--target", "nova_script_reload")

    def bridge(self):
        db = json.loads((self.out / "vendor/compile_commands.json").read_text())
        recipe = next(row["command"] for row in db if row["file"].endswith("interp_bridge.cpp"))
        vendor = []
        for item in recipe.split():
            if item.startswith("-D") and not item.startswith("-Dnova_"):
                vendor.append(item.replace('\\"', '"'))
            elif item.startswith("-I"):
                vendor += ["-isystem", item[2:]]
        vendor += ["-fno-strict-aliasing", "-fwrapv", "-fwasm-exceptions", "-msimd128", "-mnontrapping-fptoint"]
        self.vendor_flags = vendor
        self.run("bridge", self.cxx, *FLAGS, *INCLUDES, *vendor, "-c", MODULE / "dascript_reload.cpp", "-o", "bridge.o")

    def exercise(self):
        consumer = [self.cxx, *FLAGS, *INCLUDES, "-fno-exceptions"]
        header = self.out / "header.cpp"
        header.write_text('#include "dascript_reload.hpp"\n')
        trace = self.run("header", *consumer, "-H", "-fsyntax-only", header)
        check("dascript-886801f9" not in trace and "daScript/ast/" not in trace, "leaked vendor headers")
        self.run("consumer", *consumer, "-c", HERE / "test_reload_dascript.cpp", "-o", "consumer.o")
        (self.out / "scripts").mkdir(exist_ok=True)
        for path in sorted((HERE / "scripts").glob("*.das")):
            shutil.copyfile(path, self.out / "scripts" / path.name)
        exe = self.out / "reload.js"
        flags = ["-fwasm-exceptions", "-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0",
                 "-sEXIT_RUNTIME=1", "-sALLOW_MEMORY_GROWTH=1", "-sINITIAL_MEMORY=33554432",
                 "-sSTACK_SIZE=2097152", "--embed-file", "scripts"]
        # All translation units use -O2. Avoid a second expensive whole-interpreter
        # Binaryen optimization pass in the acceptance harness.
        self.run("link", self.cxx, "-O1", "-Wl,--gc-sections", "-Wl,-Map=reload.map",
                 "consumer.o", "bridge.o",
                 "core/libnova_script_reload.a", "core/reflection/libnova_reflection.a",
                 "core/lib/libnova_foundation.a", *self.archives, *flags, "-o", exe)
        output = self.run("results", "node", exe)
        output_repeat = self.run("results_repeat", "node", exe)
        check(output == output_repeat, "non-deterministic wasm repeat trace")
        print(output, flush=True)
        return output

    def exercise_r2d_script_host(self):
        consumer = [self.cxx, *FLAGS, *R2D_INCLUDES, "-fno-exceptions"]
        header = self.out / "r2d_header.cpp"
        header.write_text('#include "script_host_2d.hpp"\n')
        trace = self.run("r2d_header", *consumer, "-H", "-fsyntax-only", header)
        lower_trace = trace.lower().replace("\\", "/")
        check("dascript-886801f9" not in lower_trace and "/dascript/" not in lower_trace,
              "script_host_2d.hpp leaked daScript header")
        check(not re.search(r"/c\+\+/v1/(?:vector|string|map|unordered_map|set|list|deque|iostream)\b|bits/stl_", lower_trace),
              "script_host_2d.hpp leaked STL header")

        # Build isolated script_bridge_das.cpp + pure Foundation consumer test_script_host_2d.cpp.
        bridge_flags = [f for f in FLAGS if f != "-Werror"] + ["-Wno-unused-parameter"]
        self.run("r2d_bridge", self.cxx, *bridge_flags, *R2D_INCLUDES, *self.vendor_flags,
                 "-c", RUNTIME2D / "script_bridge_das.cpp", "-o", "r2d_bridge.o")
        self.run("r2d_consumer", *consumer, "-c", HERE / "test_script_host_2d.cpp", "-o", "r2d_consumer.o")
        exe = self.out / "r2d_script_host.js"
        flags = ["-fwasm-exceptions", "-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0",
                 "-sEXIT_RUNTIME=1", "-sALLOW_MEMORY_GROWTH=1", "-sINITIAL_MEMORY=33554432",
                 "-sSTACK_SIZE=2097152"]
        self.run("r2d_link", self.cxx, "-O1", "-Wl,--gc-sections", "-Wl,-Map=r2d_script_host.map",
                 "r2d_consumer.o", "r2d_bridge.o", "core/lib/libnova_foundation.a",
                 *self.archives, *flags, "-o", exe)
        output = self.run("r2d_results", "node", exe)
        output_repeat = self.run("r2d_results_repeat", "node", exe)
        check(output == output_repeat, "non-deterministic r2d_script_host repeat trace")
        print(output, flush=True)
        required = [
            "PASS R2D-CAP fill16=1 overwrite16=1 overflow17_atomic=1 import17_dup_rejected=1 export15_fail=1 reset_ov_rec02=1",
            "PASS R2D-ISO cross_typeguid_rejected=1 bad_candidates=7 schema_guards=4 two_phase_v2=122",
            "active=0 bytes=0 clean=1",
        ]
        check(all(v in output for v in required) and "FAIL" not in output, "missing r2d_script_host checks")
        nm = EM.parent / "bin/llvm-nm.exe"
        syms = self.run("r2d_consumer_symbols", nm, "-C", "r2d_consumer.o")
        check(not re.search(r"\bdas::|std::(?:vector|basic_string|map|set|function|shared_ptr)<", syms),
              "vendor or STL symbols in r2d_consumer.o")
        return output.splitlines()

    def exercise_nano_contract(self):
        # Generate real Standalone Nano AOT C++ using read-only templates/web/runtime2d_nano_aot_module.das.
        stage_dir = self.out / "nano_stage"
        gen_dir = self.out / "nano_gen"
        for d in (stage_dir, gen_dir):
            if d.exists():
                shutil.rmtree(d)
            d.mkdir(parents=True, exist_ok=True)
        module_stub = TEMPLATES / "runtime2d_nano_aot_module.das"
        check(module_stub.is_file(), f"missing {module_stub}")
        shutil.copyfile(module_stub, stage_dir / "nova_runtime2d.das")
        contract_das = stage_dir / "nano_contract.das"
        shutil.copyfile(HERE / "scripts/nano_contract.das", contract_das)

        self.run("nano_codegen", self.host_exe, "utils/aot/main.das", "--",
                 "-cross_platform", "-ctx", contract_das.as_posix(), f"{gen_dir.as_posix()}/", cwd=DEP)
        check((gen_dir / "nano_contract.das.h").is_file() and (gen_dir / "nano_contract.das.cpp").is_file(),
              "Nano AOT codegen did not emit nano_contract.das.{h,cpp}")

        consumer = [self.cxx, *FLAGS, *R2D_INCLUDES, "-fno-exceptions"]
        header = self.out / "nano_header.cpp"
        header.write_text('#include "nano_contract_bridge.hpp"\n')
        trace = self.run("nano_header", *consumer, "-H", "-fsyntax-only", header)
        lower_trace = trace.lower().replace("\\", "/")
        check("dascript-886801f9" not in lower_trace and "/dascript/" not in lower_trace,
              "nano_contract_bridge.hpp leaked daScript header")

        # nano/include MUST precede include/ so libDaScriptNano shadows das_config.h and simulate.h.
        nano_flags = [
            "-std=c++20", "-O2", "-fno-exceptions", "-fno-rtti", "-fno-strict-aliasing", "-fwrapv",
            "-ffunction-sections", "-fdata-sections", "-msimd128", "-mnontrapping-fptoint",
            "-DDAS_NO_ASSERTIONS=1", "-DSIZE_OF_VOID_P=4", "-D_EMSCRIPTEN_VER=1",
            "-isystem", str(DEP / "nano/include"),
            "-isystem", str(DEP / "include"),
            "-I" + str(gen_dir),
            *R2D_INCLUDES,
        ]
        self.run("nano_gen_obj", self.cxx, *nano_flags, "-w", "-c", gen_dir / "nano_contract.das.cpp", "-o", "nano_gen.o")
        self.run("nano_bridge_obj", self.cxx, *nano_flags, "-Wall", "-Wextra", "-Wno-unused-parameter",
                 "-c", HERE / "nano_contract_bridge.cpp", "-o", "nano_bridge.o")
        self.run("nano_consumer_obj", *consumer, "-c", HERE / "test_nano_field_contract.cpp", "-o", "nano_consumer.o")
        exe = self.out / "nano_contract.js"
        self.run("nano_link", self.cxx, "-O1", "-Wl,--gc-sections", "-Wl,-Map=nano_contract.map",
                 "nano_consumer.o", "nano_bridge.o", "nano_gen.o",
                 "core/lib/libnova_foundation.a", self.nano_archive,
                 "-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0", "-sEXIT_RUNTIME=1",
                 "-sALLOW_MEMORY_GROWTH=1", "-sSTACK_SIZE=2097152", "-o", exe)
        output = self.run("nano_results", "node", exe)
        output_repeat = self.run("nano_results_repeat", "node", exe)
        check(output == output_repeat, "non-deterministic nano_contract repeat trace")
        print(output, flush=True)
        required = [
            "PASS NANO-CONTRACT fill16=1 overwrite16=1 sentinel17_intercepted=1 import17_dup_rejected=1 export15_fail=1 reset_ov_rec02=1 reload_unsupported_continue=1",
            "active=0 bytes=0 clean=1",
        ]
        check(all(v in output for v in required) and "FAIL" not in output, "missing nano_contract checks")

        map_bytes = (self.out / "nano_contract.map").read_bytes()
        forbidden = [s.decode() for s in FORBIDDEN_NANO_SYMBOLS if s in map_bytes]
        check(not forbidden and b"libnova_das_nano.a" in map_bytes, f"nano_contract.map audit failed: {forbidden}")
        nm = EM.parent / "bin/llvm-nm.exe"
        syms = self.run("nano_consumer_symbols", nm, "-C", "nano_consumer.o")
        check(not re.search(r"\bdas::|std::(?:vector|basic_string|map|set|function|shared_ptr)<", syms),
              "vendor or STL symbols in nano_consumer.o")
        return output.splitlines()

    def audit(self, output, r2d_results, nano_results):
        required = ["PASS RELOAD-01 closure=11,22 last_bind_rollback=1 cancel=1 old_score=10",
                    "PASS RELOAD-03 drain=1 tick_boundary=2 blocked_writes=2 versions=2,2",
                    "PASS HOT-01 score=10->30 bonus=5 version=2",
                    "PASS HOT-02 old_revoked=1 new_deliveries=1 stale_deliveries=0",
                    "compiler res://v3.das:6 syntax error", "PASS SYNTAX v3_rejected=1 active=2 score=50",
                    "migration incompatible field type change field=7 from=Int64 to=Bool",
                    "PASS RELOAD-02 field=7 rejected=Int64->Bool last_migration_rollback=1 panic_rollback=1 score=70",
                    "PASS C20-SCHEMA exact_i32_to_u32_rejected=1 tombstone_reuse_drop_rejected=1 v2_score=53",
                    "active=0 bytes=0 clean=1"]
        check(all(value in output for value in required) and "FAIL" not in output, "missing runtime checks")
        nm = EM.parent / "bin/llvm-nm.exe"
        symbols = self.run("consumer-symbols", nm, "-C", "consumer.o", "core/libnova_script_reload.a")
        check(not re.search(r"\bdas::|std::(?:vector|basic_string|map|set|function|shared_ptr)<", symbols),
              "vendor or STL symbols in consumer or session")
        markers = {b"libnova_das_full.a", b"compileDaScript", b"libnova_script_reload.a", b"bridge.o"}
        with (self.out / "reload.map").open("rb") as stream:
            for line in stream:
                markers = {item for item in markers if item not in line}
                if not markers:
                    break
        check(not markers, f"interpreter or session absent from map {markers}")
        node = self.run("node", "node", "--version")
        imports = self.run("imports", "node", "-e",
                           "const m=new WebAssembly.Module(require('fs').readFileSync('reload.wasm'));"
                           "console.log(JSON.stringify(WebAssembly.Module.imports(m)))")
        check(json.loads(imports), "wasm imports")
        return dict(compiler=(self.out / "compiler.log").read_text().splitlines()[0], node=node,
                    libraries=dict(zip([p.name for p in self.archives], LOCK["HASHES"][self.target])),
                    nanoArchive=LOCK["digest"](self.nano_archive),
                    hostExeSha256=LOCK["digest"](self.host_exe),
                    binary=LOCK["digest"](self.out / "reload.wasm"),
                    r2dBinary=LOCK["digest"](self.out / "r2d_script_host.wasm"),
                    nanoContractBinary=LOCK["digest"](self.out / "nano_contract.wasm"),
                    results=output.splitlines(),
                    r2dResults=r2d_results,
                    nanoContractResults=nano_results)


def fingerprint():
    files = [file for directory in (RELOAD, MODULE, HERE) for file in directory.rglob("*")
             if file.suffix in {".cpp", ".h", ".hpp", ".das", ".py", ".txt"}]
    return {file.relative_to(ROOT).as_posix(): LOCK["digest"](file) for file in sorted(files)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=OUT)
    args = parser.parse_args()
    out_dir = args.output.resolve()
    check(not out_dir.is_relative_to(ROOT.parent), f"use an out-of-tree directory: {out_dir}")
    setup(out_dir)
    sources = fingerprint()
    project = (DEP / "CMakeLists.txt").read_text(encoding="utf-8")
    version = re.search(r"project\s*\(DAS VERSION ([0-9.]+)\)", project)
    check(version and version[1] == "0.6.6", "unexpected locked interpreter version")
    print("daScript", version[1], LOCK["REV"], flush=True)
    scan = runpy.run_path(str(ROOT / "scripts/check_docs.py"))["cpp_violations"]
    private_bridges = {"dascript_reload.cpp", "nano_contract_bridge.cpp"}
    for name in sources:
        path = ROOT / name
        if path.suffix in (".cpp", ".h", ".hpp") and RELOAD not in path.parents:
            text = path.read_text(encoding="utf-8")
            issues = list(scan(name, text))
            check(not issues and not re.search(r"\bstd\s*::", text), issues or name)
            if path.name not in private_bridges:
                check(not re.search(r"#\s*include\s*[<\"]daScript/|\bdas::", text), name)
    build = Build(out_dir)
    build.core()
    build.bridge()
    reload_output = build.exercise()
    r2d_results = build.exercise_r2d_script_host()
    nano_results = build.exercise_nano_contract()
    targets = {"wasm": build.audit(reload_output, r2d_results, nano_results)}
    check(sources == fingerprint(), "source tree changed during verification")
    report = dict(revision=LOCK["REV"], version=version[1], sources=sources, targets=targets, deterministic=True)
    (out_dir / "summary.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print("PASS wasm32 real daScript reload + DasScriptHost2D + Nano AOT 16-field contract, deterministic traces, zero Foundation leaks", flush=True)


if __name__ == "__main__":
    main()
