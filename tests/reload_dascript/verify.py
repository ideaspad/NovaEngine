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
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
MODULE = ROOT / "engine/modules/dascript/reload"
RELOAD = ROOT / "engine/scripting/reload"
RUNTIME2D = ROOT / "engine/runtime_2d"
TEMPLATES = ROOT / "templates/web"
WORLD_FIXTURE = ROOT / "tests/fixtures/p0_hud/p0_hud_world_rules.das"
BASE = Path("C:/AA/.temp/NovaEngine")
NOVA_TOOLCHAINS = Path.home() / ".nova_toolchains"
OUT = Path(tempfile.gettempdir()) / "nova-reload-dascript"
LOCK = runpy.run_path(str(MODULE.parent / "verify.py"))
DEFAULT_TC = NOVA_TOOLCHAINS if (NOVA_TOOLCHAINS / "emsdk").is_dir() else (BASE / "TASK-008-03/toolchain")
TC = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT") or DEFAULT_TC)
EM = TC / "emsdk/install/emscripten"
DEP = Path(os.environ.get("DASCRIPT_DIR") or LOCK["DAS"])
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -ffp-contract=off".split()
INCLUDES = ["-I" + str(p) for p in (MODULE, MODULE.parent, RELOAD, ROOT / "engine/foundation", ROOT / "engine/reflection")]
R2D_INCLUDES = [
    "-I" + str(p)
    for p in (
        RUNTIME2D,
        MODULE.parent,
        ROOT / "engine/foundation",
        ROOT / "engine/input",
        ROOT / "engine/camera/2d",
        ROOT / "engine/rendering/rhi",
        HERE,
    )
]
FORBIDDEN_SHIPPING_DEV_SYMBOLS = (
    b"InspectHostDevSnapshot",
    b"QueryHostDevErrorHistory",
    b"ResetHostDevErrorHistory",
    b"RegisterHostDevWatch",
    b"UnregisterHostDevWatch",
    b"SetHostDevClock",
    b"InspectReloadDevSnapshot",
    b"InspectReloadInstanceDevSnapshot",
    b"QueryReloadDevErrorHistory",
    b"ResetReloadDevErrorHistory",
    b"RegisterReloadDevWatch",
    b"UnregisterReloadDevWatch",
    b"SetReloadDevClock",
    b"DevInspectState",
    b"ReloadSessionDevState",
)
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


def resolve_em_tools(tc_root: Path):
    candidates = [
        tc_root / "emsdk/install/emscripten",
        tc_root / "emsdk/install/bin",
        tc_root / "tools/emscripten",
        tc_root / "tools/bin",
        tc_root / "bin",
        tc_root,
    ]
    search_path = os.pathsep.join([str(p) for p in candidates if p.is_dir()] + [os.environ.get("PATH", "")])
    em_dir = tc_root / "emsdk/install/emscripten"
    if not (em_dir / "em++.bat").is_file() and (tc_root / "tools/emscripten/em++.bat").is_file():
        em_dir = tc_root / "tools/emscripten"
    cxx = (em_dir / "em++.bat") if (em_dir / "em++.bat").is_file() else Path(shutil.which("em++", path=search_path) or str(em_dir / "em++.bat"))
    emcmake = (em_dir / "emcmake.bat") if (em_dir / "emcmake.bat").is_file() else Path(shutil.which("emcmake", path=search_path) or str(em_dir / "emcmake.bat"))
    nm_candidates = [em_dir.parent / "bin/llvm-nm.exe", tc_root / "emsdk/install/bin/llvm-nm.exe", tc_root / "tools/bin/llvm-nm.exe"]
    nm = next((p for p in nm_candidates if p.is_file()), None) or Path(shutil.which("llvm-nm", path=search_path) or str(em_dir.parent / "bin/llvm-nm.exe"))
    em_config = tc_root / "emsdk/.emscripten"
    if not em_config.is_file():
        env_cfg = os.environ.get("EM_CONFIG", "").strip()
        em_config = Path(env_cfg) if env_cfg and Path(env_cfg).is_file() else None
    return cxx, emcmake, nm, em_config


def setup(out_dir: Path, tc_root: Path):
    cxx, _emcmake, _nm, em_config = resolve_em_tools(tc_root)
    em_dir = cxx.parent
    paths = [str(p) for p in (em_dir, tc_root / "emsdk/install/bin", tc_root / "tools/bin", tc_root / "bin", tc_root) if p.is_dir()]
    paths += [
        p
        for p in os.environ.get("PATH", "").split(os.pathsep)
        if p and "w64devkit" not in p.lower()
    ]
    out_dir.mkdir(parents=True, exist_ok=True)
    em_cache_env = os.environ.get("EM_CACHE", "").strip()
    if em_cache_env:
        cache = Path(em_cache_env)
    else:
        cache = out_dir / "em-cache"
        cache.mkdir(exist_ok=True)
        for seed in (tc_root / "emsdk/cache", em_dir / "cache"):
            if not (cache / "sysroot_install.stamp").exists() and (seed / "sysroot_install.stamp").exists():
                shutil.copytree(seed / "sysroot", cache / "sysroot", dirs_exist_ok=True)
                shutil.copyfile(seed / "sysroot_install.stamp", cache / "sysroot_install.stamp")
                break
    os.environ.update(PATH=os.pathsep.join(paths), TMP=str(out_dir), TEMP=str(out_dir), TMPDIR=str(out_dir),
                      EM_CACHE=str(cache), PYTHONDONTWRITEBYTECODE="1", BINARYEN_CORES="4")
    if em_config is not None:
        os.environ["EM_CONFIG"] = str(em_config)


class Build:
    def __init__(self, out_dir: Path, das_dir: Path = DEP, das_cache: Path = LOCK["CACHE"],
                 tc_root: Path = TC, allow_custom_archives: bool = False):
        self.target = "wasm"
        self.out = out_dir / "verified" / self.target
        self.out.mkdir(parents=True, exist_ok=True)
        self.das_dir = das_dir
        self.das_cache = das_cache
        self.tc_root = tc_root
        self.allow_custom_archives = allow_custom_archives
        self.cxx, self.emcmake, self.nm, _ = resolve_em_tools(tc_root)
        self.commands = []
        self.archives = [das_cache / self.target / f"libnova_das_{name}.a" for name in ("full", "uriparser")]
        self.nano_archive = das_cache / self.target / "libnova_das_nano.a"
        self.host_exe = das_cache / "native/nova_daslang_host.exe"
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
        check(self.run("revision", "git", "rev-parse", "HEAD", cwd=self.das_dir) == LOCK["REV"], "daScript revision")
        check(not self.run("status", "git", "status", "--porcelain", cwd=self.das_dir), "modified vendor tree")
        LOCK["check_archives"](self.das_cache / self.target, self.target, allow_custom=self.allow_custom_archives)
        check(self.nano_archive.is_file(), f"missing {self.nano_archive}")
        check(self.host_exe.is_file(), f"missing {self.host_exe}")
        LOCK["require_min_emcc"](self.run("compiler", self.cxx, "--version"), (3, 1, 41))
        prefix = [self.emcmake, "cmake"]
        for label, source, options in [
                ("core", RELOAD, ["-DNOVA_BUILD_REFLECTION_TESTS=OFF"]),
                ("vendor", ROOT / "probes/script", ["-DDASCRIPT_DIR=" + self.das_dir.as_posix()])]:
            self.run(label, *prefix, "-G", "Ninja", "-S", source, "-B", label,
                     "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", *options)
        self.run("build", "cmake", "--build", "core", "--parallel", os.getenv("CMAKE_BUILD_PARALLEL_LEVEL", "4"),
                 "--target", "nova_script_reload")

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
        header.write_text('#include "script_host_2d.hpp"\n#include "script_world_api.hpp"\n')
        trace = self.run("r2d_header", *consumer, "-H", "-fsyntax-only", header)
        lower_trace = trace.lower().replace("\\", "/")
        check("dascript-886801f9" not in lower_trace and "/dascript/" not in lower_trace,
              "script_host_2d.hpp / script_world_api.hpp leaked daScript header")
        check(not re.search(r"/c\+\+/v1/(?:vector|string|map|unordered_map|set|list|deque|iostream)\b|bits/stl_", lower_trace),
              "script_host_2d.hpp / script_world_api.hpp leaked STL header")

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
        syms = self.run("r2d_consumer_symbols", self.nm, "-C", "r2d_consumer.o")
        check(not re.search(r"\bdas::|std::(?:vector|basic_string|map|set|function|shared_ptr)<", syms),
              "vendor or STL symbols in r2d_consumer.o")
        return output.splitlines()

    def exercise_ergonomics_and_shipping(self):
        # 1. Pure Foundation header closure check for dascript_diagnostics.hpp (Dev & Shipping).
        diag_hdr = self.out / "diag_header.cpp"
        diag_hdr.write_text('#include "dascript_diagnostics.hpp"\n')
        for label, extra in (("diag_header_dev", []), ("diag_header_ship", ["-DNOVA_SHIPPING=1"])):
            trace = self.run(label, self.cxx, *FLAGS, "-I" + str(MODULE.parent),
                             "-I" + str(ROOT / "engine/foundation"), "-fno-exceptions", *extra,
                             "-H", "-fsyntax-only", diag_hdr)
            low = trace.lower().replace("\\", "/")
            check("dascript-886801f9" not in low and "daScript/ast/" not in trace,
                  f"{label} leaked daScript header")
            check(not re.search(r"/c\+\+/v1/(?:vector|string|map|unordered_map|set|list|deque|iostream)\b|bits/stl_", low),
                  f"{label} leaked STL header")

        # 2. Dev ergonomics, structured diagnostics, state-preserving reload, rollback, and dev watch/inspect.
        combined_inc = [*INCLUDES, *R2D_INCLUDES]
        consumer = [self.cxx, *FLAGS, *combined_inc, "-fno-exceptions"]
        self.run("erg_consumer", *consumer, "-c", HERE / "test_dascript_ergonomics.cpp", "-o", "erg_consumer.o")
        exe_dev = self.out / "dascript_ergonomics.js"
        wasm_flags = ["-fwasm-exceptions", "-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0",
                      "-sEXIT_RUNTIME=1", "-sALLOW_MEMORY_GROWTH=1", "-sINITIAL_MEMORY=33554432",
                      "-sSTACK_SIZE=2097152"]
        self.run("erg_link", self.cxx, "-O1", "-Wl,--gc-sections", "-Wl,-Map=dascript_ergonomics.map",
                 "erg_consumer.o", "bridge.o", "r2d_bridge.o",
                 "core/libnova_script_reload.a", "core/reflection/libnova_reflection.a",
                 "core/lib/libnova_foundation.a", *self.archives, *wasm_flags, "-o", exe_dev)
        dev_out = self.run("erg_results", "node", exe_dev)
        dev_repeat = self.run("erg_results_repeat", "node", exe_dev)
        check(dev_out == dev_repeat, "non-deterministic dascript_ergonomics repeat trace")
        print(dev_out, flush=True)
        dev_required = [
            "PASS ERG-DIAG syntax_line=5 compile_line=5 policy=1 binding=1 runtime_panic_line=6 lkg_gen=1",
            "PASS ERG-MIGRATE preserved=30,5 added_default=42,7 perms_rejected=4 untombstoned_drop_rejected=1 v3=180",
            "PASS ERG-DEV-HOST fields=2 reload_ns=50000 steps=3 history=2 watch_events=9",
            "PASS ERG-DEV-SESSION ro_write_rejected=1 perm_downgrade_rejected=1 fields=5 v2_val=30",
            "PASS C19-RELOAD-EVOL alias_rename=73->health shield_default=25 bag_migrated=1 collisions_rejected=3 narrow_rejected=2 perm_rejected=1 strict_alias_rejected=1",
            "PASS C19-HOST-ALIAS same_id_rename=85 cross_id_migrated=85 hydrated=30,15 collisions_rejected=3 bad_evol_rejected=3 v3_total=130",
            "active=0 bytes=0 clean=1",
        ]
        check(all(v in dev_out for v in dev_required) and "FAIL" not in dev_out,
              "missing dascript_ergonomics checks")
        erg_syms = self.run("erg_consumer_symbols", self.nm, "-C", "erg_consumer.o")
        check(not re.search(r"\bdas::|std::(?:vector|basic_string|map|set|function|shared_ptr)<", erg_syms),
              "vendor or STL symbols in erg_consumer.o")

        # 3. Shipping exclusion build (-DNOVA_SHIPPING=1) + object & link-map zero-symbol audit!
        ship_def = ["-DNOVA_SHIPPING=1"]
        bridge_flags = [f for f in FLAGS if f != "-Werror"] + ["-Wno-unused-parameter"]
        self.run("reload_bridge_ship", self.cxx, *FLAGS, *ship_def, *INCLUDES, *self.vendor_flags,
                 "-c", MODULE / "dascript_reload.cpp", "-o", "reload_bridge_ship.o")
        self.run("r2d_bridge_ship", self.cxx, *bridge_flags, *ship_def, *R2D_INCLUDES, *self.vendor_flags,
                 "-c", RUNTIME2D / "script_bridge_das.cpp", "-o", "r2d_bridge_ship.o")
        self.run("ship_consumer", *consumer, *ship_def, "-c", HERE / "test_shipping_exclusion.cpp", "-o", "ship_consumer.o")
        exe_ship = self.out / "shipping_exclusion.js"
        self.run("ship_link", self.cxx, "-O1", "-Wl,--gc-sections", "-Wl,-Map=shipping_exclusion.map",
                 "ship_consumer.o", "reload_bridge_ship.o", "r2d_bridge_ship.o",
                 "core/libnova_script_reload.a", "core/reflection/libnova_reflection.a",
                 "core/lib/libnova_foundation.a", *self.archives, *wasm_flags, "-o", exe_ship)
        ship_out = self.run("ship_results", "node", exe_ship)
        print(ship_out, flush=True)
        check("PASS SHIPPING-EXCLUSION dev_inspect=0 host_v2=35 sess_v1=10 sess_v2_alias=27" in ship_out and
              "active=0 bytes=0 clean=1" in ship_out and "FAIL" not in ship_out,
              "missing shipping_exclusion checks")

        ship_obj_syms = self.run("ship_obj_symbols", self.nm, "-C",
                                 "reload_bridge_ship.o", "r2d_bridge_ship.o", "ship_consumer.o").encode("utf-8")
        ship_map = (self.out / "shipping_exclusion.map").read_bytes()
        leaked_obj = [s.decode() for s in FORBIDDEN_SHIPPING_DEV_SYMBOLS if s in ship_obj_syms]
        leaked_map = [s.decode() for s in FORBIDDEN_SHIPPING_DEV_SYMBOLS if s in ship_map]
        check(not leaked_obj, f"Shipping object files leaked dev watch/inspect symbols: {leaked_obj}")
        check(not leaked_map, f"Shipping link map leaked dev watch/inspect symbols: {leaked_map}")
        print("PASS SHIPPING-SYMBOL-AUDIT leaked_obj=0 leaked_map=0", flush=True)
        return {"devResults": dev_out.splitlines(), "shippingResults": ship_out.splitlines()}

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
                 "-cross_platform", "-ctx", contract_das.as_posix(), f"{gen_dir.as_posix()}/", cwd=self.das_dir)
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
            "-isystem", str(self.das_dir / "nano/include"),
            "-isystem", str(self.das_dir / "include"),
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
        syms = self.run("nano_consumer_symbols", self.nm, "-C", "nano_consumer.o")
        check(not re.search(r"\bdas::|std::(?:vector|basic_string|map|set|function|shared_ptr)<", syms),
              "vendor or STL symbols in nano_consumer.o")
        return output.splitlines()

    def exercise_world_modes(self):
        """Use one project script in two independently linked executables."""
        stage = self.out / "world_stage"
        gen = self.out / "world_gen"
        for directory in (stage, gen):
            directory.mkdir(exist_ok=True)
        source = WORLD_FIXTURE.read_bytes()
        # Keep the shared P0 game intact. Both VMs consume the exact same extended source.
        guards = {
            b"on_reset": b"""
    if (pres_receipt_id_at(world, 0u) != 0ul) {
        panic("reset leaked a live receipt")
    }
""",
            b"on_step": b"""
    if (world_sim_tick(world) == 1ul) {
        let first = pres_receipt_id_at(world, 0u)
        let middle = pres_receipt_id_at(world, 1u)
        let last = pres_receipt_id_at(world, 2u)
        if (first != 9ul || middle != 70ul || last != 4294967305ul ||
            pres_receipt_id_at(world, 3u) != 0ul || pres_receipt_id_at(world, 64u) != 0ul ||
            pres_receipt_id_at(world, 0xffffffffu) != 0ul) {
            panic("invalid active receipt index")
        }
        if (pres_receipt_status(world, first) != SCRIPT_RECEIPT_PUBLISHED ||
            pres_receipt_error(world, first) != 0u ||
            pres_receipt_status(world, middle) != SCRIPT_RECEIPT_FAILED ||
            pres_receipt_error(world, middle) != 1u) {
            panic("mixed receipt results")
        }
        if (!pres_receipt_ack(world, middle)) {
            panic("middle receipt ack")
        }
        if (pres_receipt_id_at(world, 1u) != last || pres_receipt_id_at(world, 2u) != 0ul ||
            pres_receipt_status(world, middle) != SCRIPT_RECEIPT_NONE) {
            panic("receipt hole")
        }
        if (!pres_receipt_ack(world, pres_receipt_id_at(world, 0u))) {
            panic("first receipt ack")
        }
        if (pres_receipt_id_at(world, 0u) != last) {
            panic("skipped receipt")
        }
        if (!pres_receipt_ack(world, pres_receipt_id_at(world, 0u))) {
            panic("last receipt ack")
        }
    }
    if (world_sim_tick(world) != 220ul && pres_receipt_id_at(world, 0u) != 0ul) {
        panic("stale receipt after drain")
    }
    let w11Tick = world_sim_tick(world)
    if (w11Tick == 100ul) {
        let rc = world_query_count_in_rect(world, -10.0f, -10.0f, 35.0f, 35.0f)
        let rad = world_query_count_in_radius(world, 0.0f, 0.0f, 25.0f)
        let nearHit = world_find_nearest_entity(world, 0.0f, 0.0f, 50.0f)
        let nearMiss = world_find_nearest_entity(world, 500.0f, 500.0f, 10.0f)
        if (rc != 3u || rad != 3u || nearHit != 100ul || nearMiss != 0ul) {
            panic("w11 spatial query mismatch")
        }
        if (!camera_add_trauma(world, 0.35f) ||
            !camera_set_world_bounds(world, -100.0f, -50.0f, 300.0f, 250.0f) ||
            !camera_set_pixel_snap(world, 16.0f) ||
            !camera_reset_shake(world)) {
            panic("w11 camera feel rejected")
        }
        let packed = int(rc) * 10000 + int(rad) * 1000 + int(nearHit) + int(nearMiss)
        stage_ui_bind_i32(world, "hud", "score_text", packed)
        return
    }
    if (w11Tick == 101ul) {
        let tieId = world_find_nearest_entity(world, 0.0f, 0.0f, 25.0f)
        if (!camera_set_pixel_snap(world, 0.0f)) {
            panic("w11 disable pixel snap failed")
        }
        stage_ui_bind_i32(world, "hud", "score_text", int(tieId))
        return
    }
    if (w11Tick >= 102ul && w11Tick <= 113ul) {
        let nanVal = read_action_x(world, 1ul)
        let negVal = read_action_y(world, 1ul)
        if (w11Tick == 102ul) { world_query_count_in_rect(world, 10.0f, 0.0f, 5.0f, 10.0f) }
        elif (w11Tick == 103ul) { world_query_count_in_rect(world, nanVal, 0.0f, 10.0f, 10.0f) }
        elif (w11Tick == 104ul) { world_query_count_in_radius(world, 0.0f, 0.0f, negVal) }
        elif (w11Tick == 105ul) { world_query_count_in_radius(world, 0.0f, 0.0f, nanVal) }
        elif (w11Tick == 106ul) { world_find_nearest_entity(world, 0.0f, 0.0f, negVal) }
        elif (w11Tick == 107ul) { world_find_nearest_entity(world, 0.0f, nanVal, 10.0f) }
        elif (w11Tick == 108ul) { camera_add_trauma(world, negVal) }
        elif (w11Tick == 109ul) { camera_add_trauma(world, nanVal) }
        elif (w11Tick == 110ul) { camera_set_world_bounds(world, 0.0f, 20.0f, 10.0f, 10.0f) }
        elif (w11Tick == 111ul) { camera_set_world_bounds(world, 0.0f, 0.0f, nanVal, 10.0f) }
        elif (w11Tick == 112ul) { camera_set_pixel_snap(world, negVal) }
        elif (w11Tick == 113ul) { camera_set_pixel_snap(world, nanVal) }
        // Attempt a follow-up op after invalid call: must be blocked by first-error latch!
        camera_reset_shake(world)
        return
    }
    if (w11Tick == 114ul) {
        camera_add_trauma(world, 0.25f)
        stage_ui_bind_i32(world, "hud", "score_text", 114)
        return
    }
    if (w11Tick == 200ul) {
        let c1 = input_consume_buffered(world, 10ul) ? 1 : 0
        let c2 = input_consume_buffered(world, 10ul) ? 1 : 0
        let cMiss = input_consume_buffered(world, 99ul) ? 1 : 0
        let m1 = input_has_combo_match(world, 7ul) ? 1 : 0
        let m2 = input_has_combo_match(world, 7ul) ? 1 : 0
        let mMiss = input_has_combo_match(world, 8ul) ? 1 : 0
        if (c1 != 1 || c2 != 0 || cMiss != 0 || m1 != 1 || m2 != 1 || mMiss != 0) {
            panic("w12 input buffer/combo mismatch")
        }
        if (!gameplay_trigger_hitstop(world, 0.15f) ||
            !gameplay_set_time_scale(world, 0.5f) ||
            !haptics_pulse(world, 2u, 0.75f, 0.25f, 180u)) {
            panic("w12 feel/haptics rejected")
        }
        let packed = c1 * 10000 + c2 * 1000 + m1 * 100 + m2 * 10 + mMiss
        stage_ui_bind_i32(world, "hud", "score_text", packed)
        return
    }
    if (w11Tick == 201ul) {
        if (input_consume_buffered(world, 0ul) || input_has_combo_match(world, 0ul)) {
            panic("w12 zero id unexpectedly matched")
        }
        if (!gameplay_trigger_hitstop(world, 0.0f) || !gameplay_trigger_hitstop(world, 4.0f) ||
            !gameplay_set_time_scale(world, 0.0f) || !gameplay_set_time_scale(world, 4.0f) ||
            !haptics_pulse(world, 3u, 1.5f, 2.0f, 9000u)) {
            panic("w12 boundary/clamping rejected")
        }
        stage_ui_bind_i32(world, "hud", "score_text", 201)
        return
    }
    if (w11Tick >= 202ul && w11Tick <= 214ul) {
        let nanVal = read_action_x(world, 1ul)
        let negVal = read_action_y(world, 1ul)
        let infVal = read_action_x(world, 2ul)
        if (w11Tick == 202ul) { gameplay_trigger_hitstop(world, negVal) }
        elif (w11Tick == 203ul) { gameplay_trigger_hitstop(world, nanVal) }
        elif (w11Tick == 204ul) { gameplay_trigger_hitstop(world, infVal) }
        elif (w11Tick == 205ul) { gameplay_trigger_hitstop(world, 4.25f) }
        elif (w11Tick == 206ul) { gameplay_set_time_scale(world, negVal) }
        elif (w11Tick == 207ul) { gameplay_set_time_scale(world, nanVal) }
        elif (w11Tick == 208ul) { gameplay_set_time_scale(world, infVal) }
        elif (w11Tick == 209ul) { gameplay_set_time_scale(world, 4.25f) }
        elif (w11Tick == 210ul) { haptics_pulse(world, 4u, 0.5f, 0.5f, 100u) }
        elif (w11Tick == 211ul) { haptics_pulse(world, 0u, negVal, 0.5f, 100u) }
        elif (w11Tick == 212ul) { haptics_pulse(world, 0u, 0.5f, negVal, 100u) }
        elif (w11Tick == 213ul) { haptics_pulse(world, 0u, nanVal, 0.5f, 100u) }
        elif (w11Tick == 214ul) { haptics_pulse(world, 0u, 0.5f, infVal, 100u) }
        // Follow-up ops after invalid call must be blocked by first-error latch!
        gameplay_set_time_scale(world, 1.0f)
        input_consume_buffered(world, 10ul)
        return
    }
    if (w11Tick == 215ul) {
        if (!gameplay_trigger_hitstop(world, 0.05f) ||
            !gameplay_set_time_scale(world, 1.0f) ||
            !haptics_pulse(world, 0u, 0.25f, 0.5f, 50u)) {
            panic("w12 recovery failed")
        }
        stage_ui_bind_i32(world, "hud", "score_text", 215)
        return
    }
    if (w11Tick == 220ul) {
        // CORE-27 dual-VM parity: 64-bit ActionId/ComboId (dash_strike=0x8195bb05ae1bec18),
        // lossless double world_fixed_dt, all 29 SCRIPT_ERR_* constants, M01..M04 & O01/W05.
        let dt64 = world_fixed_dt(world)
        let expectedDt = 1.0lf / 60.0lf
        if (dt64 != expectedDt || dt64 == double(float(expectedDt))) {
            panic("core27 world_fixed_dt precision lost")
        }
        if (SCRIPT_ERR_OK != 0 || SCRIPT_ERR_INVALID_ARGUMENT != 1 || SCRIPT_ERR_NOT_FOUND != 2 ||
            SCRIPT_ERR_INVALID_HANDLE != 7 || SCRIPT_ERR_VERSION_MISMATCH != 9 ||
            SCRIPT_ERR_CROSS_CONTEXT != 22 || SCRIPT_ERR_STALE_LEASE != 27 ||
            SCRIPT_ERR_BUFFER_TOO_SMALL != 28) {
            panic("core27 SCRIPT_ERR_* constant mismatch")
        }
        let dashStrike = 0x8195bb05ae1bec18ul
        let dashStrikeTrunc = 0x00000000ae1bec18ul
        let highAction = 0x123456789ABCDEF0ul
        let highActionTrunc = 0x000000009ABCDEF0ul
        if (input_declared_action_count(world) < 1u || input_read_action_at_id(world, 0u) != 1ul) {
            panic("core27 M01 declared action enum mismatch")
        }
        if (input_active_combo_match_count(world) != 1u ||
            input_active_combo_match_id_at(world, 0u) != dashStrike ||
            !input_has_combo_match(world, dashStrike) ||
            input_has_combo_match(world, dashStrikeTrunc)) {
            panic("core27 W02/M01 64-bit combo match mismatch")
        }
        if (input_buffered_action_count(world) != 2u ||
            input_buffered_action_id_at(world, 0u) != highAction ||
            input_consume_buffered(world, highActionTrunc) ||
            !input_consume_buffered(world, highAction) ||
            input_consume_buffered(world, highAction) ||
            input_buffered_action_count(world) != 1u) {
            panic("core27 W01/M01 64-bit buffered action mismatch")
        }
        // M02 + O01 + W05: receipts, ticket gen, unbounded nearest filtered UUID, world scale.
        if (pres_active_receipt_count(world) != 1u ||
            !pres_receipt_exists(world, 501ul) ||
            pres_receipt_exists(world, 999999ul) ||
            pres_receipt_handle_kind(world, 501ul) == 0u ||
            pres_receipt_handle_generation(world, 501ul) != 1u) {
            panic("core27 M02/O01/W05 receipt identity mismatch")
        }
        let wk = world_key(world)
        let pg = uint(world_program_generation(world))
        if (pres_validate_ticket_generation(world, wk, 501ul, pg) != uint(SCRIPT_ERR_OK) ||
            pres_validate_ticket_generation(world, wk, 0ul, pg) != uint(SCRIPT_ERR_INVALID_HANDLE) ||
            pres_validate_ticket_generation(world, 17ul, 501ul, pg) != uint(SCRIPT_ERR_INVALID_HANDLE) ||
            pres_validate_ticket_generation(world, wk + (1ul << 16ul), 501ul, pg) != uint(SCRIPT_ERR_CROSS_CONTEXT) ||
            pres_validate_ticket_generation(world, wk, 501ul, pg + 1u) != uint(SCRIPT_ERR_VERSION_MISMATCH)) {
            panic("core27 M02 ticket generation validation mismatch")
        }
        if (!world_find_nearest_entity_filtered_uuid(world, 5000.0f, 0.0f, 1u, true, 0u) ||
            !world_nearest_entity_hit(world) ||
            world_nearest_entity_uuid_lo(world) != 300ul) {
            panic("core27 M02 unbounded nearest filtered uuid (pos) mismatch")
        }
        if (!world_find_nearest_entity_filtered_uuid(world, 5000.0f, 0.0f, 1u, true, 2u) ||
            !world_nearest_entity_hit(world) ||
            world_nearest_entity_uuid_lo(world) != 77ul) {
            panic("core27 M02 unbounded nearest filtered uuid (bounds) mismatch")
        }
        if (entity_world_scale_x(world, 1u) != 2.5f || entity_world_scale_y(world, 1u) != 3.25f) {
            panic("core27 M02 entity world scale mismatch")
        }
        // M03: read-only UI feedback & virtual list queries.
        if (ui_state_theme_id(world) != "nova-dark" || ui_state_theme_generation(world) != 4ul ||
            ui_active_toast_count(world) != 2u || ui_state_queued_toast_count(world) != 1u ||
            ui_state_virtual_list_count(world) != 1u || !ui_state_has_pending_theme_switch(world) ||
            !ui_state_has_active_confirm(world) || !ui_state_active_confirm_armed(world) ||
            !ui_last_confirm_has_result(world) || ui_last_confirm_outcome(world) != 1u ||
            ui_last_confirm_request_tag(world) != 777ul || ui_last_confirm_window_id(world) != "confirm_quit" ||
            !ui_last_confirm_guard_blocked(world)) {
            panic("core27 M03 ui state feedback mismatch")
        }
        if (!ui_virtual_list_exists(world, "inv_list") || ui_virtual_list_exists(world, "missing_list") ||
            ui_virtual_list_total_count(world, "inv_list") != 120u ||
            ui_virtual_list_first_visible(world, "inv_list") != 10u ||
            ui_virtual_list_visible_count(world, "inv_list") != 8u ||
            ui_virtual_list_selected_index(world, "inv_list") != 12 ||
            ui_virtual_list_selected_key(world, "inv_list") != 9012ul ||
            ui_virtual_list_scroll_offset(world, "inv_list") != 160.0f ||
            ui_virtual_list_max_scroll_offset(world, "inv_list") != 1920.0f) {
            panic("core27 M03 ui virtual list mismatch")
        }
        // M04: Camera2D shake config, follow deadzone config & snapshot readback.
        if (!camera_snapshot_valid(world) || camera_snapshot_generation(world) != 9ul ||
            camera_snapshot_fixed_x(world) != 12.0f || camera_snapshot_fixed_y(world) != -8.0f ||
            camera_snapshot_fixed_zoom(world) != 1.5f || camera_snapshot_visual_zoom(world) != 1.5f ||
            !camera_snapshot_follow_enabled(world) || !camera_snapshot_reduced_motion(world) ||
            !camera_snapshot_pixel_snap(world) || !camera_snapshot_clamp_to_bounds(world)) {
            panic("core27 M04 camera snapshot mismatch")
        }
        if (!camera_configure_shake(world, 12.0f, 10.0f, 0.04f, 2.0f, 24.0f, true, 3u) ||
            !camera_configure_follow_deadzone(world, true, 0.2f, 32.0f, 18.0f, 4.0f, 0.1f, 64.0f, 0.15f, 1ul, 200ul, false)) {
            panic("core27 M04 camera config rejected")
        }
        stage_ui_bind_i32(world, "hud", "score_text", 27220)
        return
    }
    if (w11Tick == 221ul) {
        // CORE-27 negative fail-closed check: frequencyHz=0 must latch SCRIPT_ERR_INVALID_ARGUMENT.
        camera_configure_shake(world, 8.0f, 8.0f, 0.02f, 1.5f, 0.0f, false, 2u)
        if (first_error_code(world) != uint(SCRIPT_ERR_INVALID_ARGUMENT)) {
            panic("core27 invalid shake error code mismatch")
        }
        stage_ui_bind_i32(world, "hud", "score_text", 999)
        return
    }
""",
        }
        for entry, guard in guards.items():
            anchor = b"def " + entry + b"(var world : Runtime2DWorldCtx) {"
            check(source.count(anchor) == 1, f"missing unique world entry {entry!r}")
            source = source.replace(anchor, anchor + guard, 1)
        script = stage / "nova_project_rules.das"
        script.write_bytes(source)
        module = TEMPLATES / "runtime2d_nano_aot_module.das"
        shutil.copyfile(module, stage / "nova_runtime2d.das")
        (gen / "world_fixture.hpp").write_bytes(
            b'static constexpr char kWorldFixture[] = R"nova(' + source + b')nova";\n')
        substitutions = {"{{AOT_PROGRAM_ID}}": "world_fixture_v1",
                         "{{AOT_PROGRAM_HASH}}": hashlib.sha256(source).hexdigest(),
                         "{{FROZEN_LOCALE_KEYS_INIT}}": "",
                         "{{FROZEN_LOCALE_BUFFER_BYTES}}": "1",
                         "{{API_SCHEMA_SHA256}}": LOCK["digest"](module)}
        for suffix in ("hpp", "cpp"):
            name = "runtime2d_nano_aot_host." + suffix
            text = (TEMPLATES / (name + ".tmpl")).read_text(encoding="utf-8")
            for key, value in substitutions.items():
                text = text.replace(key, value)
            (gen / name).write_text(text, encoding="utf-8")
        traces = {mode: self.run_world_profile(mode, script, gen) for mode in ("interp", "nano")}
        check(traces["interp"] == traces["nano"], f"world mismatch {traces}")
        return traces

    def run_world_profile(self, mode, script, gen):
        nano = int(mode == "nano")
        common = [*R2D_INCLUDES, "-I" + str(gen), "-fno-exceptions"]
        link = ["core/lib/libnova_foundation.a", "-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0",
                "-sEXIT_RUNTIME=1", "-sALLOW_MEMORY_GROWTH=1", "-sSTACK_SIZE=2097152"]
        label = "world_" + mode
        exe = self.out / (label + ".js")
        self.run(label + "_consumer", self.cxx, *FLAGS, *common, f"-DNOVA_TEST_NANO={nano}",
                 "-c", HERE / "test_world_modes.cpp", "-o", label + ".o")
        if nano:
            self.run("world_codegen", self.host_exe, "utils/aot/main.das", "--", "-cross_platform", "-ctx",
                     script.as_posix(), gen.as_posix() + "/", cwd=self.das_dir)
            select_cpp = runpy.run_path(str(MODULE.parent / "standalone_cpp.py"))["select_cpp_api"]
            select_cpp(gen / "nova_project_rules.das.h", gen / "nova_project_rules.das.cpp", self.das_dir)
            flags = ["-std=c++20", "-O2", "-fno-rtti", "-fno-strict-aliasing", "-fwrapv",
                     "-msimd128", "-mnontrapping-fptoint", "-DDAS_NO_ASSERTIONS=1", "-DSIZE_OF_VOID_P=4",
                     "-D_EMSCRIPTEN_VER=1", "-isystem", self.das_dir / "nano/include",
                     "-isystem", self.das_dir / "include", *common]
            self.run("world_nano_link", self.cxx, *flags, label + ".o", gen / "nova_project_rules.das.cpp",
                     gen / "runtime2d_nano_aot_host.cpp", *link, self.nano_archive,
                     "-Wl,-Map=world_nano.map", "-o", exe)
            symbols = (self.out / "world_nano.map").read_bytes()
            check(b"libnova_das_nano.a" in symbols and not any(s in symbols for s in FORBIDDEN_NANO_SYMBOLS),
                  "world nano contains compiler frontend or lacks the Nano runtime")
        else:
            self.run("world_interp_link", self.cxx, "-O1", "-fwasm-exceptions", label + ".o",
                     "r2d_bridge.o", *link, *self.archives, "-sINITIAL_MEMORY=33554432", "-o", exe)
        trace = self.run(label + "_run", "node", exe)
        check(trace == self.run(label + "_repeat", "node", exe), f"{mode} world replay diverged")
        check("PASS WORLD receipts reset sparse mixed compacted empty" in trace, f"{mode} missing receipt checks")
        check("PASS WORLD w11_gameplay_parity rejected=12 recovered=1" in trace, f"{mode} missing Wave 11 gameplay parity checks")
        check("PASS WORLD w12_feel_input_parity rejected=13 recovered=1" in trace, f"{mode} missing Wave 12 feel/input parity checks")
        check("PASS WORLD reload_rejected_continue=1 active=0 bytes=0" in trace, f"{mode} replay incomplete")
        ticks = [line for line in trace.splitlines()
                 if line.startswith("WORLD tick=") or line.startswith("WORLD w11_") or line.startswith("WORLD w12_")]
        check(len(ticks) == 6, f"{mode} missing tick trace: {ticks}")
        return ticks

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
        symbols = self.run("consumer-symbols", self.nm, "-C", "consumer.o", "core/libnova_script_reload.a")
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
                    libraries={p.name: LOCK["digest"](p) for p in self.archives},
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
    files.extend([WORLD_FIXTURE, MODULE.parent / "standalone_cpp.py", *TEMPLATES.glob("runtime2d_nano_aot_*")])
    return {file.relative_to(ROOT).as_posix(): LOCK["digest"](file) for file in sorted(files)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    LOCK["add_dependency_args"](parser)
    parser.add_argument("--output", type=Path, default=OUT)
    parser.add_argument("--toolchain-root", type=Path, default=os.environ.get("NOVA_TOOLCHAIN_ROOT") or DEFAULT_TC)
    parser.add_argument("--allow-custom-archives", action="store_true",
                        help="Accept daScript archives built with a newer Emscripten version (>= 3.1.41)")
    args = parser.parse_args()
    out_dir = args.output.resolve()
    das_dir = args.dascript_dir.resolve()
    das_cache = args.das_cache.resolve()
    tc_root = args.toolchain_root.resolve()
    check(not out_dir.is_relative_to(ROOT), f"use an out-of-tree directory: {out_dir}")
    if args.preflight_only:
        LOCK["check_dascript"](das_dir)
        LOCK["check_archives"](das_cache / "wasm", "wasm", allow_custom=args.allow_custom_archives)
        cxx, emcmake, nm, _ = resolve_em_tools(tc_root)
        check(cxx.is_file(), f"missing em++: {cxx}")
        check(emcmake.is_file(), f"missing emcmake: {emcmake}")
        check(nm.is_file(), f"missing llvm-nm: {nm}")
        print(f"PASS preflight reload_dascript daScript={das_dir} cache={das_cache} toolchain={tc_root}")
        return
    setup(out_dir, tc_root)
    sources = fingerprint()
    project = (das_dir / "CMakeLists.txt").read_text(encoding="utf-8")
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
    build = Build(out_dir, das_dir=das_dir, das_cache=das_cache, tc_root=tc_root,
                  allow_custom_archives=args.allow_custom_archives)
    build.core()
    build.bridge()
    reload_output = build.exercise()
    r2d_results = build.exercise_r2d_script_host()
    ergonomics_results = build.exercise_ergonomics_and_shipping()
    nano_results = build.exercise_nano_contract()
    targets = {"wasm": build.audit(reload_output, r2d_results, nano_results)}
    targets["wasm"]["ergonomicsAndShipping"] = ergonomics_results
    targets["wasm"]["worldModes"] = build.exercise_world_modes()
    check(sources == fingerprint(), "source tree changed during verification")
    report = dict(revision=LOCK["REV"], version=version[1], sources=sources, targets=targets, deterministic=True)
    (out_dir / "summary.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print("PASS wasm32 real daScript reload + DasScriptHost2D + Nano AOT 16-field contract, deterministic traces, zero Foundation leaks", flush=True)


if __name__ == "__main__":
    main()
