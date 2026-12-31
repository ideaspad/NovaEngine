"""MSVC x64. Cook a real startup-only project and exercise the public resource API."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(HERE.parents[1] / "assets"))
from startup_project import cook_project, create_project, generators, texture


def fixtures(out: Path, profile: str):
    project, tools = out / "project", out / "tools"
    create_project(project)
    generators(tools)
    args = []
    for revision, red in (("first", 40), ("update", 93)):
        (project / "art/seed.png").write_bytes(texture(red))
        directory, digest = cook_project(project, tools, out / revision, profile=profile)
        delivery = json.loads((directory / "delivery.json").read_bytes())
        if set(delivery["packs"]) != {"startup"} or (directory / "onDemand.pack").exists():
            raise ValueError("expected only a startup pack")
        args.extend([directory, delivery["target"], profile, str(delivery["abi"]), delivery["compatibility"], digest])
    return args


def run(out: Path):
    out = out.resolve()
    if out.is_relative_to(ROOT):
        raise ValueError("choose a new output directory outside the checkout")
    out.mkdir(parents=True)
    os.environ.update(TMP=str(out), TEMP=str(out), TMPDIR=str(out))
    src = ROOT / "engine/asset/library/src"
    public = [ROOT / "engine/library/public", ROOT / "engine/asset/library/public"]
    private = [ROOT / "engine/asset", ROOT / "engine/foundation", src]
    engine = [ROOT / "engine/library/src/runtime.cpp", *sorted(src.glob("*.cpp")),
              ROOT / "engine/bridges/resources/resource_service.cpp"]
    flags = ["/nologo", "/std:c++20", "/W4", "/WX", "/O2", "/MD", "/permissive-", "/GR-", "/EHs-c-",
             "/utf-8", "/D_HAS_EXCEPTIONS=0", *(f"/I{p}" for p in public)]
    for profile in ("development", "shipping"):
        work = out / profile
        args = fixtures(work, profile)
        strip = int(profile == "shipping")
        subprocess.run(["cl.exe", *flags, f"/DNOVA_RESOURCES_SHIPPING_STRIP={strip}",
                        *(f"/I{p}" for p in private), "/c", *engine], cwd=work, check=True)
        subprocess.run(["cl.exe", *flags, f"/I{HERE.parent}", HERE / "verify.cpp", HERE.parent / "project/io.cpp",
                        *sorted(work.glob("*.obj")), "/Fe:verify.exe"], cwd=work, check=True)
        # Pass relative paths so a non-ASCII checkout cannot be lost in narrow argv.
        subprocess.run([work / "verify.exe", *(p.relative_to(work) if isinstance(p, Path) else p for p in args)],
                       cwd=work, check=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    run(parser.parse_args().out)
