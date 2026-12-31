"""Build a private Windows Trace package from the pinned RFBASE-01 a07 export.

python -B tests/refactor/session/windows/build.py --kit <a07/kit> --dotnet <.NET 10 dotnet.exe>
    --out <new directory outside the checkout> --variant original

Build only. No launch, input, capture or modification of the ordinary kit.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import sys

from materials import (BASE_DELIVERY, HERE, KIT, PYTHON, ROOT, SOURCES, TRACE, baseline, checked,
                       copy_inputs, digest, inventory, pair, project, require, trace_sdk, write)
from prepare_circuit import prepare

NATIVE = ("native_main.cpp", "hidden_window.hpp", "hidden_window.cpp", "capture.hpp", "capture.cpp")


def replace_once(path, before, after):
    data = path.read_bytes()
    target = before.encode("ascii")
    require(data.count(target) == 1, f"ambiguous patch: {path} {before}")
    replacement = after.replace("\n", "\r\n" if b"\r\n" in data else "\n")
    path.write_bytes(data.replace(target, replacement.encode("ascii")))


def instrument(kit):
    windows = kit / "src/windows"
    for name in NATIVE:
        require(not (windows / name).exists(), f"already instrumented: {name}")
        shutil.copyfile(HERE / name, windows / name)
    config = windows / "CMakeLists.txt"
    replace_once(config, "set(NOVA_GRAPHICS_TRACE OFF)", """if(NOVA_SHIPPING OR NOT NOVA_LIBRARY_MANAGED)
    message(FATAL_ERROR "This observation host only supports managed development builds")
endif()
set(NOVA_GRAPHICS_TRACE ON)""")
    replace_once(config, 'OR NovaGraphics_TRACE OR', 'OR NOT NovaGraphics_TRACE OR')
    replace_once(config, 'without test or trace extensions', 'with trace and without test extensions')
    replace_once(config, "NovaGame main.cpp window.cpp",
                 "NovaGame native_main.cpp hidden_window.cpp capture.cpp")
    frame = kit / "src/shared/frame.cpp"
    replace_once(frame, '#include "application.hpp"', '#include "application.hpp"\n#include "capture.hpp"')
    replace_once(frame, "return g::Draw(", "return ::rfobs::Draw(")
    replace_once(windows / "Game.csproj", "<PropertyGroup>",
                 "<PropertyGroup>\n    <DefineConstants>$(DefineConstants);NOVA_DEV_WINDOW</DefineConstants>")


def seal_kit(out, original):
    kit = out / "kit"
    files = inventory(kit)
    before = original["files"]
    allowed = {"src/windows/CMakeLists.txt", "src/windows/Game.csproj", "src/shared/frame.cpp",
               *("src/windows/" + name for name in NATIVE)}
    changed = {name for name in files.keys() | before.keys() if before.get(name) != files.get(name)}
    require(allowed == {name for name in changed if not name.startswith(TRACE)},
            "unplanned changes to the installed kit")
    require(TRACE + "lib/nova_graphics.lib" in changed, "graphics archive not replaced")
    sdk = {name[4:]: pin for name, pin in files.items() if name.startswith("sdk/")}
    sdk_pin = write(out / "sdk.json", sdk)
    pin = write(kit / "kit.json", dict(original, sdkSha256=sdk_pin, files=files))
    return dict(kit=pin, sdk=sdk_pin, changed=sorted(changed))


def verify_package(package, result, packages, trace):
    receipt = checked(package / "receipt.json", result["receipt"])
    require(receipt["target"] == "windows" and receipt["profile"] == "development" and
            receipt["language"] == "managed" and receipt["backend"] == "d3d12", "wrong build profile")
    require(receipt["buildId"] == result["buildId"] and receipt["inputs"]["kit"] == trace["kit"]
            and receipt["inputs"]["sdkSha256"] == trace["sdk"], "unexpected kit identity")
    require(receipt["files"] == inventory(package / "app"), "published files changed")
    actual = receipt["content"]
    require({name: slot["delivery"] for name, slot in actual.items()} ==
            {name: pin for name, (_, pin) in packages.items()}, "wrong content packages")
    require(actual["p"]["delivery"] == BASE_DELIVERY and
            actual["p"]["contentRevision"] != actual["q"]["contentRevision"] and
            actual["p"]["compatibility"] == actual["q"]["compatibility"], "unusable content pair")
    link_map = package / "work" / receipt["map"]
    require(digest(link_map) == receipt["mapSha256"] and b"DrawObserved" in link_map.read_bytes(),
            "missing linked DrawObserved")
    return receipt


def build(out, source_kit, dotnet, variant, jobs):
    require(os.name == "nt" and 1 <= jobs <= 16, "Windows x64 build tools and 1..16 jobs required")
    source_kit = source_kit.resolve(strict=True)
    dotnet = dotnet.resolve(strict=True)
    out = out.resolve()
    for source in (ROOT, source_kit.parent, dotnet.parent):
        require(not out.is_relative_to(source), "output must be outside checkout, baseline and .NET SDK")
    out.mkdir(parents=True)
    base = baseline()
    inputs = [Path(__file__), HERE / "materials.py", HERE / "prepare_circuit.py", Path(base.__file__),
              HERE / "CircuitObservation.cs", ROOT / "engine/bridges/dev_session/WindowObservation.cs",
              HERE.parents[1] / "fixtures/circuit.json", HERE.parents[1] / "fixtures/circuit-b.json",
              *(HERE / name for name in NATIVE)]
    originals = {path.relative_to(ROOT).as_posix(): digest(path) for path in inputs}
    base.setup(out, dotnet)
    command = base.command
    original = copy_inputs(source_kit, out)
    trace_sdk(out, command, jobs)
    packages = pair(out, command)
    game = project(out)
    managed = prepare(game, variant)

    kit = out / "kit"
    instrument(kit)
    trace = seal_kit(out, original)
    driver = kit / "nova_platform.py"
    package = out / "package"
    p, q = packages["p"], packages["q"]
    result = json.loads(command(out, "build", *PYTHON, driver, "build", "--kit-pin", trace["kit"],
                                "--language", "managed", "--profile", "development", "--project", game,
                                "--base", p[0], "--base-pin", p[1], "--alternate", q[0], "--alternate-pin", q[1],
                                "--dotnet", dotnet, "--out", package, "--jobs", jobs))
    command(out, "verify", *PYTHON, driver, "verify", "--package", package, "--pin", result["receipt"])
    receipt = verify_package(package, result, packages, trace)
    require(checked(source_kit / "kit.json", KIT) == original and
            all(digest(source_kit / name) == pin for name, pin in original["files"].items()),
            "original kit changed during build")
    require(all(digest(ROOT / name) == pin for name, pin in originals.items()),
            "observer source changed during build")
    report = dict(task="RFOBS-02-BUILD", variant=variant, buildId=receipt["buildId"],
                  receipt=result["receipt"], files=receipt["files"], content=receipt["content"],
                  baseline=dict(kit=KIT, sdk=original["sdkSha256"], sources=SOURCES,
                                sourceSubset=digest(out / "sources.json"), delivery=BASE_DELIVERY),
                  trace=trace, managed=managed, entry=receipt["entry"],
                  tools=originals,
                  commands=digest(out / "commands.jsonl"), argv=sys.argv)
    print(json.dumps(dict(out=str(out), pin=write(out / "report.json", report),
                          buildId=report["buildId"], receipt=result["receipt"])))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kit", type=Path, required=True, help="pinned RFBASE-01 a07/kit")
    parser.add_argument("--dotnet", type=Path, required=True, help="dotnet.exe under a .NET 10 x64 SDK")
    parser.add_argument("--out", type=Path, required=True, help="new outside directory")
    parser.add_argument("--variant", choices=("original", "moved"), default="original")
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    build(args.out, args.kit, args.dotnet, args.variant, args.jobs)
