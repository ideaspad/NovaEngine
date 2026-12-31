"""RFSDK-03. Build the RFCORE-03 public Direct consumer, without opening a device."""

import hashlib
import importlib.util
import json
from pathlib import Path
import shutil
import sys


HERE = Path(__file__).resolve().parent
COMPARE = HERE.parents[1] / "native/compare"


def _comparison():
    # Both drivers have a run.py. Keep the comparison's sibling imports local
    # to this load, even when the caller already imported a module named sdk.
    names = ("alloc", "managed", "metrics", "sdk")
    original = sys.path[:]
    prior = {name: sys.modules.pop(name) for name in names if name in sys.modules}
    try:
        sys.path.insert(0, str(COMPARE))
        spec = importlib.util.spec_from_file_location("native_compare", COMPARE / "run.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        return module
    finally:
        sys.path[:] = original
        for name in names:
            sys.modules.pop(name, None)
        sys.modules.update(prior)


compare = _comparison()
gfx = compare.gfx
digest, inventory, require = gfx.digest, gfx.inventory, gfx.require
PACKAGES = ("runtime", "halo", "language", "coreclr", "direct-resources", "direct")
RECORDS = ("records.cmake", "direct-includes.json", "direct/compile_commands.json", "NuGet.Config")


def _direct_sdk(run, dxc):
    # Preserve the shared producer's shader equivalence check. Remove the
    # reference packages from SDK search before compiling the consumer.
    roots = compare.sdk.install(run, dxc)["direct"]
    sdk = run.work / "sdk"
    require(roots == [sdk / name for name in PACKAGES], "unexpected Direct package list")
    controls = run.work / "retired-controls"
    controls.mkdir()
    for name in ("graphics", "world", "resources"):
        (sdk / name).rename(controls / name)
    require({p.name for p in sdk.iterdir()} == set(PACKAGES), "unexpected Direct SDK input")
    gfx.write(run.work / "sdk.json", inventory(sdk))
    for name in ("source", "build"):
        (run.work / name).rename(run.work / ("retired-" + name))
    return roots


def prepare(work: Path, vs_root: Path | None = None, dxc: Path | None = None) -> tuple[gfx.embed.Run, dict]:
    """Build in a fresh external directory. Return a live runner and JSON evidence."""
    work = work.resolve()
    require(not work.is_relative_to(compare.ROOT), "use an external host directory")
    work.mkdir(parents=True, exist_ok=True)
    require(not any(work.iterdir()), "host directory must be empty")
    compare.stage(work)
    run = gfx.embed.Run(work, vs_root=vs_root)
    run("compiler", "cl")
    run("cmake", "cmake", "--version")
    run("ninja", "ninja", "--version")
    compiler = dxc or shutil.which("dxc.exe", path=run.env["PATH"])
    require(compiler, "pass --dxc with the Windows SDK x64 dxc.exe")
    dxc = Path(compiler).resolve(strict=True)
    run("dxc", dxc, "--version")
    (work / "records.cmake").write_text(
        'string(APPEND CMAKE_CXX_COMPILE_OBJECT " /sourceDependencies <OBJECT>.json")\n', encoding="utf-8")
    pins = json.loads(run("assets", sys.executable, "-B", compare.NATIVE / "assets.py", "--out", work / "content"))
    roots = _direct_sdk(run, dxc)
    compare.managed.build(run, work / "sdk/language")
    direct = compare.consume(run, "direct", roots)
    commands = (work / "commands.jsonl").read_bytes()
    report = {
        "host": digest(Path(__file__)), "dxc": digest(dxc), "inputs": digest(work / "inputs.json"),
        "sdk": digest(work / "sdk.json"), "runtime": digest(work / "runtime.json"),
        "toolchain": digest(work / "toolchain.json"), "managed": digest(work / "managed-build.json"),
        "direct": direct, "pins": pins, "content": inventory(work / "content"),
        "bridge": inventory(work / "managed-src"), "baseline": inventory(work / "managed-bin"),
        "controls": inventory(work / "retired-controls"), "logs": inventory(run.logs),
        "records": {name: digest(work / name) for name in RECORDS},
        "commands": {"bytes": len(commands), "sha256": hashlib.sha256(commands).hexdigest()},
    }
    verify(work, report)
    return run, report


def verify(work: Path, report: dict) -> None:
    """Recheck a build before or after replay without initializing the toolchain."""
    work = work.resolve(strict=True)
    require(not work.is_relative_to(compare.ROOT), "expected an external build")
    require(digest(Path(__file__)) == report["host"], "host driver changed")
    for name in ("inputs", "sdk", "toolchain", "runtime", "managed"):
        path = work / ("managed-build.json" if name == "managed" else name + ".json")
        require(digest(path) == report[name], f"changed {path.name}")
    require({name: digest(work / name) for name in RECORDS} == report["records"], "compiler records changed")

    inputs = gfx.read(work / "inputs.json")
    for group in ("source", "app", "scripts"):
        for name, sha in inputs[group].items():
            require(digest(compare.ROOT / name) == sha, f"changed host input: {name}")
    require(inventory(work / "retired-source") == inputs["source"], "SDK source changed")
    require(inventory(work / "app") == {Path(p).name: sha for p, sha in inputs["app"].items()},
            "staged consumer changed")
    require(inventory(work / "sdk") == gfx.read(work / "sdk.json"), "installed SDK changed")
    for directory, key in (("content", "content"), ("retired-controls", "controls"),
                           ("managed-bin", "baseline"), ("managed-src", "bridge")):
        require(inventory(work / directory) == report[key], f"{directory} changed")
    delivery = gfx.read(work / "content/delivery.json")
    pins = report["pins"]
    require(pins["delivery"] == report["content"]["delivery.json"] and
            pins["compatibility"] == delivery["compatibility"] and
            pins["contentRevision"] == delivery["contentRevision"], "wrong asset pins")
    runtime = gfx.read(work / "runtime.json")
    for library in ("hostfxr", "coreclr"):
        require(digest(Path(runtime[library])) == runtime[library + "Sha256"], f"changed {library}")

    # The caller appends new build and game commands to the same log. Its
    # original prefix and every host log must remain byte-for-byte intact.
    record = report["commands"]
    with (work / "commands.jsonl").open("rb") as stream:
        require(hashlib.sha256(stream.read(record["bytes"])).hexdigest() == record["sha256"],
                "host command record changed")
    logs = work / "logs"
    for name, sha in report["logs"].items():
        require(digest(logs / name) == sha, f"changed host log: {name}")
    command = (logs / "direct-commands.log").read_text("utf-8", errors="replace").strip().splitlines()[-1]
    imports = (logs / "direct-imports.log").read_text("utf-8", errors="replace")
    build = work / "direct"
    direct = compare.audit("direct", command, build / "compare.exe", build / "compare.map", imports)
    require(direct == report["direct"], "Direct consumer or link map changed")
    for name in direct["archives"]:
        prefix = "direct-resources" if name == "resources" else name
        archive = work / "sdk" / prefix / "lib" / f"nova_{name}.lib"
        require(gfx.embed.normalized(str(archive)) in gfx.embed.normalized(command),
                f"uninstalled library on link line: {name}")
