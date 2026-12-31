"""RFDATA-03. Feed actual V05 pack ranges to the unmodified Windows Prefab consumer.

Supply --batch with the frozen project/tools/out directory used for migration.
Omit it for a fresh V05 run. Build the SDK locally by default, or supply a
matching --sdk with files.json and runtime, modules, dev and ship prefixes.
Use a new --out outside the checkout and inputs.
"""
import argparse
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import shutil
import struct
import sys

import v05_source


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
LEGACY = ROOT / "tests/library/world/prefab/run_isolated.py"
COMPILER = ROOT / "tests/library/resources/graphics/build_windows.py"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


prefab = load("v05_prefab", LEGACY)
compiler = load("v05_compiler", COMPILER)
lifetime, embed = prefab.lifetime, prefab.embed
require = embed.require

PREFABS = {"main": ("c300000000000021", "startup"), "preview": ("c300000000000022", "onDemand")}
BLADE = "c300000000000012"
MARKER = "V05: main and preview image -> Halo 11 field 1, independent leases, red RGBA8 slice 7"


def build_sdk(run):
    # Keep World and Runtime on the same frame contract. Older installed
    # Runtime packages can still say 1.0.0 but lack ValidateFrame.
    stage = run.work / "sdk-source"
    sdk = run.work / "prefixes"
    for name in ("cmake/library", "engine/library/public", "engine/library/src",
                 "engine/extension/package", "engine/extension/public", "engine/reflection/public"):
        shutil.copytree(ROOT / name, stage / name)
    files = [ROOT / name for name in ("cmake/NovaMsvcIncludes.cmake", "engine/extension/services.cpp",
                                     "engine/bridges/registration/generate.py",
                                     "tools/binding_generator/library_metadata.py")]
    files.extend(p for p in (ROOT / "tests/library/metadata").iterdir() if p.is_file())
    for path in files:
        destination = stage / path.relative_to(ROOT)
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, destination)
    frozen = embed.inventory(stage)
    embed.write_json(run.work / "sdk-source.json", frozen)
    # Capture one dependency report per object. A process-wide _CL_ would
    # also collect CMake's locale probe, and collide on generated file names.
    records = run.work / "records.cmake"
    records.write_text('string(APPEND CMAKE_CXX_COMPILE_OBJECT " /sourceDependencies <OBJECT>.json")\n',
                       encoding="utf-8")
    packages = {}
    for name, project in (("runtime", "cmake/library"), ("modules", "engine/extension/package"),
                          ("dev", "tests/library/metadata"), ("ship", "tests/library/metadata")):
        build = run.work / f"build-{name}"
        flags = ()
        if name == "modules":
            flags = lifetime.search_paths(sdk / "runtime")
        elif name in ("dev", "ship"):
            flags = (*lifetime.search_paths(sdk / "modules"), "-DNOVA_HALO_INSTALLED_MODULES=ON",
                     f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}",
                     f"-DNOVA_HALO_DEVELOPMENT={'ON' if name == 'dev' else 'OFF'}")
        run(f"sdk-{name}-configure", "cmake", "-S", stage / project, "-B", build, *lifetime.OPTIONS,
            f"-DCMAKE_PROJECT_INCLUDE={records.as_posix()}", *flags)
        compiler.compile_checked(run, f"sdk-{name}", build, stage, sdk)
        run(f"sdk-{name}-install", "cmake", "--install", build, "--prefix", sdk / name)
        packages[name] = embed.inventory(sdk / name)
    require(frozen == embed.inventory(stage), "SDK input changed while building")
    embed.write_json(sdk / "files.json", packages)
    return sdk


def snapshot(root):
    return {f"{part}/{name}": digest for part in ("project", "tools", "out")
            for name, digest in embed.inventory(root / part).items()}


def stage_batch(work, batch):
    # Rebuild from the checked-in V05 project fixture and local tools. Never
    # execute supplied generator scripts. Require identical inputs AND output.
    rebuilt = work / "rebuilt"
    project = v05_source.write_project(rebuilt / "project")
    tools = v05_source.stage_tools(rebuilt / "tools")
    old = v05_source.read_v05(project, tools=tools, out=rebuilt / "out")
    expected = snapshot(rebuilt)
    if batch is None:
        batch = rebuilt
        embed.write_json(batch / "sha256.json", expected)
    require(snapshot(batch) == expected == json.loads((batch / "sha256.json").read_bytes()),
            "V05 source, tools, catalog or packs differ from the original batch")
    catalog = v05_source.read_catalog(batch / "out", target="windows",
                                      compatibility=old.catalog["compatibility"])
    require(catalog == old.catalog, "catalog readback mismatch")
    return batch, catalog, expected


def stage_blocks(work, batch, catalog):
    # The old application also needs three supplemental scenarios. Its two
    # synthetic V05 vectors serve only as independent byte-for-byte expectations.
    oracle = work / "reference"
    prefab.prepare_blocks(oracle)
    destination = work / "blocks"
    destination.mkdir()
    for name in ("outer", "branch", "leaf"):
        shutil.copyfile(oracle / f"{name}.nbl1", destination / f"{name}.nbl1")
    records = {}

    def payload(name, guid, group):
        item = catalog["assets"][guid]
        pack = catalog["packs"][group]
        require(item["pack"] == group and pack["file"] == group + ".pack", f"wrong group for {guid}")
        with (batch / "out" / pack["file"]).open("rb") as stream:
            stream.seek(item["offset"])
            data = stream.read(item["size"])
        require(len(data) == item["size"] and data.startswith(b"NBL1")
                and sha256(data).hexdigest() == item["sha256"], f"invalid {name} range")
        records[name] = {"guid": guid, "pack": pack["file"], "offset": item["offset"],
                         "size": len(data), "sha256": item["sha256"]}
        return data

    for name, (guid, group) in PREFABS.items():
        data = payload(name, guid, group)
        file = f"{name}.nbl1"
        require(data == (oracle / file).read_bytes(), f"unexpected V05 layout for {name}")
        (destination / file).write_bytes(data)

    # OpenCatalog takes an NRG1, not a texture NBL1. Decode the single slice
    # and use the original packed pixels after checking the standalone import.
    texture = payload("blade", BLADE, "startup")
    require(len(texture) == 80 and struct.unpack_from("<IIIIQIIII", texture, 24) ==
            (2, 2, 1, 16, 7, 0, 0, 1, 1), "expected blade slice 7 at (0,0) in 2x2 RGBA8")
    blade = work / "inputs/blade.nrg1"
    packed = struct.pack("<4sHH", b"NRG1", 2, 2) + texture[64:]
    require(blade.read_bytes() == packed, "packed blade pixels disagree with the independent PNG import")
    blade.write_bytes(packed)
    return records


def verify_profile(run, profile, sdk):
    work = run.work
    blocks = work / "blocks"
    declaration = work / "sdk" / profile / "share/NovaHalo/halo.json"
    halo, = json.loads(declaration.read_bytes())["types"]
    fields = {field["id"]: field for field in halo["fields"]}
    require(halo["guid"] == f"{prefab.HALO:016x}" and fields[1]["type"] == "Texture"
            and fields[2]["type"] == "float32" and fields[2]["default"] == 1.0,
            f"unexpected {profile} Halo contract")
    result = lifetime.consume(
        run, profile, sdk, project="prefab", headers=("world_prefab.hpp",),
        extra_symbols=("PreparePrefab", "LocatePrefab"), options=(f"-DNOVA_PREFAB_BLOCKS={blocks.as_posix()}",))
    for index in (1, 2):
        log = (run.logs / f"prefab-{profile}-ctest-{index}.log").read_bytes()
        require(log.count(MARKER.encode()) == 1, f"missing image binding evidence for {profile}")
    exe = work / f"prefab-{profile}" / "world_prefab.exe"
    blade = work / "inputs/blade.nrg1"
    for name in PREFABS:
        # Prove the process uses each block. Change only the uint64 slice
        # reference in this private, fixed-layout copy and require a failure
        # inside ImageBindings. Retry the same binary with the unmodified pair.
        label = f"{profile}-{name}"
        wrong = work / f"bad-{label}"
        shutil.copytree(blocks, wrong)
        path = wrong / f"{name}.nbl1"
        changed = bytearray(path.read_bytes())
        require(len(changed) == 104 and struct.unpack_from("<QQQBB", changed, 72)
                == (1, int(BLADE, 16), 7, 1, 1), "unexpected image field")
        struct.pack_into("<Q", changed, 88, 8)
        path.write_bytes(changed)
        rejection = run(f"{label}-reject", exe, blade, wrong, expected_error="ImageBindings(app, input)")
        require(MARKER not in rejection and "world_prefab=ok" not in rejection, "false success on bad slice")
        success = run(f"{label}-retry", exe, blade, blocks)
        require(success.count(MARKER) == 1 and "world_prefab=ok" in success, "retry lost a V05 binding")
    result.update(halo_declaration=embed.digest(declaration), image_field=1, opacity_default=fields[2]["default"],
                  independent_leases=True, rejected_and_retried=list(PREFABS))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--sdk", type=Path)
    parser.add_argument("--batch", type=Path)
    parser.add_argument("--vs-root", type=Path)
    args = parser.parse_args()
    work = args.out.resolve()
    sdk = args.sdk.resolve(strict=True) if args.sdk else None
    batch = args.batch.resolve(strict=True) if args.batch else None
    if any(work.is_relative_to(path) for path in (ROOT, sdk, batch) if path is not None):
        parser.error("choose a new external output directory separate from all inputs")
    work.mkdir(parents=True, exist_ok=False)
    batch, catalog, frozen = stage_batch(work, batch)
    run = embed.Run(work, vs_root=args.vs_root)
    run("cmake-version", "cmake", "--version")
    run("ninja-version", "ninja", "--version")
    run("cl-version", "cl")
    if sdk is None:
        sdk = build_sdk(run)
    previous = sys.path.copy()
    try:
        inputs = lifetime.stage(work, sdk, ("prefab",))
    finally:
        sys.path[:] = previous
    records = stage_blocks(work, batch, catalog)
    scripts = [Path(__file__).resolve(), Path(v05_source.__file__).resolve(), LEGACY, COMPILER,
               ROOT / "tests/library/resources/run_isolated.py",
               ROOT / "tests/library/build/project_fixture.py"]
    manifest = {"batch": str(batch), "frozen": frozen, "ranges": records,
                "blocks": embed.inventory(work / "blocks"),
                "scripts": {p.relative_to(ROOT).as_posix(): embed.digest(p) for p in scripts}}
    embed.write_json(work / "v05-inputs.json", manifest)
    summary = {"v05": embed.digest(work / "v05-inputs.json"), "provider": lifetime.install(run)}
    for profile in ("dev", "ship"):
        summary[profile] = verify_profile(run, profile, sdk)
        require(manifest["blocks"] == embed.inventory(work / "blocks"), "NBL1 block changed during test")
    require(frozen == snapshot(batch) == json.loads((batch / "sha256.json").read_bytes()), "input drift")
    require(all(embed.digest(ROOT / p) == digest for p, digest in manifest["scripts"].items()), "script drift")
    lifetime.finish(run, inputs, summary)
    print(f"V05 main and preview passed both profiles, including slice failures and retries. See {work / 'summary.json'}")


if __name__ == "__main__":
    main()
