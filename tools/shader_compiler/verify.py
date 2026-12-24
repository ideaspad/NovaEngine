"""G06 / SL-01..05 offline shader compiler, NVSH v1, and prewarm v2 acceptance verifier.

Always verifies the full SHADER_PACKAGE.md v2 contract, NVSH v1 wire round-trip,
single-image dual-sampler bindings, cross-profile isolation, determinism, zero host
path leakage, fail-closed toolchain discovery, and reproducible positive & negative
handoff samples. When real Slang + Vulkan SDK binaries are present, also runs full
live SL-01..05 compilation, SPIRV-Cross translation, and glslangValidator linking.
"""
import sys

sys.dont_write_bytecode = True

import argparse
from dataclasses import replace
import os
from pathlib import Path
import shutil
import stat
import tempfile
from tempfile import mkdtemp

from nova_shader.catalog import BASE, FAMILIES, catalog
from nova_shader.compiler import Compiler, INDEX, bind_variant, load_variant, pipeline_remap
from nova_shader.request import ROOT, Request, ShaderError, canonical, digest, normalize, parse_strict_json
from nova_shader.samples import (
    EXPECTED_DUAL_SAMPLER_MAPPING_SHA256,
    EXPECTED_EMPTY_MAPPING_SHA256,
    export_handoff_samples,
)
from nova_shader.toolchain import Toolchain

DEFAULT = Path(tempfile.gettempdir()) / "nova-shader-compiler"


def check(condition, message):
    if not condition:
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
    check(not _is_root_path(normalized), f"{what}: path cannot be a drive or filesystem root: {normalized}")
    _reject_reparse_ancestors(normalized, what=what)

    try:
        st = os.lstat(normalized)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise RuntimeError(f"{what}: path exists and is not a directory: {normalized}")

    resolved = normalized.resolve()
    check(not _is_root_path(resolved), f"{what}: resolved path cannot be a drive or filesystem root: {resolved}")
    roots = _repo_roots() if repo_roots is None else tuple(Path(r).resolve() for r in repo_roots)
    for root in roots:
        for candidate in (normalized, resolved):
            check(
                not candidate.is_relative_to(root) and not root.is_relative_to(candidate),
                f"{what}: choose an output directory outside GameEngine ({candidate})",
            )
    return resolved


def parse_strict_json_bytes(raw: bytes, *, context: str = "json"):
    """Parse UTF-8 JSON bytes strictly, rejecting BOM, NUL, surrogates, duplicate keys, and NaN/Infinity."""
    check(isinstance(raw, (bytes, bytearray)), f"{context}: expected raw JSON bytes")
    data = bytes(raw)
    check(b"\x00" not in data, f"{context}: NUL byte is forbidden in JSON payload")
    try:
        parsed = parse_strict_json(data, error_code="json")
    except ShaderError as exc:
        raise RuntimeError(f"{context}: {exc}") from exc

    def _check_str(value: str) -> None:
        if "\x00" in value or any(0xD800 <= ord(ch) <= 0xDFFF for ch in value):
            raise RuntimeError(f"{context}: forbidden NUL or surrogate in JSON string")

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


def tree(folder):
    root = Path(folder)
    entries = {}
    for path in sorted(root.rglob("*"), key=lambda p: p.relative_to(root).as_posix()):
        check(not is_reparse_point(path), f"symlink or junction not allowed in tree: {path}")
        if path.is_file():
            entries[path.relative_to(root).as_posix()] = digest(path.read_bytes())
    return entries


def negative(errors, name, code, invoke, position=None, contains=None):
    try:
        invoke()
    except ShaderError as exc:
        check(code == exc.code, f"{name}: expected {code}, got {exc}")
        check(exc.line > 0 and exc.column > 0, f"invalid location: {exc}")
        if position:
            check(position == (exc.source, exc.line, exc.column), f"wrong location: {exc}")
        if contains:
            check(contains in str(exc), f"wrong diagnostic: {exc}")
        errors[name] = str(exc)
        return
    raise RuntimeError(f"{name}: unexpectedly accepted")


def verify_layout(products):
    for i, name in enumerate(FAMILIES):
        vs, fs, reference_vs, reference_fs = products[i * 4:i * 4 + 4]
        for vertex, fragment in ((vs, fs), (reference_vs, reference_fs)):
            layout = vertex.reflection["vertexLayout"]
            check([(a["location"], a["type"], a["offset"]) for a in layout["attributes"]] ==
                  [(0, "vec3", 0), (1, "vec2", 12), (2, "vec4", 20)], f"{name} vertex input")
            check(layout["buffers"][0]["stride"] == 36, f"{name} stride")
            block, = vertex.reflection["groups"][0]["entries"]
            matrix, tint = block["members"]
            check((block["blockSize"], block["visibility"], matrix["offset"], matrix["size"], matrix["matrixStride"],
                   tint["offset"], tint["arrayStride"], tint["size"], tint["array"]) ==
                  (96, 1, 0, 64, 16, 64, 16, 32, [2]), f"{name} UBO")
            check(matrix["rowMajor"] == (vertex is vs), "matrix lowering drift")
            entries = fragment.reflection["groups"][2]["entries"]
            check([(e["type"], e["visibility"], e["binding"], e["flattenedSlot"]) for e in entries] ==
                  [("SampledTexture", 2, 0, 0), ("Sampler", 2, 1, 1)], f"{name} material")
            remap = pipeline_remap(vertex, fragment)
            check(remap["uniformBlocks"][0]["block"] == "NovaBlock_0_0", "block remap")
            check(remap["combinedSamplers"][0]["uniform"] == "novaTex_2_0_2_1", "sampler remap")
    for product in products:
        if product.es:
            check(product.es.startswith(b"#version 300 es\nprecision highp float;\nprecision highp int;\n"),
                  "wrong version or precision")
            if product.reflection["stage"] == "vertex":
                check(product.es.count(b"gl_Position.z = 2.0 * gl_Position.z - gl_Position.w;") == 1,
                      "depth fixup missing or duplicated")
                check(product.es.count(b"gl_Position.y = -gl_Position.y;") ==
                      int(product.reflection["request"]["surface"] == "fbo"), "incorrect surface flip")
    check(products[1].spirv != products[4 * len(FAMILIES)].spirv, "BRIGHT macro did not change output")
    pairs = products[-3].reflection["backendBindingRemap"]["combinedSamplers"]
    check([(p["image"], p["sampler"], p["textureUnit"]) for p in pairs] ==
          [([2, 0], [2, 1], 0), ([2, 0], [2, 2], 1)], "incorrect image/sampler pairing")
    check(products[-2].reflection["workgroupSize"] == [8, 1, 1], "compute workgroup")
    storage, = products[-2].reflection["groups"][3]["entries"]
    check(storage["visibility"] == 4 and storage["type"] == "StorageBuffer", "storage reflection")
    push, = products[-1].reflection["pushConstants"]
    check((push["offset"], push["size"], push["members"][1]["offset"]) == (16, 20, 32), "push range")


def verify_v2_contract_and_samples(output: Path, run: Path) -> dict:
    """Verify SHADER_PACKAGE.md v2 contract, NVSH v1 wire parity, determinism, and handoff samples."""
    samples_a = run / "samples_a"
    samples_b = run / "samples_b"
    summary_a = export_handoff_samples(samples_a)
    summary_b = export_handoff_samples(samples_b)

    tree_a = tree(samples_a)
    tree_b = tree(samples_b)
    check(tree_a == tree_b, "v2 sample generation is non-deterministic across clean directories")
    check(summary_a["samplesManifestSha256"] == summary_b["samplesManifestSha256"], "samples_manifest SHA-256 drift")
    check(summary_a["crossImplVectors"]["dualSamplerMappingSha256"] == EXPECTED_DUAL_SAMPLER_MAPPING_SHA256,
          "dual-sampler mappingSha256 mismatch")
    check(summary_a["crossImplVectors"]["emptyMappingSha256"] == EXPECTED_EMPTY_MAPPING_SHA256,
          "empty mappingSha256 mismatch")

    # Verify zero absolute host paths leak and every non-negative JSON artifact parses strictly.
    for file in sorted(samples_a.rglob("*"), key=lambda p: p.relative_to(samples_a).as_posix()):
        check(not is_reparse_point(file), f"symlink or junction not allowed in samples: {file}")
        if file.is_file():
            rel = file.relative_to(samples_a)
            blob = file.read_bytes()
            if file.suffix.lower() == ".json" and rel.parts[0] != "negative":
                parse_strict_json_bytes(blob, context=rel.as_posix())
            for location in (ROOT, run, output):
                for spelling in (str(location), location.as_posix()):
                    check(spelling.encode("utf-8") not in blob, f"absolute path leaked in {file.name}")

    # Publish stable handoff copy at <output>/samples for G07 & G12 consumption
    stable_samples = output / "samples"
    check(not is_reparse_point(stable_samples), f"symlink or junction not allowed at {stable_samples}")
    if stable_samples.exists():
        check(stat.S_ISDIR(os.lstat(stable_samples).st_mode), f"expected directory at {stable_samples}")
        shutil.rmtree(stable_samples)
    shutil.copytree(samples_a, stable_samples)

    # Verify request normalization (macro ordering & relative include closure) works without SDK
    requests = catalog()
    check(normalize(replace(requests[0], defines=("Z=1", "A"))).variant ==
          normalize(replace(requests[0], defines=("A=1", "Z=1"))).variant, "macro ordering")

    return {
        "ok": True,
        "positiveTargets": sorted(summary_a["positive"].keys()),
        "samplesDir": str(stable_samples),
        "samplesManifestSha256": summary_a["samplesManifestSha256"],
        "samplesTreeSha256": digest(canonical(tree_a)),
        "summary": summary_a,
        "verifiedNegativeCount": summary_a["verifiedNegativeCount"],
    }


def exercise_live_sdk(run: Path, tools: Toolchain) -> dict:
    requests = catalog()
    errors = {}
    compiler = Compiler(run / "a", ROOT, tools)
    a = compiler.build(requests, replace=True)
    check(len(a) == len(requests) == 17 and not any(p.cache_hit for p in a), "incomplete first build")
    verify_layout(a)
    print("Validated first clean build, real ES compilation and linking", flush=True)
    copy = run / "checkout"
    shutil.copytree(ROOT / BASE, copy / BASE)
    second = Compiler(run / "b", copy, tools)
    b = second.build(reversed(requests), replace=True)
    check(not any(p.cache_hit for p in b), "unexpected clean build hit")
    check(tree(compiler.output) == tree(second.output), "clean rebuild artifacts differ")
    for file in sorted(compiler.output.rglob("*"), key=lambda p: p.relative_to(compiler.output).as_posix()):
        check(not is_reparse_point(file), f"symlink or junction not allowed in output: {file}")
        if file.is_file():
            blob = file.read_bytes()
            if file.suffix.lower() == ".json":
                parse_strict_json_bytes(blob, context=file.relative_to(compiler.output).as_posix())
            for location in (ROOT, run):
                for spelling in (str(location), location.as_posix()):
                    check(spelling.encode("utf-8") not in blob, "absolute path leaked in artifact")
    index_sha = digest((compiler.output / INDEX).read_bytes())
    check(all(p.cache_hit for p in compiler.build(requests)), "expected a complete cache hit")
    print("Clean build SHA-256 match:", index_sha, flush=True)
    base = requests[1]
    cases = [
        ("missing-entry", "entry", replace(base, entry=""), (base.source, 1, 1), None),
        ("absent-symbol", "entry", replace(base, entry="doesNotExist"), (base.source, 1, 1), "doesNotExist"),
        ("invalid-stage", "stage", replace(requests[0], stage="geometry"), (BASE + "shared/draw.slang", 6, 10), None),
        ("wrong-stage", "stage", replace(requests[0], stage="fragment"), (BASE + "shared/draw.slang", 6, 10), None),
        ("syntax", "compile", replace(base, source=BASE + "negative/broken.slang"),
         (BASE + "negative/broken.slang", 3, 12), "invalidSymbol"),
        ("slot", "collision", replace(base, source=BASE + "negative/conflict.slang"), None, "set=1 binding=2"),
        ("gather", "webgl2", replace(base, source=BASE + "negative/gather.slang"), None, "ESSL 310"),
        ("storage", "webgl2", replace(requests[-2], profiles=("glsl_es300",)), None, "storage"),
        ("push", "webgl2", replace(requests[-1], profiles=("glsl_es300",)), None, "push constants"),
    ]
    prior = tree(second.output)
    for name, code, req, position, text in cases:
        negative(errors, name, code, lambda: second.build([req]), position, text)
        check(tree(second.output) == prior, f"{name}: failure polluted package")
    header = copy / BASE / "shared/sprite_effect.slang"
    old = header.read_bytes()
    header.write_bytes(old.replace(b"texel * tint", b"badName * tint"))
    negative(errors, "failed-update", "compile", lambda: second.build([base]), contains="badName")
    check(tree(second.output) == prior, "bad update modified existing cache")
    original = a[1].record
    identity = (second.output, "sprite", original["variantKey"])
    check(load_variant(*identity).spirv == a[1].spirv, "original module lost")
    negative(errors, "changed-on-disk", "stale", lambda: load_variant(*identity, root=copy))
    header.write_bytes(old.replace(b"texel * tint", b"texel.bgra * tint"))
    updated = second.build(requests, replace=True)
    changed = []
    for before, after in zip(a, updated, strict=True):
        dependent = BASE + "shared/sprite_effect.slang" in before.record["depDigests"]
        check(after.cache_hit != dependent, "wrong cache hit after dependency update")
        check((before.record["cacheKey"] != after.record["cacheKey"]) == dependent, "bad cache key")
        if dependent:
            changed.append(after.record["variantKey"])
            check(before.record["reflectionSha256"] != after.record["reflectionSha256"], "stale reflection")
        else:
            check(before.record == after.record, "unrelated variant changed")
    check(len(changed) == 4 and a[1].spirv != updated[1].spirv and a[1].es != updated[1].es, "dependency update")
    negative(errors, "old-digest", "stale", lambda: bind_variant(*identity, original["reflectionSha256"]))
    bind_variant(*identity, updated[1].record["reflectionSha256"], root=copy)
    check(not list(second.output.glob(".stage-*")), "temporary package leaked")
    toolchain_identity = {
        "sha256": dict(sorted(tools.identity["sha256"].items())),
        "versions": dict(sorted(tools.identity["versions"].items())),
    }
    return dict(
        cases=[f"SL-0{i}" for i in range(1, 6)],
        changedVariants=sorted(changed),
        cleanTreeSha256=digest(canonical(tree(compiler.output))),
        esModules=sum(p.es is not None for p in a),
        hits=len(a) - len(changed),
        indexSha256=index_sha,
        modules=len(a),
        negative=dict(sorted(errors.items())),
        original=original,
        status="PASS",
        toolchain=toolchain_identity,
        updated=updated[1].record,
        updatedIndexSha256=digest((second.output / INDEX).read_bytes()),
    )


def exercise(output: Path, *, sdk=None, slang=None, toolchain_root=None, allow_missing_sdk: bool = False) -> tuple[dict, int]:
    output = validate_output_dir(output)
    output.mkdir(parents=True, exist_ok=True)
    check(not is_reparse_point(output) and stat.S_ISDIR(os.lstat(output).st_mode) and output.resolve() == output,
          f"output directory failed post-create containment check: {output}")
    run = Path(mkdtemp(prefix="run-", dir=output))
    check(not is_reparse_point(run) and run.resolve().is_relative_to(output),
          f"temp directory escaped output root: {run}")
    os.environ.update(TEMP=str(run), TMP=str(run), TMPDIR=str(run), PYTHONDONTWRITEBYTECODE="1")

    v2_report = verify_v2_contract_and_samples(output, run)
    print(
        f"PASS G06 contract/NVSH-v1/prewarm-v2: {len(v2_report['positiveTargets'])} targets, "
        f"{v2_report['verifiedNegativeCount']} negative rejections, "
        f"samplesManifestSha256={v2_report['samplesManifestSha256']}",
        flush=True,
    )

    probe = Toolchain.probe(sdk=sdk, slang=slang, toolchain_root=toolchain_root)
    if probe["available"]:
        tools = Toolchain(sdk=sdk, slang=slang, toolchain_root=toolchain_root)
        print("Run:", run, dict(sorted(tools.identity["versions"].items())), flush=True)
        live = exercise_live_sdk(run, tools)
        exit_code = 0
        print(
            f"PASS SL-01..05: {live['modules']} modules, {live['esModules']} ES, "
            f"{len(live['negative'])} refusals, {len(live['changedVariants'])} misses / {live['hits']} hits",
            flush=True,
        )
    else:
        missing_sorted = sorted(probe["missing"])
        live = {
            "missingBinaries": missing_sorted,
            "note": "Configure --sdk/--slangc or VULKAN_SDK, NOVA_SLANGC, or NOVA_TOOLCHAIN_ROOT to execute live SL-01..05 compilation.",
            "status": "BLOCKED_MISSING_EXTERNAL_SDK",
        }
        exit_code = 0 if allow_missing_sdk else 2
        print(
            f"BLOCKED live SL-01..05: missing external shader SDK binaries ({', '.join(missing_sorted)}); "
            "fail-closed (pass --allow-missing-sdk for offline contract-only gate).",
            flush=True,
        )

    report = dict(
        liveSdk=live,
        schema=2,
        v2Contract=v2_report,
    )
    report_bytes = canonical(report)
    parse_strict_json_bytes(report_bytes, context="report.json")
    (run / "report.json").write_bytes(report_bytes)
    latest_bytes = canonical(dict(directory=run.name, report=report))
    parse_strict_json_bytes(latest_bytes, context="latest.json")
    (output / "latest.json").write_bytes(latest_bytes)
    return report, exit_code


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT)
    parser.add_argument("--sdk", type=Path, default=None)
    parser.add_argument("--slangc", type=Path, default=None)
    parser.add_argument("--toolchain-root", type=Path, default=None)
    parser.add_argument("--allow-missing-sdk", action="store_true",
                        help="Exit 0 after verifying offline v2/NVSH/samples contract when external Slang/Vulkan SDK is absent")
    parsed = parser.parse_args()
    _, rc = exercise(
        parsed.output,
        sdk=parsed.sdk,
        slang=parsed.slangc,
        toolchain_root=parsed.toolchain_root,
        allow_missing_sdk=parsed.allow_missing_sdk,
    )
    raise SystemExit(rc)
