"""Cook one startup-only project and exercise its shared C++ host on CPU."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]


def run(out):
    out = out.resolve()
    if out.is_relative_to(ROOT):
        raise ValueError("use a fresh directory outside the repository")
    out.mkdir(parents=True)
    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")

    def execute(*args):
        subprocess.run(list(map(str, args)), cwd=out, env=env, check=True, timeout=300)

    fixture = out / "fixture"
    execute(sys.executable, "-B", HERE / "single_content_fixture.py", "--out", fixture)
    if (fixture / "q").exists() or (fixture / "p/onDemand.pack").exists():
        raise ValueError("single content test received additional packages")
    sdk = ROOT / "sdk/csharp"
    generator = sdk / "generate.py"
    build = hashlib.sha256(generator.read_bytes() + (sdk / "abi.json").read_bytes()).hexdigest()
    execute(sys.executable, "-B", generator, "--no-halo", "--platform", "windows",
            "--build-id", build, "--out", out / "contract")
    engine = ROOT / "engine"
    shared = ROOT / "templates/library/shared"
    includes = [shared, out / "contract/include", fixture / "project", engine / "foundation",
                engine / "asset", engine / "asset/library/src", engine / "scene/library/src"]
    includes.extend(engine / name / "public" for name in (
        "library", "scene/library", "asset/library", "rendering/library", "scripting/language"))
    sources = [engine / "library/src/runtime.cpp", *sorted((engine / "asset/library/src").glob("*.cpp")),
               engine / "bridges/resources/resource_service.cpp", engine / "bridges/resources/world_resources.cpp",
               engine / "bridges/scene/world_service.cpp", engine / "bridges/scene/world_draw.cpp",
               engine / "scene/library/src/world.cpp", engine / "scene/library/src/world_commit.cpp",
               engine / "scene/library/src/world_prefab.cpp", shared / "application.cpp",
               shared / "content.cpp", shared / "frame.cpp", HERE / "single_content_host.cpp"]
    msvc = os.name == "nt"
    compiler = shutil.which("cl.exe" if msvc else os.environ.get("CXX", "c++"))
    if not compiler:
        raise RuntimeError("run in a C++20 compiler environment")
    exe = out / ("host.exe" if msvc else "host")
    if msvc:
        execute(compiler, "/nologo", "/std:c++20", "/O2", "/MD", "/utf-8", "/W4", "/WX", "/permissive-",
                "/GR-", "/EHs-c-", "/D_HAS_EXCEPTIONS=0", *(f"/I{p}" for p in includes), *sources, f"/Fe{exe}")
    else:
        execute(compiler, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti",
                "-pthread", *(f"-I{p}" for p in includes), *sources, "-o", exe)
    _, compatibility, digest = (fixture / "argv.txt").read_text(encoding="utf-8").splitlines()
    execute(exe, "fixture/p", compatibility, digest)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    run(parser.parse_args().out)
