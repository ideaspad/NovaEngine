"""Produce the standalone Windows C++ prefixes for the SDK installer."""
from __future__ import annotations

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

_ROOT = Path(__file__).resolve().parents[2]
_BUILDER = _ROOT / "tools/project_builder"
sys.path.insert(0, str(_BUILDER))
try:
    from nova_builder import library_distribution as distribution, platform
    from nova_builder.cmake_work import cmake_work
finally:
    sys.path.pop(0)

_RUNTIME = distribution.runtime_files("windows")
_DIRECT = (
    "include/nova/direct.hpp", "lib/nova_direct.lib",
    *("lib/cmake/NovaDirect/NovaDirect" + part + ".cmake"
      for part in ("Config", "ConfigVersion", "Targets", "Targets-release")),
)


def _stage_runtime(kit: Path, stage: Path) -> dict:
    # The outer installer authenticates kit.json against the supplied kit pin.
    # Copy the published Runtime only, never the managed host or its World SDK.
    manifest = kit / "kit.json"
    platform._plain(manifest)
    value = platform._read(manifest, platform._sha(manifest))
    if (value.get("schema") != "nova.platform.kit.v1" or value.get("target") != "windows"
            or not isinstance(value.get("files"), dict)):
        raise ValueError(f"Expected a Windows platform kit at {manifest}")
    platform._plain(kit / "sdk")
    source = kit / "sdk/runtime"
    expected = {}
    for name in _RUNTIME:
        key = "sdk/runtime/" + name
        if not platform._digest(value["files"].get(key)):
            raise ValueError(f"Missing or invalid digest for {key} in {manifest}")
        expected[name] = value["files"][key]
    platform._match(platform._files(source), expected, source)
    content = {}
    for name in _RUNTIME:
        data = distribution.read_file(source / name, "sdk/runtime/" + name)
        if distribution.sha256(data) != expected[name]:
            raise ValueError(f"Changed Runtime input at {source / name}")
        distribution.check_paths(data, name)
        content["runtime/windows/" + name] = data
        target = stage / "runtime" / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
    distribution.validate_runtime(content, "windows")
    platform._match(platform._files(stage / "runtime"), expected, stage / "runtime")
    return {"runtime/" + name: digest for name, digest in expected.items()}


def _build(stage: Path, scratch: Path, work: Path, jobs: int) -> None:
    temp = scratch / "temp"
    temp.mkdir()
    env = dict(os.environ, TEMP=str(temp), TMP=str(temp), VSLANG="1033")
    env.pop("DESTDIR", None)

    def run(label, *args):
        log = work / (label + ".log")
        with log.open("xb") as stream:
            result = subprocess.run(["cmake", *map(str, args)], cwd=scratch, env=env, stdout=stream,
                                    stderr=subprocess.STDOUT, timeout=1800)
        if result.returncode:
            raise RuntimeError(f"{label} exited with {result.returncode}, see {log}")

    # The existing SDK archive hook maps build paths and keeps checkout names
    # out of MSVC archive members. Use only the just-staged dependency configs.
    flags = [
        "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DNOVA_SHIPPING=ON",
        f"-DCMAKE_PROJECT_INCLUDE={_BUILDER.as_posix()}/windows_sdk.cmake",
        f"-DNovaRuntime_DIR={stage.as_posix()}/runtime/lib/cmake/NovaRuntime",
    ]
    for name, source, options in (
        ("resources", "engine/asset/library",
         ["-DNOVA_RESOURCES_WORLD=OFF", "-DNOVA_RESOURCES_SHIPPING_STRIP=ON"]),
        ("direct", "engine/library/direct",
         [f"-DNovaResources_DIR={stage.as_posix()}/resources/lib/cmake/NovaResources",
          f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}"]),
    ):
        tree = scratch / ("build-" + name)
        run("configure-" + name, "-S", _ROOT / source, "-B", tree, *flags, *options,
            f"-DCMAKE_INSTALL_PREFIX={(stage / name).as_posix()}")
        run("build-" + name, "--build", tree, "--parallel", jobs, "--target", "install")


def _check_install(stage: Path, runtime: dict) -> dict:
    resources = distribution.resources_snapshot(stage / "resources", "windows")
    expected = {**runtime, **{"resources/" + name: digest for name, digest in resources.items()}}
    for name in _DIRECT:
        path = "direct/" + name
        data = distribution.read_file(stage / path, path)
        if path.endswith(".lib"):
            distribution._archive(data, "windows", path, symbols=(b"Draw@direct@nova",))
        expected[path] = distribution.sha256(data)
    platform._match(platform._files(stage), expected, stage)
    for name in sorted(expected.keys() - runtime.keys()):
        distribution.check_paths((stage / name).read_bytes(), name)
    return expected


def install(*, kit: Path, out: Path, work: Path, jobs: int) -> dict:
    """Add a fresh native-sdk directory to an installation with an already pinned kit."""
    if type(jobs) is not int or jobs < 1:
        raise ValueError("Expected a positive job count")
    kit = kit.resolve(strict=True)
    for path in (out, work):
        if os.path.lexists(path):
            raise FileExistsError(path)
    out, work = out.resolve(), work.resolve()
    if out.is_relative_to(work) or work.is_relative_to(out):
        raise ValueError("Separate the native SDK and build directories")
    if out.is_relative_to(kit) or out.is_relative_to(_ROOT):
        raise ValueError(f"Output inside a native SDK input at {out}")
    platform._fresh(work, kit, _ROOT)
    with cmake_work(work) as scratch:
        stage = scratch / "install"
        runtime = _stage_runtime(kit, stage)
        _build(stage, scratch, work, jobs)
        files = _check_install(stage, runtime)
        # Publish on the output volume, even when work is on another drive.
        out.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=out.parent) as folder:
            pending = Path(folder) / "native-sdk"
            for name in files:
                (pending / name).parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(stage / name, pending / name)
            platform._match(platform._files(pending), files, pending)
            pending.rename(out)
    return {"files": len(files), "archives": {k: v for k, v in files.items() if k.endswith(".lib")}}
