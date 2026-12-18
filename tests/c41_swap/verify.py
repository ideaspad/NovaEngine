"""End-to-end verifier for sealed 800 KB C41.wasm dynamic A -> B -> A hot-swap (Path A).

Reads sealed C41.wasm / C41.js / A.nvprog strictly read-only from active/shell/.
Set NOVA_C41_ROOT to the parent of active/ and restore/ (the default is
C:/AA/.temp/NovaEngine/M0-WEBGL-COMBINED). DASCRIPT_DIR selects the source
headers. NOVA_NODE overrides Node discovery on PATH. The verifier proves:
  1. Pre- and post-test SHA-256 of every sealed shell file matches active/seal.json,
     and C41.wasm Brotli (q11, lgwin 22) is exactly 803,454 B (< 1.2 MB).
  2. Offline wasm32 serializer (ADR-0012 compliant) compiles independent Game B (.das)
     into B.nvprog plus corrupted-envelope & wrong-binding negative .nvprog fixtures.
  3. Real Headless Chrome WebGL2 single page (page_load_count == 1) executes:
     A -> bad envelope reject (-66) & bad magic reject (-60) [A continues]
     -> bad binding reject (-65) & altered module hash reject (-67) [A continues]
     -> hot-swap B [independent rules, coords, events, rendered GPU pixels]
     -> hot-swap back to A [clean state restoration & stale-click isolation]
     with compilerEntryCount == 0, sourceReadCount == 0, 0 GL errors, 0 leaks.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

import brotli

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
TEMP_BASE = Path("C:/AA/.temp/NovaEngine")
# Child commands run from their own build directories.
C41_ROOT = Path(os.environ.get("NOVA_C41_ROOT") or TEMP_BASE / "M0-WEBGL-COMBINED").absolute()
SEALED_ROOT = C41_ROOT / "active"
SEALED_SHELL = SEALED_ROOT / "shell"
RESTORE_BUILD = C41_ROOT / "restore"
DAS_DIR = Path(os.environ.get("DASCRIPT_DIR") or TEMP_BASE / "deps/dascript-886801f9").absolute()
TC = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", TEMP_BASE / "TASK-008-03/toolchain"))
EM = TC / "emsdk/install/emscripten"
NODE = Path(os.environ.get("NOVA_NODE") or shutil.which("node") or "C:/nvm4w/nodejs/node.exe").absolute()
CHROME = Path("C:/Program Files/Google/Chrome/Application/chrome.exe")

# WP-14, 2026-12-17. Independently reviewed probes/combined rebuild using
# daScript 886801f9, RmlUi 58c75153 and Emscripten 3.1.41. JS and A retained
# their hashes. The new Wasm passed the complete single-page swap trace.
# Prior Wasm 229736154b253b8de5434aa5cd0d439a3246a6b2fca8580db41be823b0db27fa
# remains historical only (5,497,916 bytes raw, 800,885 bytes Brotli).
EXPECTED_SEAL_SHA256 = "c059816273673753214ffb74db7b8a51825b39c7bed68456a8ed71305f6943fa"
EXPECTED_C41_WASM_SHA256 = "d96b8a049a35cfeba4c3e0cd1f26140a92a2f20fdda34599bd3e7b355b80cbe3"
EXPECTED_C41_JS_SHA256 = "f6f141d621261d6f8e2ef09abcd304e7102ba91679058d2accde0b0a2349a4b6"
EXPECTED_A_NVPROG_SHA256 = "b74baa5889e04d5508ddb0cdf6af33a203ac469acb6fb6f531f49a07422041a1"
EXPECTED_C41_RAW_BYTES = 5497958
EXPECTED_C41_BROTLI_BYTES = 803454
BROTLI_BUDGET_BYTES = 1200000


def check(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    return sha256_bytes(path.read_bytes())


def hash_tree(folder: Path) -> dict[str, str]:
    return {
        p.relative_to(folder).as_posix(): sha256_file(p)
        for p in sorted(folder.rglob("*"))
        if p.is_file()
    }


def write_json(path: Path, value: object) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf8")


def prepare_environment(out_root: Path) -> dict[str, str]:
    check(TC.drive.lower() == "c:", f"Toolchain must reside on C:, got {TC}")
    check(NODE.is_file(), f"Missing Node executable (set NOVA_NODE or add node to PATH): {NODE}")
    env = os.environ.copy()
    paths = [p for p in env.get("PATH", "").split(os.pathsep) if p and not p.strip(' "').lower().startswith("f:")]
    env["PATH"] = os.pathsep.join(map(str, [EM, TC / "emsdk/install/bin", TC, *paths]))
    env["EM_CONFIG"] = str(TC / "emsdk/.emscripten")
    env["NOVA_TOOLCHAIN_ROOT"] = str(TC)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env["EMCC_CORES"] = "4"
    env["BINARYEN_CORES"] = "4"
    tmp_dir = out_root / "tmp"
    tmp_dir.mkdir(parents=True, exist_ok=True)
    env["TEMP"] = str(tmp_dir)
    env["TMP"] = str(tmp_dir)
    env["TMPDIR"] = str(tmp_dir)

    if not env.get("EM_CACHE"):
        cache_dir = out_root / "em_cache"
        if not cache_dir.exists():
            src_cache = C41_ROOT / "cache"
            if not src_cache.exists():
                src_cache = EM / "cache"
            shutil.copytree(src_cache, cache_dir)
        env["EM_CACHE"] = str(cache_dir)
    return env


def verify_sealed_shell(tag: str) -> dict[str, object]:
    seal_path = SEALED_ROOT / "seal.json"
    check(seal_path.is_file(), f"Missing seal.json: {seal_path}")
    seal_sha = sha256_file(seal_path)
    check(seal_sha == EXPECTED_SEAL_SHA256, f"{tag}: seal.json SHA-256 mismatch: {seal_sha}")
    seal = json.loads(seal_path.read_text(encoding="utf8"))

    actual_files = hash_tree(SEALED_SHELL)
    check(actual_files == seal["files"], f"{tag}: sealed shell file hashes differ from seal.json")
    check(actual_files.get("C41.wasm") == EXPECTED_C41_WASM_SHA256, f"{tag}: C41.wasm SHA-256 mismatch")
    check(actual_files.get("C41.js") == EXPECTED_C41_JS_SHA256, f"{tag}: C41.js SHA-256 mismatch")
    check(actual_files.get("A.nvprog") == EXPECTED_A_NVPROG_SHA256, f"{tag}: A.nvprog SHA-256 mismatch")

    c41_bytes = (SEALED_SHELL / "C41.wasm").read_bytes()
    check(len(c41_bytes) == EXPECTED_C41_RAW_BYTES, f"{tag}: C41.wasm raw bytes={len(c41_bytes)}")

    br_bytes = brotli.compress(c41_bytes, quality=11, lgwin=22)
    check(brotli.decompress(br_bytes) == c41_bytes, f"{tag}: C41.wasm Brotli roundtrip mismatch")
    check(
        len(br_bytes) == EXPECTED_C41_BROTLI_BYTES,
        f"{tag}: C41.wasm Brotli q11/lgwin22={len(br_bytes)} != {EXPECTED_C41_BROTLI_BYTES}",
    )
    check(len(br_bytes) < BROTLI_BUDGET_BYTES, f"{tag}: C41.wasm Brotli exceeds 1.2 MB budget")

    for lib_name in ("libnova_das_full.a", "libnova_das_uriparser.a"):
        check((RESTORE_BUILD / lib_name).is_file(), f"{tag}: missing library: {RESTORE_BUILD / lib_name}")
        lib_sha = sha256_file(RESTORE_BUILD / lib_name)
        expected_lib_sha = seal["inventory"]["objects"][lib_name]
        check(lib_sha == expected_lib_sha, f"{tag}: {lib_name} SHA-256 mismatch: {lib_sha}")

    return {
        "tag": tag,
        "sealSha256": seal_sha,
        "fileCount": len(actual_files),
        "files": actual_files,
        "c41WasmRawBytes": len(c41_bytes),
        "c41WasmBrotliBytes": len(br_bytes),
        "c41WasmSha256": actual_files["C41.wasm"],
        "c41JsSha256": actual_files["C41.js"],
        "aNvprogSha256": actual_files["A.nvprog"],
        "brotliVersion": brotli.__version__,
    }


def audit_adr0012() -> dict[str, object]:
    banned = re.compile(
        r"\bstd\s*::|using\s+namespace\s+std|"
        r"#\s*include\s*<(?:vector|string|string_view|map|unordered_map|set|unordered_set|"
        r"memory|array|optional|deque|functional|list|algorithm|variant|tuple)>"
    )
    checked_files: list[str] = []
    for path in sorted(HERE.rglob("*")):
        if path.is_file() and path.suffix in (".cpp", ".hpp", ".h", ".cc"):
            text = path.read_text(encoding="utf8")
            match = banned.search(text)
            check(match is None, f"ADR-0012 violation in {path.name}: {match.group(0) if match else ''}")
            checked_files.append(path.relative_to(ROOT).as_posix())
    check(len(checked_files) > 0, "No C++ files found for ADR-0012 audit")
    return {"passed": True, "checkedFiles": checked_files}


def run_logged(log_dir: Path, name: str, argv: list[str], env: dict[str, str], cwd: Path) -> subprocess.CompletedProcess[bytes]:
    log_dir.mkdir(parents=True, exist_ok=True)
    log_path = log_dir / f"{name}.log"
    t0 = time.monotonic()
    result = subprocess.run(argv, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, shell=False)
    elapsed = round(time.monotonic() - t0, 3)
    log_path.write_bytes(result.stdout)
    with (log_dir / "commands.jsonl").open("a", encoding="utf8") as f:
        print(json.dumps({"name": name, "argv": argv, "exit": result.returncode, "elapsedSec": elapsed}), file=f)
    check(
        result.returncode == 0,
        f"{name} failed (exit={result.returncode}), see {log_path}\n"
        + result.stdout.decode("utf8", errors="replace")[-2000:],
    )
    return result


def build_offline_writer(out_root: Path, env: dict[str, str], force_rebuild: bool = False) -> tuple[Path, Path]:
    writer_dir = out_root / "writer"
    writer_dir.mkdir(parents=True, exist_ok=True)
    writer_js = writer_dir / "nova_c41_nvprog_writer.js"
    writer_wasm = writer_dir / "nova_c41_nvprog_writer.wasm"
    stamp_path = writer_dir / "writer_stamp.json"

    input_hashes = {
        "nvprog_writer.cpp": sha256_file(HERE / "nvprog_writer.cpp"),
        "restore_host_module.hpp": sha256_file(ROOT / "probes/restore/restore_host_module.hpp"),
        "restore_envelope.hpp": sha256_file(ROOT / "probes/restore/restore_envelope.hpp"),
        "host_state.hpp": sha256_file(ROOT / "probes/script/host_state.hpp"),
        "libnova_das_full.a": sha256_file(RESTORE_BUILD / "libnova_das_full.a"),
        "libnova_das_uriparser.a": sha256_file(RESTORE_BUILD / "libnova_das_uriparser.a"),
        "dascriptDir": DAS_DIR.resolve().as_posix(),
        "restoreDir": RESTORE_BUILD.resolve().as_posix(),
        "opt": "-O1",
    }
    if (
        not force_rebuild
        and writer_js.is_file()
        and writer_wasm.is_file()
        and stamp_path.is_file()
        and json.loads(stamp_path.read_text(encoding="utf8")) == input_hashes
    ):
        print("[1/5] Reusing cached offline wasm32 nvprog serializer (input SHA-256 unchanged)...", flush=True)
        return writer_js, writer_wasm

    exports = (
        "['_nova_writer_alloc','_nova_writer_free','_nova_writer_serialize_script',"
        "'_nova_writer_get_ptr','_nova_writer_get_len','_nova_writer_get_payload_len',"
        "'_nova_writer_get_serializer_version','_nova_writer_get_binding_digest_lo',"
        "'_nova_writer_get_binding_digest_hi','_nova_writer_get_layout_digest_lo',"
        "'_nova_writer_get_layout_digest_hi','_nova_writer_get_error','_nova_writer_release']"
    )
    argv = [
        sys.executable,
        "-B",
        (EM / "em++.py").as_posix(),
        "-O1",
        "-DNDEBUG",
        "-std=c++17",
        "-Wall",
        "-Wextra",
        "-fno-rtti",
        "-fwasm-exceptions",
        "-msimd128",
        "-mnontrapping-fptoint",
        "-DDAS_ENABLE_EXCEPTIONS=1",
        "-DDAS_NO_ASSERTIONS=1",
        "-DDAS_FUSION=2",
        "-DDAS_ENABLE_DYN_INCLUDES=1",
        "-DSIZE_OF_VOID_P=4",
        "-D_EMSCRIPTEN_VER=1",
        "-I",
        (DAS_DIR / "include").as_posix(),
        "-I",
        (DAS_DIR / "3rdparty/fmt/include").as_posix(),
        "-I",
        (DAS_DIR / "3rdparty/uriparser/include").as_posix(),
        "-I",
        (RESTORE_BUILD / "das_gen/include").as_posix(),
        (HERE / "nvprog_writer.cpp").as_posix(),
        (RESTORE_BUILD / "libnova_das_full.a").as_posix(),
        (RESTORE_BUILD / "libnova_das_uriparser.a").as_posix(),
        "-sMODULARIZE=1",
        "-sEXPORT_NAME=createNovaC41Writer",
        "-sENVIRONMENT=node",
        "-sINVOKE_RUN=0",
        "-sALLOW_MEMORY_GROWTH=1",
        "-sINITIAL_MEMORY=33554432",
        "-sSTACK_SIZE=2097152",
        f"-sEXPORTED_FUNCTIONS={exports}",
        "-Wl,--gc-sections",
        "-o",
        writer_js.as_posix(),
    ]
    print("[1/5] Building offline wasm32 nvprog serializer...", flush=True)
    run_logged(writer_dir, "build_writer", argv, env, writer_dir)
    check(writer_js.is_file() and writer_wasm.is_file(), "Writer artifacts missing")
    write_json(stamp_path, input_hashes)
    return writer_js, writer_wasm


def build_game_b_bundles(out_root: Path, writer_js: Path, writer_wasm: Path, env: dict[str, str]) -> dict[str, object]:
    bundle_dir = out_root / "bundles"
    if bundle_dir.exists():
        shutil.rmtree(bundle_dir)
    bundle_dir.mkdir(parents=True, exist_ok=True)
    argv = [
        NODE.as_posix(),
        (HERE / "build_nvprog.cjs").as_posix(),
        writer_js.as_posix(),
        writer_wasm.as_posix(),
        (HERE / "game_b.das").as_posix(),
        bundle_dir.as_posix(),
        (SEALED_SHELL / "lock.json").as_posix(),
    ]
    print("[2/5] Compiling game_b.das -> B.nvprog & negative fixtures...", flush=True)
    res = run_logged(out_root / "logs", "build_bundles", argv, env, out_root)
    meta = json.loads(res.stdout.decode("utf8"))
    check(meta.get("status") == "ok", f"Unexpected bundle metadata: {meta}")
    b_bytes = (bundle_dir / "B.nvprog").read_bytes()
    a_bytes = (SEALED_SHELL / "A.nvprog").read_bytes()
    check(b_bytes[:8] == b"NVPROG01", "B.nvprog missing NVPROG01 magic")
    check(sha256_bytes(b_bytes) != sha256_bytes(a_bytes), "B.nvprog identical to A.nvprog")
    b_br = brotli.compress(b_bytes, quality=11, lgwin=22)
    check(brotli.decompress(b_br) == b_bytes, "B.nvprog Brotli roundtrip mismatch")
    meta["bNvprogBrotliBytes"] = len(b_br)
    write_json(bundle_dir / "bundle_meta.json", meta)
    return meta


def run_chrome_swap(out_root: Path, profile_dir: Path, env: dict[str, str]) -> dict[str, object]:
    import psutil

    run_dir = out_root / "chrome_run"
    if run_dir.exists():
        shutil.rmtree(run_dir)
    run_dir.mkdir(parents=True, exist_ok=True)

    argv = [
        NODE.as_posix(),
        (HERE / "chrome_runner.cjs").as_posix(),
        CHROME.as_posix(),
        HERE.as_posix(),
        SEALED_SHELL.as_posix(),
        (out_root / "bundles").as_posix(),
        run_dir.as_posix(),
        profile_dir.as_posix(),
    ]
    print("[3/5] Running Headless Chrome WebGL2 single-page A -> B -> A swap...", flush=True)
    t0 = time.monotonic()
    rss_samples: list[dict[str, int]] = []
    with (run_dir / "driver.log").open("wb") as log_file:
        proc = subprocess.Popen(argv, cwd=run_dir, env=env, stdout=log_file, stderr=subprocess.STDOUT, shell=False)
        pid_file = run_dir / "pid.txt"
        while proc.poll() is None:
            if pid_file.exists() and pid_file.stat().st_size > 0:
                try:
                    root_proc = psutil.Process(int(pid_file.read_text(encoding="utf8").strip()))
                    tree = [root_proc, *root_proc.children(recursive=True)]
                    rss_total = sum(p.memory_info().rss for p in tree)
                    rss_samples.append({
                        "epochMs": time.time_ns() // 1_000_000,
                        "rssBytes": rss_total,
                        "processes": len(tree),
                    })
                except (psutil.Error, ValueError):
                    pass
            time.sleep(0.05)
        rc = proc.wait(timeout=120)
    elapsed = round(time.monotonic() - t0, 3)
    write_json(run_dir / "rss.json", rss_samples)

    raw_path = run_dir / "raw.json"
    check(raw_path.is_file(), f"Chrome runner did not write raw.json (rc={rc})")
    raw = json.loads(raw_path.read_text(encoding="utf8"))
    check(rc == 0 and not raw.get("failure"), f"Chrome run failed (rc={rc}): {raw.get('failure')} | console={raw.get('console')}")
    raw["rssSummary"] = {
        "samples": len(rss_samples),
        "peakRssBytes": max((s["rssBytes"] for s in rss_samples), default=None),
        "elapsedSec": elapsed,
    }
    return raw


def validate_chrome_trace(out_root: Path, raw: dict[str, object]) -> dict[str, object]:
    print("[4/5] Validating trace, requests, provenance, and zero-leak invariants...", flush=True)
    run_dir = out_root / "chrome_run"
    trace = raw["result"]

    check(trace["pageLoadCount"] == 1, f"Expected pageLoadCount == 1, got {trace['pageLoadCount']}")
    check(trace["instances"] == 1, f"Expected instances == 1, got {trace['instances']}")
    check(trace["errors"] == [], f"Non-empty GL errors: {trace['errors']}")
    check(trace["uiLiveGeometries"] == 0, f"RmlUi geometry leak: {trace['uiLiveGeometries']}")
    check(trace["leaks"] == 0, f"Foundation/GL leak: {trace['leaks']}")

    req_lines = [line.split("\t") for line in (run_dir / "requests.txt").read_text(encoding="utf8").splitlines() if line]
    req_counts: dict[str, int] = {}
    for name, tag in req_lines:
        check(tag != "denied", f"Denied HTTP request observed: {name}")
        check(not name.endswith(".das"), f"Unexpected .das source fetch: {name}")
        req_counts[name] = req_counts.get(name, 0) + 1

    for once_file in ("index.html", "swap_driver.js", "host_bridge.js", "C41.js", "C41.wasm"):
        check(req_counts.get(once_file) == 1, f"Expected {once_file} fetched once, got {req_counts.get(once_file)}")
    check(req_counts.get("A.nvprog") == 2, f"Expected A.nvprog fetched twice (initial + restore), got {req_counts.get('A.nvprog')}")
    check(req_counts.get("B.nvprog") == 1, f"Expected B.nvprog fetched once, got {req_counts.get('B.nvprog')}")
    for neg_file in ("B_bad_envelope.nvprog", "B_bad_magic.nvprog", "B_bad_binding.nvprog", "B_altered_modhash.nvprog"):
        check(req_counts.get(neg_file) == 1, f"Expected {neg_file} fetched once, got {req_counts.get(neg_file)}")

    loads = trace["loads"]
    expected_loads = [
        ("load_A_initial", 0),
        ("reject_B_bad_envelope", -66),
        ("reject_B_bad_magic", -60),
        ("reject_B_bad_binding", -65),
        ("reject_B_altered_modhash", -67),
        ("swap_to_B", 0),
        ("swap_back_to_A", 0),
    ]
    check([(item["label"], item["rc"]) for item in loads] == expected_loads, f"Unexpected load sequence: {loads}")

    # restoreLoad records both successful swaps and rejected loads before shutdown.
    stages = [label for label, _ in expected_loads] + ["pre_shutdown"]
    provenance = trace.get("provenance")
    check(isinstance(provenance, list) and [p.get("stage") for p in provenance] == stages,
          f"Unexpected provenance sequence: {provenance}")
    for prov in provenance:
        for field in ("compilerEntryCount", "sourceReadCount"):
            value = prov.get(field)
            check(type(value) is int and value == 0, f"Expected {field} == 0 at {prov}")

    # Match the ordered state checkpoints emitted by swap_driver.js, including the
    # first idle tick after restoring A, when the queued B click must be gone.
    expected_frames = [
        ("A_initial", "A", 1, 0, 0),
        ("A_tick1_touch", "A", 1, 1, 10),
        ("A_tick2_after_bad_envelope", "A", 1, 2, 20),
        ("A_tick3_after_bad_binding", "A", 1, 3, 30),
        ("B_initial", "B", 2, 0, 0),
        ("B_tick1_base", "B", 2, 1, 25),
        ("B_tick2_combo", "B", 2, 2, 75),
        ("B_tick3_burst", "B", 2, 3, 140),
        ("B_tick6_expiry_recover", "B", 2, 6, 140),
        ("B_tick7_post_expiry", "B", 2, 7, 165),
        ("A_restored_initial", "A", 3, 0, 0),
        ("A_restored_tick1_idle", "A", 3, 1, 0),
        ("A_restored_tick2_touch", "A", 3, 2, 10),
    ]
    frames = trace.get("frames")
    check(isinstance(frames, list) and len(frames) == len(expected_frames),
          f"Expected {len(expected_frames)} swap frames")
    for frame, expected in zip(frames, expected_frames):
        actual = tuple(frame.get(key) for key in ("label", "program", "generation", "tick", "score"))
        check(actual == expected and all(type(v) is int for v in actual[2:]),
              f"Expected frame {expected}, got {actual}")

    check([t.get("label") for t in trace["touches"]] == ["A_touch_1", "B_touch_1", "A_restored_touch"],
          f"Unexpected touch sequence: {trace['touches']}")
    for touch in trace["touches"]:
        check(touch["trusted"] is True and touch["kind"] == "touch" and touch["hit"] == 1 and touch["duplicate"] == 0,
              f"Invalid touch record: {touch}")

    for png_name in ("a_initial.png", "a_after_touch.png", "b_initial.png", "b_active.png", "a_restored.png"):
        png_path = run_dir / png_name
        check(png_path.is_file() and png_path.stat().st_size > 1000, f"Missing/empty screenshot {png_name}")

    return {
        "pageLoadCount": trace["pageLoadCount"],
        "instances": trace["instances"],
        "requestCounts": req_counts,
        "loadResults": [{"label": l["label"], "rc": l["rc"], "blobBytes": l["blobBytes"], "loadMs": l["loadMs"]} for l in loads],
        "frameCount": len(trace["frames"]),
        "touchCount": len(trace["touches"]),
        "compilerEntryCount": 0,
        "sourceReadCount": 0,
        "glErrors": len(trace["errors"]),
        "uiLiveGeometries": trace["uiLiveGeometries"],
        "foundationLeaks": trace["leaks"],
        "screenshots": trace["screenshotFiles"],
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=TEMP_BASE / "c41_swap")
    parser.add_argument("--profile", type=Path, default=None)
    parser.add_argument("--rebuild-writer", action="store_true", help="Force rebuild of offline wasm32 writer")
    args = parser.parse_args()

    out_root = args.output.resolve()
    profile_dir = args.profile.resolve() if args.profile else (out_root / "chrome-profile")
    cache_dir = Path(os.environ["EM_CACHE"]).resolve() if os.environ.get("EM_CACHE") else out_root / "em_cache"
    for target in (out_root, profile_dir, cache_dir):
        for source in (SEALED_ROOT.resolve(), RESTORE_BUILD.resolve()):
            check(not target.is_relative_to(source) and not source.is_relative_to(target),
                  f"Output overlaps read-only C41 input: {target} and {source}")

    pre_seal = verify_sealed_shell("pre-test")
    env = prepare_environment(out_root)
    adr_audit = audit_adr0012()
    writer_js, writer_wasm = build_offline_writer(out_root, env, force_rebuild=args.rebuild_writer)
    bundle_meta = build_game_b_bundles(out_root, writer_js, writer_wasm, env)
    raw = run_chrome_swap(out_root, profile_dir, env)
    validation = validate_chrome_trace(out_root, raw)

    print("[5/5] Verifying post-test sealed shell byte integrity...", flush=True)
    post_seal = verify_sealed_shell("post-test")
    check(pre_seal["files"] == post_seal["files"], "Sealed shell modified during test!")

    summary = {
        "status": "PASS",
        "c41BrotliBytes": pre_seal["c41WasmBrotliBytes"],
        "c41RawBytes": pre_seal["c41WasmRawBytes"],
        "sealSha256": pre_seal["sealSha256"],
        "sealedByteIdenticalPrePost": pre_seal["files"] == post_seal["files"],
        "adr0012Audit": adr_audit,
        "bundleMeta": bundle_meta,
        "chrome": {
            "browser": raw.get("browser"),
            "device": raw["result"].get("device"),
            "httpPort": raw.get("httpPort"),
            "cdpPort": raw.get("cdpPort"),
            "profileDir": raw.get("profileDir"),
            "totalWallMs": raw.get("totalWallMs"),
            "rssSummary": raw.get("rssSummary"),
        },
        "validation": validation,
        "frames": raw["result"]["frames"],
        "touches": raw["result"]["touches"],
    }
    write_json(out_root / "summary.json", summary)
    print(
        f"PASS: C41 ({pre_seal['c41WasmBrotliBytes']:,} B Brotli) single-page A->B->A swap verified "
        f"(loads={[r['rc'] for r in validation['loadResults']]}, frames={validation['frameCount']}, "
        f"compiler=0, sourceRead=0, glErr=0, leaks=0, sealedSHA256=unchanged).",
        flush=True,
    )


if __name__ == "__main__":
    main()
