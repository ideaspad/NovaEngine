"""Compile the platform object bridge against the real Runtime and World without a VM or GPU."""
from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]


def run(out: Path) -> None:
    out = out.resolve()
    if out.is_relative_to(ROOT):
        raise ValueError("choose a fresh output directory outside the checkout")
    out.mkdir(parents=True, exist_ok=False)
    env = dict(os.environ, TMP=str(out), TEMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")

    def execute(*args):
        subprocess.run(list(map(str, args)), cwd=out, env=env, check=True, timeout=240)

    # project.hpp consumes the generated language types but this test does not
    # link the transport. Exercise the generic ABI independently of sample data.
    sdk = ROOT / "sdk/csharp"
    generator = sdk / "generate.py"
    identity = hashlib.sha256(generator.read_bytes() + (sdk / "abi.json").read_bytes()).hexdigest()
    execute(sys.executable, "-B", generator, "--no-halo", "--platform", "windows",
            "--build-id", identity, "--out", out / "contract")
    public = [ROOT / "engine/library/public", ROOT / "engine/scene/library/public"]
    private = [ROOT / "engine/scene/library/src", ROOT / "engine/foundation"]
    consumer = [ROOT / "templates/library/shared", ROOT / "engine/asset/library/public",
                ROOT / "engine/scripting/language/public", out / "contract/include"]
    sources = [ROOT / "engine/library/src/runtime.cpp", ROOT / "engine/scene/library/src/world.cpp",
               ROOT / "engine/scene/library/src/world_commit.cpp", ROOT / "engine/bridges/scene/world_service.cpp"]
    msvc = os.name == "nt"
    compiler = shutil.which("cl.exe" if msvc else os.environ.get("CXX", "c++"))
    if not compiler:
        raise RuntimeError("run in a C++20 compiler environment")
    flags = (["/nologo", "/std:c++20", "/MD", "/O2", "/utf-8", "/permissive-", "/GR-", "/W4", "/WX",
              "/EHs-c-", "/D_HAS_EXCEPTIONS=0", "/fp:precise"] if msvc else
             ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-fno-rtti", "-fno-exceptions"])
    objects = []
    for source in [*sources, HERE / "world_objects.cpp"]:
        includes = [*public, *(private if source in sources else consumer)]
        target = out / (source.stem + (".obj" if msvc else ".o"))
        if msvc:
            execute(compiler, *flags, *(f"/I{p}" for p in includes), "/c", source, f"/Fo{target}")
        else:
            execute(compiler, *flags, *(f"-I{p}" for p in includes), "-c", source, "-o", target)
        objects.append(target)
    exe = out / ("world_objects.exe" if msvc else "world_objects")
    if msvc:
        execute(compiler, "/nologo", "/MD", *objects, f"/Fe{exe}")
    else:
        execute(compiler, *objects, "-pthread", "-o", exe)
    execute(exe)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    run(parser.parse_args().out)
