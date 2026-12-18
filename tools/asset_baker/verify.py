"""Build the WASM cooked-bundle reader and feed it the actual last-good publication after failure."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile

from fixtures.demo import base, image, populate, update
from nova_baker.registry import MAX_ASSETS, TARGETS, canonical, digest, guid
from nova_baker.cook import cook, tree_hash

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
READER = ROOT / "engine/asset/cook"
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti".split()


def require(value, message):
    if not value:
        raise RuntimeError(message)


def seed_sdk(out):
    """Reuse installed SDK libraries in the isolated cache, without modifying the SDK."""
    libs = Path("sysroot/lib/wasm32-emscripten")
    sdk = Path(shutil.which("em++")).resolve().parent / "cache" / libs
    target = out / "emscripten-cache" / libs
    target.mkdir(parents=True, exist_ok=True)
    for name in ("crt1.o", "crtbegin.o", "libc.a", "libc-debug.a", "libc++.a", "libc++abi.a",
                 "libc++abi-debug.a", "libcompiler_rt.a", "libdlmalloc.a", "libdlmalloc-debug.a",
                 "libhtml5.a", "libGL.a", "libal.a", "libstubs.a", "libstubs-debug.a", "libnoexit.a",
                 "libbulkmemory.a", "libwasm_workers_stub.a", "libwasm_workers_stub-debug.a"):
        if (sdk / name).is_file() and not (target / name).exists():
            shutil.copy2(sdk / name, target / name)


def verify_mixed_bundle(cases, drivers, run):
    """Exercise actual NAT2 output, dependencies and new asset kinds in the WASM reader."""
    src, out, cache = (cases / name for name in ("mixed-src", "mixed-out", "mixed-cache"))
    populate(src)
    update(src)

    def add(name, kind, number, data, deps=()):
        key = f"{number:016x}"
        (src / name).write_bytes(data)
        (src / (name + ".meta")).write_bytes(canonical({
            "type": kind, "guid": key, "dependencies": list(deps)}))
        return key

    tiles = [add(f"tile{i}.png", "Texture", 0x200 + i, image([i, 20, 10, 128])) for i in range(70)]
    atlas = add("ui.atlas", "Atlas", 0x300, canonical({
        "maxSize": 16, "maxPages": 5, "extrude": True, "premultiply": True}), tiles)
    # Transport fixture only. The cook reader does not rasterize fonts.
    font = add("ui.ttf", "Font", 0x301, b"\x00\x01\x00\x00" + bytes(32))
    style = add("hud.rcss", "UIStyle", 0x302, b"body { font-family: ui; }", [font])
    add("hud.rml", "UIDocument", 0x303, "<rml><body>得分</body></rml>".encode(), [style, atlas])
    add("game.das", "Script", 0x304, b"def tick() {}\n")
    add("level.bin", "Blob", 0x305, bytes(range(256)))
    profile = "web_webgl2"
    cold = cook(src, out, cache, profile)
    warm = cook(src, out, cache, profile)
    expected = 8 + len(tiles) + 6
    require(len(cold.rebuilt) == len(warm.hits) == expected and cold.manifest == warm.manifest,
            "mixed warm cache mismatch")
    tree = cold.manifest["tree"]
    blob = (out / "versions" / tree / (atlas + ".bin")).read_bytes()
    require(struct.unpack_from("<4sIIII", blob) == (b"NAT2", 3, 5, 70, 0), "mixed atlas metadata")
    readers = {}
    for abi, driver in drivers.items():
        result = run(abi + "_mixed", *driver, profile, expected, cwd=out)
        require("tree=" + tree in result and f"assets={expected} " in result and "leaks=0" in result, result)
        readers[abi] = result
    print("mixed NAT2 pages=5 tiles=70", readers["wasm"], flush=True)
    return {"manifest": digest((out / "cooked_manifest.json").read_bytes()), "tree": tree, "reader": readers["wasm"]}


def verify_large(cases, drivers, run):
    profile = "web_webgl2"
    src, out, cache = (cases / name for name in ("large-src", "large-out", "large-cache"))
    populate(src)
    (src / "hero.prefab").write_bytes(canonical(base(2)))
    (src / "hero.png").write_bytes(image([200, 100, 50, 128]))
    # Reverse GUID order forces a full-depth walk. Fan-out makes a real v1
    # manifest larger than the previous 1 MiB reader limit.
    count = 1100
    for n in range(count):
        name = f"{n}.material"
        deps = [f"{0x1000 + j:016x}" for j in range(n + 1, min(count, n + 49))]
        (src / name).write_bytes(canonical({"layer": n}))
        (src / (name + ".meta")).write_bytes(canonical({
            "type": "Material", "guid": f"{0x1000 + n:016x}", "dependencies": deps}))
    cold = cook(src, out, cache, profile)
    warm = cook(src, out, cache, profile)
    expected = count + 8
    require(len(cold.rebuilt) == len(warm.hits) == expected and cold.manifest == warm.manifest,
            "large warm cache mismatch")
    manifest = cold.manifest
    index = (out / "cooked_manifest.json").read_bytes()
    require(len(index) > 1024 * 1024, "large fixture too small")
    rows = manifest["assets"]
    for name, invalid in (
            ("duplicate", rows + [rows[0]]),
            ("oversize", [row | {"size": 128 * 1024 * 1024} for row in rows[:9]]),
            ("overcount", [rows[0] | {"guid": f"{i+1:016x}"} for i in range(MAX_ASSETS + 1)]),
            ("forward", [rows[0] | {"dependencies": [rows[1]["guid"]]}] + rows[1:])):
        (out / (name + ".json")).write_bytes(canonical(manifest | {"assets": invalid}))
    results = {}
    for abi, driver in drivers.items():
        results[abi] = run(abi + "_large", *driver, profile, expected, cwd=out)
        require("assets=" + str(expected) in results[abi] and "leaks=0" in results[abi], abi)
    print("large manifest bytes", len(index), results["wasm"], flush=True)
    return {"manifest": digest(index), "bytes": len(index), "tree": manifest["tree"], "reader": results["wasm"]}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    out = parser.parse_args().output.resolve()
    require(not out.is_relative_to(ROOT) and not ROOT.is_relative_to(out), "build outside the repository")
    out.mkdir(parents=True, exist_ok=True)
    cases = Path(tempfile.mkdtemp(prefix="publications-", dir=out))
    (out / "latest.txt").write_text(cases.name + "\n")
    env = dict(os.environ, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1",
               NOVA_COOK_TEST_ROOT=str(out))
    if not env.get("EM_CACHE"):
        env["EM_CACHE"] = str(out / "emscripten-cache")

    def run(label, *args, cwd=out, code=0, extra_env=None):
        cmd = list(map(str, args))
        cmd[0] = shutil.which(cmd[0]) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        run_env = dict(env, **extra_env) if extra_env else env
        result = subprocess.run(cmd, cwd=cwd, env=run_env, timeout=600, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT)
        (out / (label + ".log")).write_bytes(result.stdout)
        text = result.stdout.decode(errors="replace").replace("\r", "").strip()
        require(result.returncode == code, f"{label} exit {result.returncode}\n{text[-2000:]}")
        return text

    print(run("baker_tests", sys.executable, "-B", "-m", "unittest", "discover", "-s", HERE,
              "-p", "test_*.py"), flush=True)
    node_ver = run("node", "node", "--version")
    require(bool(re.match(r"^v2[0-9]\.", node_ver)), f"Node version >= 20 required, got {node_ver}")
    for source in [*READER.glob("*.hpp"), *READER.rglob("*.cpp")]:
        require(not re.search(r"\bstd::(?!(?:move|forward|swap|is_[\w]+)\b)|#include\s*<(vector|map|array|set|string|memory|algorithm|span)>",
                              source.read_text(encoding="utf-8")), source)
    drivers = {}
    for abi, compiler, min_prefix in (("wasm", "em++", "3.1."),):
        build = out / ("reader-" + abi)
        comp_ver = run(abi + "_version", compiler, "--version")
        require(min_prefix in comp_ver, f"compiler version {min_prefix}x required, got {comp_ver}")
        if not env.get("EM_FROZEN_CACHE"):
            seed_sdk(out)
        header = out / "standalone.cpp"
        header.write_text('#include "cooked_bundle.hpp"\n')
        trace = run(abi + "_header", compiler, *FLAGS, "-I" + str(ROOT / "engine/foundation"),
                    "-I" + str(READER), "-H", "-c", header, "-o", abi + "_header.o")
        require(not re.search(r"[/\\](windows.h|vulkan.h|gl.h|scene|scripting|rendering|platform|ui)\b",
                              trace, re.I), "unexpected header dependency")
        run(abi + "_configure", "emcmake", "cmake", "-G", "Ninja", "-S", READER, "-B", build,
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", "-DCMAKE_MAKE_PROGRAM=" + Path(shutil.which("ninja")).as_posix())
        run(abi + "_build", "cmake", "--build", build, "--clean-first", "--target", "nova_cook_reader_tests",
            "--parallel", env.get("CMAKE_BUILD_PARALLEL_LEVEL") or "4", "--verbose")
        require((build / "links.txt").read_text() == "nova_foundation", abi + " direct links")
        db = json.loads((build / "compile_commands.json").read_text())
        own = [row for row in db if Path(row["file"]).resolve().is_relative_to(READER)]
        require(len(own) == 2 and all(set(FLAGS) <= set(row["command"].split()) for row in own), abi + " flags")
        binary = build / "nova_cook_reader_tests.js"
        drivers[abi] = ["node", binary]

    summaries = {}
    for profile in TARGETS:
        folder = cases / profile
        src, live, clean = folder / "source", folder / "incremental", folder / "full"
        populate(src)
        (src / "hero.prefab").write_bytes(canonical(base(2)))
        cli = [sys.executable, "-B", HERE / "baker.py", "cook", src, "--profile", profile]
        inc = [*cli, "--output", live, "--cache", cases / "shared-cache"]
        first = json.loads(run(profile + "_cold", *inc))
        require(len(first["rebuilt"]) == 8, "target profile must affect cache keys")
        (src / "hero.png").write_bytes(image([200, 100, 50, 128]))
        changed = json.loads(run(profile + "_updated", *inc))
        require(set(changed["hits"]) == {guid("2"), guid("7")} and len(changed["rebuilt"]) == 6,
                profile + " dependency closure")
        full = json.loads(run(profile + "_clean", *cli, "--output", clean, "--cache", folder / "cold", "--clean"))
        index = (live / "cooked_manifest.json").read_bytes()
        require(index == (clean / "cooked_manifest.json").read_bytes(), "manifest differs")
        tree = changed["tree"]
        require(tree == full["tree"] == tree_hash(live / "versions" / tree) == tree_hash(clean / "versions" / tree),
                "artifact tree differs")
        before = tree_hash(live)
        (src / "hero.png").write_bytes(image([255, 255, 255, 255]))
        # Confirm --fail-last is rejected in production CLI.
        run(profile + "_no_prod_fail_last", *inc, "--fail-last", code=2)
        failure = json.loads(run(profile + "_interrupted", *inc, code=2,
                                 extra_env={"NOVA_BAKER_TEST_FAIL_LAST": "1"}))
        require(failure["code"] == "interrupted_before_commit" and failure["guid"] == guid("8"), failure)
        require(tree_hash(live) == before and (live / "cooked_manifest.json").read_bytes() == index, "rollback")
        outputs = {}
        for abi, driver in drivers.items():
            outputs[abi] = run(abi + "_" + profile, *driver, profile, cwd=live)
            require("tree=" + tree in outputs[abi] and "assets=8 pixel=100,50,25,128 field101=42 leaks=0"
                    in outputs[abi], abi + " stale publication")
        summaries[profile] = {"manifest": digest(index), "tree": tree, "reader": outputs["wasm"]}
        print(profile, "manifest", digest(index), outputs["wasm"], flush=True)
    summaries["mixed"] = verify_mixed_bundle(cases, drivers, run)
    summaries["large"] = verify_large(cases, drivers, run)
    (out / "results.json").write_text(json.dumps(summaries, sort_keys=True, indent=2) + "\n")
    print(f"PASS COOK-01..06 profiles={len(TARGETS)} readers={len(drivers)} headers={len(drivers)} interruptions={len(TARGETS)}")


if __name__ == "__main__":
    main()
