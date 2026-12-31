"""Build the RFOBS-03 reward host and game. Never launches either program."""
import argparse
import json
import os
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
WINDOWS = HERE.parent / "windows"
sys.path[:0] = [str(HERE.parent), str(WINDOWS)]
from windows.build import verify_package
from materials import PYTHON, ROOT, baseline, checked, digest, inventory, require, write

# A locally repeated RFOBS-02 build can instead supply its own independently saved --base-pin.
ORIGINAL = "6a9f4238c8dddd68931370ae8bd97fbc9f4271b3f7672b12b78375c7cd86eb31"
NATIVE = ("src/windows/native_main.cpp", "src/windows/capture.cpp")
BRIDGE = ROOT / "engine/bridges/dev_session"
HOST = (HERE / "Recovery.csproj", HERE / "RewardHost.cs", BRIDGE / "CommandHistory.cs", BRIDGE / "LocalSession.cs")
GAME = {"Game.cs": HERE / "RewardGame.cs", "RewardCards.cs": HERE.parents[1] / "fixtures/RewardCards.cs"}


def copy_pinned(source, destination, pin):
    destination.parent.mkdir(parents=True, exist_ok=True)
    with source.open("rb") as src, destination.open("xb") as dst:
        shutil.copyfileobj(src, dst)
    require(digest(destination) == pin, f"source changed: {source}")


def materialize(base, pin, out):
    report = checked(base / "report.json", pin)
    require(report["task"] == "RFOBS-02-BUILD" and report["variant"] == "original", "expected original RFOBS-02")
    kit = checked(base / "kit/kit.json", report["trace"]["kit"])
    receipt = checked(base / "package/receipt.json", report["receipt"])
    require(receipt["inputs"]["kit"] == report["trace"]["kit"] and receipt["files"] == report["files"]
            and kit["sdkSha256"] == report["trace"]["sdk"], "inconsistent baseline")
    for name, expected in kit["files"].items():
        copy_pinned(base / "kit" / name, out / "kit" / name, expected)
    copy_pinned(base / "sdk.json", out / "sdk.json", kit["sdkSha256"])
    copy_pinned(base / "game/project.h", out / "game/project.h", receipt["inputs"]["project"]["project.h"])
    slots = {}
    for slot in ("p", "q"):
        folder = out / "content" / slot
        for name, expected in report["files"].items():
            if name.startswith(slot + "/"):
                copy_pinned(base / "package/app" / name, out / "content" / name, expected)
        delivery = report["content"][slot]["delivery"]
        require(digest(folder / "delivery.json") == delivery, "wrong slot delivery")
        slots[slot] = folder, delivery
    return kit, slots, report


def seal(kit, out, tools):
    # Never overwrite the sealed inputs in place. Only replace the two private implementations in the copy.
    root = out / "kit"
    for name in NATIVE:
        source = HERE / Path(name).name
        require(digest(root / name) == kit["files"][name], f"unexpected original: {name}")
        shutil.copyfile(source, root / name)
    files = inventory(root)
    changed = {key for key in files.keys() | kit["files"].keys() if files.get(key) != kit["files"].get(key)}
    require(changed == set(NATIVE), "expected exactly the two replacement implementations")
    for name in NATIVE:
        require(files[name] == tools[HERE / Path(name).name], f"replacement changed: {name}")
    pin = write(root / "kit.json", dict(kit, files=files))
    return dict(kit=pin, sdk=kit["sdkSha256"], changed=sorted(changed))


def build_host(out, command, dotnet, tools):
    src = out / "host-src"
    for path in HOST:
        copy_pinned(path, src / path.name, tools[path])
    config = src / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", "utf-8")
    host = out / "host"
    command(out, "build-host", dotnet, "build", src / "Recovery.csproj", "--disable-build-servers",
            "--configuration", "Release", "--output", host, f"-p:RestoreConfigFile={config}",
            "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false",
            "-p:ImportDirectoryBuildTargets=false", cwd=src)
    files = inventory(host)
    require({"Recovery.dll", "Recovery.deps.json", "Recovery.runtimeconfig.json"} <= files.keys(),
            "incomplete recovery host")
    return files


def game_project(out, kit, tools):
    game = out / "game"
    for name, path in GAME.items():
        copy_pinned(path, game / name, tools[path])
    for name in ("Nova.Game.cpp", "Nova.Game.cs", "Nova.UI.cs", "Nova.Spatial.cs", "Nova.Vfx.cs"):
        key = "sdk/language/share/NovaLanguage/" + name
        copy_pinned(out / "kit" / key, game / ("project.cpp" if name.endswith(".cpp") else name), kit["files"][key])
    return game


def build(base, pin, out, dotnet, jobs):
    require(os.name == "nt" and 1 <= jobs <= 16, "Windows x64 MSVC and 1..16 jobs required")
    base, dotnet, out = base.resolve(strict=True), dotnet.resolve(strict=True), out.resolve()
    require(not any(out.is_relative_to(source) for source in (ROOT, base, dotnet.parent)), "need isolated output")
    out.mkdir(parents=True)
    runner = baseline()
    paths = [Path(__file__).resolve(), Path(runner.__file__), *HOST, *GAME.values(),
             *(HERE / Path(name).name for name in NATIVE),
             *(WINDOWS / name for name in ("build.py", "materials.py", "prepare_circuit.py"))]
    tools = {path: digest(path) for path in paths}
    kit, pair, original = materialize(base, pin, out)
    trace = seal(kit, out, tools)
    game = game_project(out, kit, tools)
    runner.setup(out, dotnet)
    os.environ.update(NUGET_PACKAGES=str(out / "tmp/packages"), TMPDIR=str(out / "tmp"), DOTNET_NOLOGO="1")
    command = runner.command
    host = build_host(out, command, dotnet, tools)
    driver, package = out / "kit/nova_platform.py", out / "package"
    p, q = pair["p"], pair["q"]
    result = json.loads(command(out, "build", *PYTHON, driver, "build", "--kit-pin", trace["kit"],
                                "--language", "managed", "--profile", "development", "--project", game,
                                "--base", p[0], "--base-pin", p[1], "--alternate", q[0], "--alternate-pin", q[1],
                                "--dotnet", dotnet, "--out", package, "--jobs", jobs))
    command(out, "verify", *PYTHON, driver, "verify", "--package", package, "--pin", result["receipt"])
    receipt = verify_package(package, result, pair, trace)
    require(receipt["content"] == original["content"] and receipt["inputs"]["project"] == inventory(game),
            "changed game inputs or content")
    require(all(digest(path) == expected for path, expected in tools.items()) and inventory(out / "host") == host,
            "source or recovery host changed during build")
    report = dict(task="RFOBS-03-BUILD", variant="reward", buildId=receipt["buildId"], receipt=result["receipt"],
                  baseline=dict(report=pin, kit=original["trace"]["kit"], receipt=original["receipt"]),
                  files=receipt["files"], content=receipt["content"], entry=receipt["entry"], trace=trace,
                  host=host, tools={path.relative_to(ROOT).as_posix(): value for path, value in tools.items()},
                  commands=digest(out / "commands.jsonl"), argv=sys.argv)
    print(json.dumps(dict(out=str(out), pin=write(out / "report.json", report),
                          buildId=report["buildId"], receipt=result["receipt"])))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", type=Path, required=True, help="sealed RFOBS-02 original directory")
    parser.add_argument("--base-pin", default=ORIGINAL, help="SHA-256 of the independently saved base report")
    parser.add_argument("--dotnet", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=4)
    options = parser.parse_args()
    build(options.base, options.base_pin, options.out, options.dotnet, options.jobs)
