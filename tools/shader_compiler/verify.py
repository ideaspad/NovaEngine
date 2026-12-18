"""G06 / SL-01..05 offline shader compiler, NVSH v1, and prewarm v2 acceptance verifier.

Always verifies the full SHADER_PACKAGE.md v2 contract, NVSH v1 wire round-trip,
single-image dual-sampler bindings, cross-profile isolation, determinism, zero host
path leakage, fail-closed toolchain discovery, and reproducible positive & negative
handoff samples. When real Slang + Vulkan SDK binaries are present, also runs full
live SL-01..05 compilation, SPIRV-Cross translation, and glslangValidator linking.
"""
import argparse
from dataclasses import replace
import os
from pathlib import Path
import shutil
import sys
import tempfile
from tempfile import mkdtemp

sys.dont_write_bytecode = True
from nova_shader.catalog import BASE, FAMILIES, catalog
from nova_shader.compiler import Compiler, INDEX, bind_variant, load_variant, pipeline_remap
from nova_shader.request import ROOT, Request, ShaderError, canonical, digest, normalize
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


def tree(folder):
    return {path.relative_to(folder).as_posix(): digest(path.read_bytes())
            for path in sorted(folder.rglob("*")) if path.is_file()}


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

    # Verify zero absolute host paths leak into any generated artifact
    for file in samples_a.rglob("*"):
        if file.is_file():
            blob = file.read_bytes()
            for location in (ROOT, run, output):
                for spelling in (str(location), location.as_posix()):
                    check(spelling.encode("utf-8") not in blob, f"absolute path leaked in {file.name}")

    # Publish stable handoff copy at <output>/samples for G07 & G12 consumption
    stable_samples = output / "samples"
    if stable_samples.exists():
        shutil.rmtree(stable_samples)
    shutil.copytree(samples_a, stable_samples)

    # Verify request normalization (macro ordering & relative include closure) works without SDK
    requests = catalog()
    check(normalize(replace(requests[0], defines=("Z=1", "A"))).variant ==
          normalize(replace(requests[0], defines=("A=1", "Z=1"))).variant, "macro ordering")

    return {
        "ok": True,
        "samplesDir": str(stable_samples),
        "samplesTreeSha256": digest(canonical(tree_a)),
        "samplesManifestSha256": summary_a["samplesManifestSha256"],
        "positiveTargets": sorted(summary_a["positive"].keys()),
        "verifiedNegativeCount": summary_a["verifiedNegativeCount"],
        "summary": summary_a,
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
    for file in compiler.output.rglob("*"):
        if file.is_file():
            for location in (ROOT, run):
                for spelling in (str(location), location.as_posix()):
                    check(spelling.encode() not in file.read_bytes(), "absolute path leaked in artifact")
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
    return dict(
        status="PASS",
        toolchain=tools.identity,
        cases=[f"SL-0{i}" for i in range(1, 6)],
        indexSha256=index_sha,
        cleanTreeSha256=digest(canonical(tree(compiler.output))),
        modules=len(a),
        esModules=sum(p.es is not None for p in a),
        updatedIndexSha256=digest((second.output / INDEX).read_bytes()),
        changedVariants=changed,
        hits=len(a) - len(changed),
        negative=errors,
        original=original,
        updated=updated[1].record,
    )


def exercise(output: Path, *, sdk=None, slang=None, toolchain_root=None, allow_missing_sdk: bool = False) -> tuple[dict, int]:
    output = output.resolve()
    check(not output.is_relative_to(ROOT), "choose an output directory outside GameEngine")
    output.mkdir(parents=True, exist_ok=True)
    run = Path(mkdtemp(prefix="run-", dir=output))
    os.environ.update(TEMP=str(run), TMP=str(run), TMPDIR=str(run))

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
        print("Run:", run, tools.identity["versions"], flush=True)
        live = exercise_live_sdk(run, tools)
        exit_code = 0
        print(
            f"PASS SL-01..05: {live['modules']} modules, {live['esModules']} ES, "
            f"{len(live['negative'])} refusals, {len(live['changedVariants'])} misses / {live['hits']} hits",
            flush=True,
        )
    else:
        live = {
            "status": "BLOCKED_MISSING_EXTERNAL_SDK",
            "missingBinaries": probe["missing"],
            "note": "Configure --sdk/--slangc or VULKAN_SDK, NOVA_SLANGC, or NOVA_TOOLCHAIN_ROOT to execute live SL-01..05 compilation.",
        }
        exit_code = 0 if allow_missing_sdk else 2
        print(
            f"BLOCKED live SL-01..05: missing external shader SDK binaries ({', '.join(probe['missing'])}); "
            "fail-closed (pass --allow-missing-sdk for offline contract-only gate).",
            flush=True,
        )

    report = dict(
        schema=2,
        v2Contract=v2_report,
        liveSdk=live,
    )
    (run / "report.json").write_bytes(canonical(report))
    (output / "latest.json").write_bytes(canonical(dict(directory=run.name, report=report)))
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
