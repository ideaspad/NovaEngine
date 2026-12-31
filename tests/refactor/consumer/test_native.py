"""Verify RFFLOW-01 native isolation, missing packages and recovery. No window or device."""
import argparse
import importlib.util
import json
from pathlib import Path
import shutil


HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("counter_native", HERE / "native.py")
n = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(n)
require, digest, inventory, read = n.require, n.digest, n.inventory, n.gfx.read


def deployment(root, files, source):
    expected = {Path(name).name for name in n.COMMON} | {n.DISPLAY}
    if source:
        expected.add(n.PREVIEW)
    require(expected == files.keys() and inventory(root) == files, "wrong application layout")


def inspect(root, pin):
    path = root / "report.json"
    require(digest(path) == pin, "native report mismatch")
    report = read(path)
    require(report["task"] == "RFFLOW-01-NATIVE", "unexpected native package")
    for name, sha in report["inputs"].items():
        require(digest(n.ROOT / name) == sha, f"changed input: {name}")
    for name, sha in report["commands"].items():
        require(digest(root / name) == sha, f"changed commands: {name}")
    provider = root / "direct"
    require(digest(provider / "report.json") == report["renderer"], "changed renderer report")
    rendering = read(provider / "report.json")
    for key in ("preview", "direct"):
        require(rendering[key] == report[key], "different renderer or SDK")
    sdk = provider / "sdk"
    files = {**report["direct"]["files"], **{"preview/" + k: v for k, v in report["preview"]["files"].items()}}
    require(inventory(sdk) == files, "changed rendering SDK")
    preview = report["preview"]
    require(digest(provider / "retired-preview/NovaDirectPreview.map") == preview["map"]
            and digest(provider / "logs/preview-link.log") == preview["link"]
            and digest(provider / "retired-preview/direct/generated/quad_shaders.hpp") == preview["shaders"]
            and digest(provider / "retired-build/direct/generated/quad_shaders.hpp") == preview["shaders"],
            "preview binary evidence mismatch")
    require(digest(root / "effects/report.json") == report["effects"] and
            inventory(root / "effects/sdk") == read(root / "effects/report.json")["sdk"]["files"]
            and inventory(root / "glyphs/sdk") == report["glyphs"]["files"], "unexpected effects or glyph SDK")
    if report["ui"]["mode"] == "source":
        ui = root / "ui/install.json"
        require(digest(ui) == report["ui"]["report"]
                and inventory(root / "ui/sdk") == read(ui)["variants"]["full"]["files"], "unexpected UI SDK")
    for label in ("source", "pack"):
        source = label == "source"
        work, info = root / label, report[label]
        app = info["app"]
        deployment(work / "app", app, source)
        require(all(app[Path(name).name] == digest(root / name) for name in n.COMMON), "wrong shared DLL")
        if source:
            require(app[n.PREVIEW] == preview["dll"], "wrong preview implementation")
        require(app[n.DISPLAY] == info["dll"] == digest(work / "build" / n.DISPLAY), "display binary mismatch")
        require(info["project"] == inventory(work / "project"), "changed external project")
        for name, key in (("display-includes.json", "includes"), ("build/compile_commands.json", "compile"),
                          ("build/NovaCounter.map", "map"), ("logs/display-link.log", "link")):
            require(digest(work / name) == info[key], f"changed evidence: {name}")
        units = read(work / "display-includes.json")
        includes = {Path(path) for paths in units.values() for path in paths}
        own = {"display.cpp", "window.cpp", "decode.cpp" if source else "io.cpp"}
        require({Path(p) for p in units} == {work / "project" / name for name in own}, "wrong client sources")
        allowed = [p / "include" for p in n.prefixes(sdk, source)]
        headers = {p.name for p in includes if p.is_relative_to(sdk)}
        public = {"runtime.hpp", "frame.hpp", "resources.hpp", "resources_change.hpp", "direct.hpp"}
        require(headers == ({"direct_preview.hpp"} if source else public), "wrong public headers")
        for path in includes:
            require(not path.is_relative_to(n.ROOT) and
                    (not path.is_relative_to(root) or path.is_relative_to(work / "project")
                     or any(path.is_relative_to(folder) for folder in allowed)), f"non-public dependency: {path}")
        require((n.PREVIEW.lower() in info["imports"]) == source and ("d3d12.dll" in info["imports"]) != source,
                "wrong DLL dependencies")
    return report


# Exercise the C ABI before opening a display. No messages, device or window.
CALLER = """#include "display.h"

int main(void) {
    CounterInput event = {0};
    CounterReceipt receipt = {0};
    if (CounterNext(&event) != 1 || CounterDraw(0, 0, 0, 0, 0, &receipt) != 1 || receipt.status != 1) {
        return 1;
    }
#ifndef NOVA_PACK_ONLY
    if (CounterDiscard() != 1) {
        return 2;
    }
#endif
    return CounterClose() == 0 ? 0 : 3;
}
"""


def recover(root, out, vs_root, label, expected):
    source = label == "source"
    work = out / label
    project = work / "project"
    shutil.copytree(root / label / "project", project)
    shutil.copyfile(root / "direct/records.cmake", work / "records.cmake")
    run = n.embed.Run(work, vs_root=vs_root)
    sdk = out / "moved sdk"
    build = work / "build"
    # A package from the other profile must never silently satisfy this client.
    run("wrong-package", "cmake", "-S", project, "-B", build, *n.gfx.lifetime.OPTIONS,
        *n.gfx.lifetime.search_paths(*n.prefixes(sdk, not source)), n.mode(source), "-DNOVA_SHIPPING=ON",
        expected_error="NovaDirectPreviewConfig.cmake" if source else "NovaDirectConfig.cmake")
    require(not (build / n.DISPLAY).exists(), "wrong package produced a display")
    restored = n.display(run, sdk, source)
    for key in ("imports", "exports", "project", "mutex"):
        require(restored[key] == expected[key], f"recovery changed {label} {key}")
    if source:
        shutil.copyfile(sdk / "preview/bin" / n.PREVIEW, build / n.PREVIEW)
    caller = work / "caller.c"
    caller.write_text(CALLER, encoding="utf-8")
    exe = build / "caller.exe"
    flags = [] if source else ["/DNOVA_PACK_ONLY=1"]
    run("compile-c", "cl", "/nologo", "/std:c11", "/W4", "/WX", "/utf-8", "/MD", *flags,
        "/I" + str(project), caller, "/Fe" + str(exe), "/link", build / "NovaCounter.lib")
    run("before-open", exe)
    return dict(recovered=restored, caller=digest(exe), commands=digest(work / "commands.jsonl"))


def verify(build, pin, out, vs_root=None):
    build = build.resolve(strict=True)
    out = out.resolve()
    require(not out.exists() and not out.is_relative_to(n.ROOT) and not out.is_relative_to(build),
            "supply a fresh external test directory separate from the build")
    report = inspect(build, pin)
    out.mkdir(parents=True)
    shutil.copytree(build / "direct/sdk", out / "moved sdk")
    recovered = {label: recover(build, out, vs_root, label, report[label]) for label in ("source", "pack")}
    require(inventory(out / "moved sdk") == inventory(build / "direct/sdk"), "consumer changed SDK")
    contaminated = out / "contaminated"
    shutil.copytree(build / "pack/app", contaminated)
    shutil.copyfile(build / "source/app" / n.PREVIEW, contaminated / n.PREVIEW)
    # A matching file manifest still cannot authorize the preview DLL in the delivery.
    try:
        deployment(contaminated, inventory(contaminated), False)
    except RuntimeError as exc:
        require(str(exc) == "wrong application layout", "unexpected package rejection")
    else:
        raise RuntimeError("delivery accepted preview DLL")
    require(inspect(build, pin) == report, "upstream build changed")
    result = dict(build=pin, test=digest(Path(__file__)), recovered=recovered,
                  rejected=["source-with-delivery-sdk", "pack-with-preview-sdk", "preview-in-delivery"])
    n.write(out / "report.json", result)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path)
    args = parser.parse_args()
    result = verify(**vars(args))
    print(json.dumps(dict(pin=digest(args.out / "report.json"), rejected=result["rejected"])))
