"""End-to-end SL-01..05 acceptance using the installed SDK, with no mocked compilers."""
import argparse
from dataclasses import replace
import os
from pathlib import Path
import shutil
import sys
from tempfile import mkdtemp

sys.dont_write_bytecode = True
from nova_shader.catalog import BASE, FAMILIES, catalog
from nova_shader.compiler import Compiler, INDEX, bind_variant, load_variant, pipeline_remap
from nova_shader.request import ROOT, Request, ShaderError, canonical, digest, normalize
from nova_shader.toolchain import Toolchain

DEFAULT = Path("C:/AA/.temp/NovaEngine/TASK-003-01/shader-compiler-20261215")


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


def exercise(output):
    output = output.resolve()
    check(not output.is_relative_to(ROOT), "choose an output directory outside GameEngine")
    output.mkdir(parents=True, exist_ok=True)
    run = Path(mkdtemp(prefix="run-", dir=output))
    os.environ.update(TEMP=str(run), TMP=str(run), TMPDIR=str(run))
    tools = Toolchain()
    requests = catalog()
    errors = {}
    print("Run:", run, tools.identity["versions"], flush=True)
    check(normalize(replace(requests[0], defines=("Z=1", "A"))).variant ==
          normalize(replace(requests[0], defines=("A=1", "Z=1"))).variant, "macro ordering")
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
        ("invalid-stage", "stage", replace(requests[0], stage="geometry"), (BASE+"shared/draw.slang", 6, 10), None),
        ("wrong-stage", "stage", replace(requests[0], stage="fragment"), (BASE+"shared/draw.slang", 6, 10), None),
        ("syntax", "compile", replace(base, source=BASE+"negative/broken.slang"),
         (BASE+"negative/broken.slang", 3, 12), "invalidSymbol"),
        ("slot", "collision", replace(base, source=BASE+"negative/conflict.slang"), None, "set=1 binding=2"),
        ("gather", "webgl2", replace(base, source=BASE+"negative/gather.slang"), None, "ESSL 310"),
        ("storage", "webgl2", replace(requests[-2], profiles=("glsl_es300",)), None, "storage"),
        ("push", "webgl2", replace(requests[-1], profiles=("glsl_es300",)), None, "push constants"),
    ]
    prior = tree(second.output)
    for name, code, req, position, text in cases:
        negative(errors, name, code, lambda: second.build([req]), position, text)
        check(tree(second.output) == prior, f"{name}: failure polluted package")
    # Same variant ID and same source path as the published module, with a real compiler error.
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
        dependent = BASE+"shared/sprite_effect.slang" in before.record["depDigests"]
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
    report = dict(schema=1, toolchain=tools.identity, cases=[f"SL-0{i}" for i in range(1, 6)],
                  indexSha256=index_sha, cleanTreeSha256=digest(canonical(tree(compiler.output))),
                  modules=len(a), esModules=sum(p.es is not None for p in a),
                  updatedIndexSha256=digest((second.output / INDEX).read_bytes()),
                  changedVariants=changed, hits=len(a)-len(changed), negative=errors,
                  original=original, updated=updated[1].record)
    (run / "report.json").write_bytes(canonical(report))
    (output / "latest.json").write_bytes(canonical(dict(directory=run.name, report=report)))
    print(f"PASS SL-01..05: {len(a)} modules, {report['esModules']} ES, {len(errors)} refusals, "
          f"{len(changed)} misses / {report['hits']} hits", flush=True)
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT)
    exercise(parser.parse_args().output)
