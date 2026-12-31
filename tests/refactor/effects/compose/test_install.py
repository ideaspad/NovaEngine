"""Verify the independent NovaGlyphs installation and failure paths without a graphics device."""
import argparse
import json
from pathlib import Path
import shutil
import sys

import native as n


LOOKUPS = """cmake_minimum_required(VERSION 3.23)
project(CheckOrigins LANGUAGES C)
find_package(NovaGlyphs 2.0 CONFIG QUIET)
if(NovaGlyphs_FOUND OR TARGET Nova::Glyphs)
    message(FATAL_ERROR "Unsupported version accepted")
endif()
find_package(NovaGlyphs CONFIG QUIET COMPONENTS Renderer)
if(NovaGlyphs_FOUND OR TARGET Nova::Glyphs)
    message(FATAL_ERROR "An unrelated component imported the target")
endif()
find_package(NovaGlyphs CONFIG REQUIRED)
set(first "${NovaGlyphs_DIR}")
set(NovaGlyphs_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../second/lib/cmake/NovaGlyphs")
find_package(NovaGlyphs CONFIG QUIET)
if(NovaGlyphs_FOUND OR NOT NovaGlyphs_NOT_FOUND_MESSAGE MATCHES "different installation")
    message(FATAL_ERROR "A mixed installation was accepted")
endif()
set(NovaGlyphs_DIR "${first}")
find_package(NovaGlyphs CONFIG REQUIRED)
get_target_property(origin Nova::Glyphs NOVA_GLYPHS_ORIGIN)
if(NOT origin STREQUAL first)
    message(FATAL_ERROR "Lost first origin")
endif()
"""


def verify(out, vs_root):
    work = out.resolve()
    n.require(not work.exists() and not work.is_relative_to(n.ROOT), "use a new external directory")
    work.mkdir(parents=True)
    inputs = {path.relative_to(n.ROOT).as_posix(): n.digest(path)
              for path in (Path(__file__).resolve(), Path(n.__file__), Path(n.embed.__file__),
                           Path(n.gfx.lifetime.__file__), n.ROOT / "tests/library/audit/check_cmake_exports.py")}
    installation = n.glyphs(work / "glyphs", vs_root, inputs)
    run = n.embed.Run(work, vs_root=vs_root)
    sdk = work / "glyphs/sdk"
    # The default LIB discovery looks under library/ and package/. This
    # provider lives at rendering/glyphs, so explicitly include its project.
    report = json.loads(run("exports", sys.executable, "-B", n.ROOT / "tests/library/audit/check_cmake_exports.py",
                            "--json", "--package", "engine/rendering/glyphs/CMakeLists.txt"))
    n.require(report["passed"] and report["package_dag"] == {"NovaGlyphs": []}, "unexpected service dependency")
    project = work / "lookups"
    project.mkdir()
    (project / "CMakeLists.txt").write_text(LOOKUPS, encoding="utf-8")
    shutil.copytree(sdk, work / "second")
    run("lookups", "cmake", "-S", project, "-B", work / "import", *n.gfx.lifetime.OPTIONS,
        *n.gfx.lifetime.search_paths(sdk))
    rejected = ["version", "component", "conflicting installation"]

    shutil.copytree(work / "glyphs/consumer", work / "consumer")
    restored = {}
    for label, missing in (("missing-dll", n.DLL), ("missing-lib", n.LIB)):
        broken = work / (label + "-sdk")
        shutil.copytree(sdk, broken, ignore=shutil.ignore_patterns(Path(missing).name))
        run(label + "-reject", "cmake", "-S", work / "consumer", "-B", work / label, *n.gfx.lifetime.OPTIONS,
            *n.gfx.lifetime.search_paths(broken), expected_error="references the file")
        n.require(not (work / label / "build.ninja").exists(), "unexpected build after rejection")
        rejected.append(label)
        shutil.copyfile(sdk / missing, broken / missing)
        restored[label] = n.probe(run, broken, label)["result"]
        n.require(restored[label] == installation["smoke"]["result"], "unexpected recovery result")

    # A stale signed-off input must be rejected before deploying any bytes.
    old, copy = work / "old", work / "untrusted"
    old.mkdir()
    n.write(old / "summary.json", {"native": {"install": "0" * 64}})
    try:
        n.ui_sdk(copy, vs_root, old, {})
    except RuntimeError as error:
        n.require("unrecognized RFUI-01 summary" in str(error) and not copy.exists(), "wrong upstream rejection")
        rejected.append("UI summary")
    else:
        raise AssertionError("accepted an unrelated UI run")
    run("unresolved", "cl", "/nologo", "/TC", "/utf-8", "/I", sdk / "include", work / "consumer/probe.c",
        expected_error="NovaGlyphRasterize")
    n.require("LNK2019" in (run.logs / "unresolved.log").read_text(errors="replace"),
              "expected unresolved public symbol without import library")
    rejected.append("unlinked")
    n.require(n.inventory(sdk) == installation["files"], "tests altered SDK")
    for path, pin in inputs.items():
        n.require(n.digest(n.ROOT / path) == pin, f"changed test input: {path}")
    result = dict(inputs=inputs, glyphs=installation, rejected=rejected, restored=restored,
                  commands=[n.digest(work / p / "commands.jsonl") for p in (".", "glyphs")])
    n.write(work / "report.json", result)
    print(json.dumps(dict(pin=n.digest(work / "report.json"), rejected=rejected, restored=restored)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path)
    verify(**vars(parser.parse_args()))
