"""Build the WASM cooked-bundle reader and feed it the actual last-good publication after failure."""
import sys

sys.dont_write_bytecode = True

import argparse
import json
import math
import os
from pathlib import Path
import re
import shutil
import stat
import struct
import subprocess
import tempfile

from fixtures.demo import base, image, populate, update
from nova_baker.registry import MAX_ASSETS, TARGETS, canonical, digest, guid
from nova_baker.cook import cook, tree_hash

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
READER = ROOT / "engine/asset/cook"
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti".split()
DEFAULT_SUBPROCESS_TIMEOUT_S = 600


def require(value, message):
    if not value:
        raise RuntimeError(message)


def _repo_roots(root: Path = ROOT) -> tuple[Path, ...]:
    resolved = root.resolve()
    roots = [resolved]
    parent = resolved.parent
    if parent != resolved and (parent / ".git").exists():
        roots.append(parent)
    return tuple(roots)


def is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag)


def _is_root_path(path: Path) -> bool:
    return path == path.parent or (bool(path.anchor) and path == Path(path.anchor)) or len(path.parts) <= 1


def _reject_reparse_ancestors(path: Path, *, what: str) -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if is_reparse_point(ancestor):
            raise RuntimeError(f"{what}: symlink or NTFS junction is not allowed: {ancestor}")


def validate_output_dir(raw_output, *, repo_roots=None, what: str = "output") -> Path:
    """Validate that an output/temp directory is safe, non-reparse, non-root, and outside the repository."""
    if not isinstance(raw_output, (str, Path)):
        raise RuntimeError(f"{what}: expected a path string or Path")
    text = str(raw_output)
    if not text or not text.strip():
        raise RuntimeError(f"{what}: path must be non-empty")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise RuntimeError(f"{what}: forbidden control or surrogate character in path")
    raw = Path(text)
    if raw.drive and not raw.root:
        raise RuntimeError(f"{what}: drive-relative path is not allowed: {text}")
    non_drive = raw.parts[1:] if raw.drive else raw.parts
    if any(":" in part for part in non_drive):
        raise RuntimeError(f"{what}: alternate data stream or invalid colon in path: {text}")

    # Walk un-normalized components first so '..' cannot mask a symlink or junction segment.
    if raw.is_absolute():
        cur = Path(raw.anchor)
        walk_parts = raw.parts[1:] if raw.anchor else raw.parts
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd, what=f"{what} cwd")
        cur = cwd
        walk_parts = raw.parts
    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and is_reparse_point(cur):
                raise RuntimeError(f"{what}: symlink or NTFS junction is not allowed: {cur}")
        else:
            cur = cur / part
            if is_reparse_point(cur):
                raise RuntimeError(f"{what}: symlink or NTFS junction is not allowed: {cur}")

    normalized = Path(os.path.abspath(text))
    require(not _is_root_path(normalized), f"{what}: path cannot be a drive or filesystem root: {normalized}")
    _reject_reparse_ancestors(normalized, what=what)

    try:
        st = os.lstat(normalized)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise RuntimeError(f"{what}: path exists and is not a directory: {normalized}")

    resolved = normalized.resolve()
    require(not _is_root_path(resolved), f"{what}: resolved path cannot be a drive or filesystem root: {resolved}")
    roots = _repo_roots() if repo_roots is None else tuple(Path(r).resolve() for r in repo_roots)
    for root in roots:
        for candidate in (normalized, resolved):
            require(
                not candidate.is_relative_to(root) and not root.is_relative_to(candidate),
                f"{what}: build outside the repository ({candidate})",
            )
    return resolved


def parse_strict_json(raw, *, context: str = "json"):
    """Parse UTF-8 JSON strictly, rejecting BOM, NUL, surrogates, duplicate keys, and NaN/Infinity."""
    if isinstance(raw, (bytes, bytearray)):
        data = bytes(raw)
        if data.startswith(b"\xef\xbb\xbf"):
            raise RuntimeError(f"{context}: UTF-8 BOM is forbidden")
        if b"\x00" in data:
            raise RuntimeError(f"{context}: NUL byte is forbidden")
        try:
            text = data.decode("utf-8", errors="strict")
        except UnicodeDecodeError as exc:
            raise RuntimeError(f"{context}: invalid UTF-8 JSON: {exc}") from exc
    elif isinstance(raw, str):
        if raw.startswith("\ufeff"):
            raise RuntimeError(f"{context}: UTF-8 BOM is forbidden")
        if "\x00" in raw:
            raise RuntimeError(f"{context}: NUL byte is forbidden")
        text = raw
    else:
        raise RuntimeError(f"{context}: expected JSON str or bytes")

    def _check_str(value: str) -> str:
        if "\x00" in value or any(0xD800 <= ord(ch) <= 0xDFFF for ch in value):
            raise RuntimeError(f"{context}: forbidden NUL or surrogate in JSON string")
        return value

    def _unique_object(pairs):
        obj = {}
        for k, v in pairs:
            _check_str(k)
            if k in obj:
                raise RuntimeError(f"{context}: duplicate JSON key {k!r}")
            obj[k] = v
        return obj

    def _reject_constant(token):
        raise RuntimeError(f"{context}: forbidden JSON constant {token!r}")

    def _strict_float(token):
        val = float(token)
        if not math.isfinite(val):
            raise RuntimeError(f"{context}: non-finite JSON number {token!r}")
        return val

    try:
        parsed = json.loads(
            text,
            object_pairs_hook=_unique_object,
            parse_constant=_reject_constant,
            parse_float=_strict_float,
        )
    except RuntimeError:
        raise
    except (json.JSONDecodeError, ValueError, RecursionError) as exc:
        raise RuntimeError(f"{context}: malformed JSON: {exc}") from exc

    stack = [parsed]
    while stack:
        cur = stack.pop()
        if type(cur) is str:
            _check_str(cur)
        elif type(cur) is dict:
            for k, v in cur.items():
                _check_str(k)
                stack.append(v)
        elif type(cur) is list:
            stack.extend(cur)
    return parsed


def _validate_timeout(timeout) -> float:
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)) or not math.isfinite(timeout) or timeout <= 0:
        raise RuntimeError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return float(timeout)


def seed_sdk(out):
    """Reuse installed SDK libraries in the isolated cache, without modifying the SDK."""
    emxx = shutil.which("em++")
    require(bool(emxx), "em++ not found in PATH")
    libs = Path("sysroot/lib/wasm32-emscripten")
    sdk = Path(emxx).resolve().parent / "cache" / libs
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
    require("wasm" in drivers, "missing wasm reader driver")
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
    index = (out / "cooked_manifest.json").read_bytes()
    parsed_manifest = parse_strict_json(index, context="mixed cooked_manifest.json")
    require(isinstance(parsed_manifest, dict), "mixed cooked_manifest.json must be an object")
    tree = cold.manifest["tree"]
    blob = (out / "versions" / tree / (atlas + ".bin")).read_bytes()
    require(struct.unpack_from("<4sIIII", blob) == (b"NAT2", 3, 5, 70, 0), "mixed atlas metadata")
    readers = {}
    for abi, driver in sorted(drivers.items()):
        result = run(abi + "_mixed", *driver, profile, expected, cwd=out)
        require("tree=" + tree in result and f"assets={expected} " in result and "leaks=0" in result, result)
        readers[abi] = result
    print("mixed NAT2 pages=5 tiles=70", readers["wasm"], flush=True)
    return {"manifest": digest(index), "reader": readers["wasm"], "tree": tree}


def verify_large(cases, drivers, run):
    require("wasm" in drivers, "missing wasm reader driver")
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
    parsed_manifest = parse_strict_json(index, context="large cooked_manifest.json")
    require(isinstance(parsed_manifest, dict), "large cooked_manifest.json must be an object")
    rows = manifest["assets"]
    for name, invalid in (
            ("duplicate", rows + [rows[0]]),
            ("oversize", [row | {"size": 128 * 1024 * 1024} for row in rows[:9]]),
            ("overcount", [rows[0] | {"guid": f"{i+1:016x}"} for i in range(MAX_ASSETS + 1)]),
            ("forward", [rows[0] | {"dependencies": [rows[1]["guid"]]}] + rows[1:])):
        (out / (name + ".json")).write_bytes(canonical(manifest | {"assets": invalid}))
    results = {}
    for abi, driver in sorted(drivers.items()):
        results[abi] = run(abi + "_large", *driver, profile, expected, cwd=out)
        require("assets=" + str(expected) in results[abi] and "leaks=0" in results[abi], abi)
    print("large manifest bytes", len(index), results["wasm"], flush=True)
    return {"bytes": len(index), "manifest": digest(index), "reader": results["wasm"], "tree": manifest["tree"]}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    out = validate_output_dir(parser.parse_args().output)
    out.mkdir(parents=True, exist_ok=True)
    require(not is_reparse_point(out) and stat.S_ISDIR(os.lstat(out).st_mode) and out.resolve() == out,
            f"output directory failed post-create containment check: {out}")
    cases = Path(tempfile.mkdtemp(prefix="publications-", dir=out))
    require(not is_reparse_point(cases) and cases.resolve().is_relative_to(out),
            f"temp directory escaped output root: {cases}")
    (out / "latest.txt").write_text(cases.name + "\n", encoding="utf-8")
    os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out),
               PYTHONDONTWRITEBYTECODE="1", NOVA_COOK_TEST_ROOT=str(out))
    if not env.get("EM_CACHE"):
        env["EM_CACHE"] = str(out / "emscripten-cache")
    else:
        validate_output_dir(env["EM_CACHE"], what="EM_CACHE")

    def run(label, *args, cwd=out, code=0, extra_env=None, timeout=DEFAULT_SUBPROCESS_TIMEOUT_S):
        require(
            isinstance(label, str) and bool(label)
            and not any(ch in label for ch in ("/", "\\", ":", "\x00", "\r", "\n")),
            f"invalid log label {label!r}",
        )
        timeout_s = _validate_timeout(timeout)
        require(bool(args), f"{label}: empty subprocess command")
        cmd = []
        for raw_arg in args:
            piece = str(raw_arg)
            require(bool(piece) and not any(ch in piece for ch in ("\x00", "\r", "\n")),
                    f"{label}: invalid subprocess argument {raw_arg!r}")
            cmd.append(piece)
        cwd_path = Path(cwd)
        require(not is_reparse_point(cwd_path) and cwd_path.is_dir(), f"{label}: invalid cwd {cwd_path}")
        cmd[0] = shutil.which(cmd[0]) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            comspec = os.environ.get("COMSPEC") or shutil.which("cmd") or "cmd.exe"
            cmd = [comspec, "/c", *cmd]
        run_env = dict(env, **extra_env) if extra_env else dict(env)
        run_env["PYTHONDONTWRITEBYTECODE"] = "1"
        try:
            result = subprocess.run(
                cmd,
                cwd=cwd_path,
                env=run_env,
                timeout=timeout_s,
                shell=False,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                check=False,
            )
        except subprocess.TimeoutExpired as exc:
            partial = exc.stdout if isinstance(exc.stdout, (bytes, bytearray)) else (
                exc.stdout.encode("utf-8", errors="replace") if isinstance(exc.stdout, str) else b""
            )
            (out / (label + ".log")).write_bytes(bytes(partial))
            raise RuntimeError(f"{label} timed out after {timeout_s}s") from exc
        (out / (label + ".log")).write_bytes(result.stdout)
        text = result.stdout.decode(errors="replace").replace("\r", "").strip()
        require(result.returncode == code, f"{label} exit {result.returncode}\n{text[-2000:]}")
        return text

    print(run("baker_tests", sys.executable, "-B", "-m", "unittest", "discover", "-s", HERE,
              "-p", "test_*.py"), flush=True)
    node_ver = run("node", "node", "--version")
    require(bool(re.match(r"^v2[0-9]\.", node_ver)), f"Node version >= 20 required, got {node_ver}")
    reader_sources = sorted([*READER.glob("*.hpp"), *READER.rglob("*.cpp")],
                            key=lambda p: p.relative_to(READER).as_posix())
    for source in reader_sources:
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
        header.write_text('#include "cooked_bundle.hpp"\n', encoding="utf-8")
        trace = run(abi + "_header", compiler, *FLAGS, "-I" + str(ROOT / "engine/foundation"),
                    "-I" + str(READER), "-H", "-c", header, "-o", abi + "_header.o")
        require(not re.search(r"[/\\](windows.h|vulkan.h|gl.h|scene|scripting|rendering|platform|ui)\b",
                              trace, re.I), "unexpected header dependency")
        ninja = shutil.which("ninja")
        require(bool(ninja), "ninja not found in PATH")
        run(abi + "_configure", "emcmake", "cmake", "-G", "Ninja", "-S", READER, "-B", build,
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", "-DCMAKE_MAKE_PROGRAM=" + Path(ninja).as_posix())
        run(abi + "_build", "cmake", "--build", build, "--clean-first", "--target", "nova_cook_reader_tests",
            "--parallel", env.get("CMAKE_BUILD_PARALLEL_LEVEL") or "4", "--verbose")
        require((build / "links.txt").read_text(encoding="utf-8") == "nova_foundation", abi + " direct links")
        db = parse_strict_json((build / "compile_commands.json").read_bytes(),
                               context=abi + " compile_commands.json")
        require(isinstance(db, list), abi + " compile_commands.json must be a JSON array")
        own = sorted(
            (row for row in db
             if isinstance(row, dict) and isinstance(row.get("file"), str) and isinstance(row.get("command"), str)
             and Path(row["file"]).resolve().is_relative_to(READER)),
            key=lambda row: Path(row["file"]).as_posix(),
        )
        require(len(own) == 2 and all(set(FLAGS) <= set(row["command"].split()) for row in own), abi + " flags")
        binary = build / "nova_cook_reader_tests.js"
        drivers[abi] = ["node", binary]

    summaries = {}
    for profile in sorted(TARGETS):
        folder = cases / profile
        src, live, clean = folder / "source", folder / "incremental", folder / "full"
        populate(src)
        (src / "hero.prefab").write_bytes(canonical(base(2)))
        cli = [sys.executable, "-B", HERE / "baker.py", "cook", src, "--profile", profile]
        inc = [*cli, "--output", live, "--cache", cases / "shared-cache"]
        first = parse_strict_json(run(profile + "_cold", *inc), context=profile + "_cold")
        require(isinstance(first, dict) and len(first["rebuilt"]) == 8, "target profile must affect cache keys")
        (src / "hero.png").write_bytes(image([200, 100, 50, 128]))
        changed = parse_strict_json(run(profile + "_updated", *inc), context=profile + "_updated")
        require(isinstance(changed, dict) and set(changed["hits"]) == {guid("2"), guid("7")}
                and len(changed["rebuilt"]) == 6,
                profile + " dependency closure")
        full = parse_strict_json(
            run(profile + "_clean", *cli, "--output", clean, "--cache", folder / "cold", "--clean"),
            context=profile + "_clean",
        )
        require(isinstance(full, dict), profile + " clean response must be an object")
        index = (live / "cooked_manifest.json").read_bytes()
        parsed_index = parse_strict_json(index, context=profile + " cooked_manifest.json")
        require(isinstance(parsed_index, dict), profile + " cooked_manifest.json must be an object")
        require(index == (clean / "cooked_manifest.json").read_bytes(), "manifest differs")
        tree = changed["tree"]
        require(tree == full["tree"] == tree_hash(live / "versions" / tree) == tree_hash(clean / "versions" / tree),
                "artifact tree differs")
        before = tree_hash(live)
        (src / "hero.png").write_bytes(image([255, 255, 255, 255]))
        # Confirm --fail-last is rejected in production CLI.
        run(profile + "_no_prod_fail_last", *inc, "--fail-last", code=2)
        failure = parse_strict_json(
            run(profile + "_interrupted", *inc, code=2, extra_env={"NOVA_BAKER_TEST_FAIL_LAST": "1"}),
            context=profile + "_interrupted",
        )
        require(isinstance(failure, dict) and failure["code"] == "interrupted_before_commit"
                and failure["guid"] == guid("8"), failure)
        require(tree_hash(live) == before and (live / "cooked_manifest.json").read_bytes() == index, "rollback")
        outputs = {}
        for abi, driver in sorted(drivers.items()):
            outputs[abi] = run(abi + "_" + profile, *driver, profile, cwd=live)
            require("tree=" + tree in outputs[abi] and "assets=8 pixel=100,50,25,128 field101=42 leaks=0"
                    in outputs[abi], abi + " stale publication")
        summaries[profile] = {"manifest": digest(index), "reader": outputs["wasm"], "tree": tree}
        print(profile, "manifest", digest(index), outputs["wasm"], flush=True)
    summaries["mixed"] = verify_mixed_bundle(cases, drivers, run)
    summaries["large"] = verify_large(cases, drivers, run)
    ordered_summaries = {k: summaries[k] for k in sorted(summaries)}
    results_text = json.dumps(ordered_summaries, sort_keys=True, indent=2, ensure_ascii=False, allow_nan=False) + "\n"
    parse_strict_json(results_text, context="results.json")
    (out / "results.json").write_text(results_text, encoding="utf-8")
    print(f"PASS COOK-01..06 profiles={len(TARGETS)} readers={len(drivers)} headers={len(drivers)} interruptions={len(TARGETS)}")


if __name__ == "__main__":
    main()
