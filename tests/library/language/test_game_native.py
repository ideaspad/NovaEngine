"""LBLANG-02. Compile and run the game protocol in a Windows x64 MSVC developer shell."""
import argparse
from pathlib import Path
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[3]


def table(keys):
    return "#define NOVA_GAME_TEXTURES {" + ",".join(
        f"{{{guid}, {local}, {present}, nova::resources::Kind::Texture}}"
        for guid, local, present in keys) + "}\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    if out.is_relative_to(ROOT):
        parser.error("select a fresh directory outside the checkout")
    out.mkdir(parents=True, exist_ok=False)
    sdk = ROOT / "sdk/csharp"
    language = ROOT / "engine/scripting/language"
    subprocess.run([sys.executable, "-I", "-B", sdk / "generate.py", "--no-halo",
                    "--platform", "windows", "--build-id", "a" * 64, "--out", out / "generated"],
                   cwd=out, check=True)
    headers = [out / "generated/include", ROOT / "engine/library/public", ROOT / "engine/asset/library/public",
               ROOT / "templates/library/shared", language / "public"]
    common = ["cl", "/nologo", "/std:c++20", "/W4", "/WX", "/GR-", "/EHs-c-", "/permissive-", "/utf-8",
              *("/I" + str(path) for path in headers)]
    sources = [ROOT / "engine/library/src/runtime.cpp",
               *(language / "src" / name for name in ("language.cpp", "requests.cpp", "transport.cpp"))]
    subprocess.run([*common, "/c", *sources], cwd=out, check=True)
    objects = [out / source.with_suffix(".obj").name for source in sources]
    slots = [(1, 0, 1)] + [(i, 0, 0) for i in range(1, 16)]
    for name, header in (("legacy", (ROOT / "tests/library/gameplay/project.h").read_text(encoding="utf-8")),
                         ("whole", "#define NOVA_GAME_TEXTURE 23ULL\n"), ("many", table(slots))):
        work = out / name
        work.mkdir()
        (work / "project.h").write_text(header, encoding="utf-8")
        subprocess.run([*common, "/I" + str(work), sdk / "Nova.Game.cpp", Path(__file__).with_name("game_native.cpp"),
                        *objects, "/Fe:protocol.exe"], cwd=work, check=True)
        subprocess.run([work / "protocol.exe"], cwd=work, check=True, timeout=30)
    for name, keys, reason in (("overflow", slots + [(16, 0, 0)], b"Invalid texture slot count"),
                               ("duplicate", [slots[0]] * 2, b"Invalid or duplicate texture key"),
                               ("bad_slice", [(1, 42, 0)], b"Invalid or duplicate texture key")):
        work = out / name
        work.mkdir()
        (work / "project.h").write_text(table(keys), encoding="utf-8")
        probe = subprocess.run([*common, "/I" + str(work), "/c", sdk / "Nova.Game.cpp"],
                               cwd=work, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (work / "compile.log").write_bytes(probe.stdout)
        if not probe.returncode or reason not in probe.stdout:
            raise RuntimeError(f"{name}: missing expected failure, see {work / 'compile.log'}")
        print(f"{name} rejected")


if __name__ == "__main__":
    main()
