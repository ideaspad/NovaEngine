"""TEST-010-02/05/06/09/13. Windows x64 installed managed game, no GPU."""
import argparse
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import zlib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]


def run(*cmd, cwd):
    print(*cmd, flush=True)
    subprocess.run(cmd, cwd=cwd, check=True)


def install(out, sdk, dotnet, version, *, halo=True):
    headers = dotnet / "packs/Microsoft.NETCore.App.Host.win-x64" / version / "runtimes/win-x64/native"
    for name, src, flags in (
        ("runtime", "cmake/library", []),
        ("world", "engine/scene/library", []),
        ("resources", "engine/asset/library",
         ["-DNOVA_RESOURCES_WORLD=ON", "-DNOVA_RESOURCES_SHIPPING_STRIP=ON"]),
        ("halo", "tests/library/metadata", []),
        ("language", "engine/scripting/language", [f"-DNOVA_LANGUAGE_HALO={'ON' if halo else 'OFF'}"]),
        ("coreclr", "engine/modules/coreclr", [f"-DHOSTFXR_INCLUDE={headers.as_posix()}"]),
    ):
        if name == "halo" and not halo:
            continue
        run("cmake", "-G", "Ninja", "-S", ROOT / src, "-B", name,
            "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_PREFIX_PATH={sdk.as_posix()}",
            f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}", *flags, cwd=out)
        run("cmake", "--build", name, "--parallel", "3", cwd=out)
        run("cmake", "--install", name, "--prefix", sdk, cwd=out)


def add_texture(root):
    """Add a whole green texture, distinguishable from the red 1x1 slice."""
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    def update(name, change):
        path = root / name
        document = json.loads(path.read_text(encoding="utf-8"))
        change(document)
        path.write_text(json.dumps(document), encoding="utf-8")

    header = struct.pack(">IIBBBBB", 2, 2, 8, 6, 0, 0, 0)
    pixels = (b"\0" + b"\0\xff\0\xff" * 2) * 2
    (root / "art/orb.png").write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
                                       chunk(b"IDAT", zlib.compress(pixels)) + chunk(b"IEND", b""))
    guid = "c300000000000013"
    key = "game:gear/orb"
    (root / "art/orb.png.meta").write_text(json.dumps({"guid": guid, "key": "gear/orb", "type": "Texture",
                                                       "import": {"slices": []}}), encoding="utf-8")
    update("assets.ids.json", lambda meta: meta["events"].append({"allocate": guid, "key": key, "locals": []}))
    update("nova.project.json", lambda project: project["groups"]["startup"].append(key))


def exercise(out, sdk, dotnet, version, *, multi=False):
    sys.path[:0] = [str(HERE.parent / "build"), str(ROOT / "tools/asset_baker"), str(ROOT / "tools/project_builder")]
    from project_fixture import write_project
    from nova_builder.library_project import build_project

    project = out / "project"
    # Keep a clean five-file project for nova_platform build --project.
    game = out / "game"
    game.mkdir()
    host = HERE.parent / "managed_game_host"
    for name in ("Game.cs", "project.h"):
        shutil.copyfile((host if multi else HERE) / name, game / name)
    shutil.copyfile(HERE / "Player.cs", game / "Player.cs")
    language = sdk / "share/NovaLanguage"
    shutil.copyfile(language / "Nova.Game.cpp", game / "project.cpp")
    shutil.copyfile(language / "Nova.Game.cs", game / "Nova.Game.cs")
    shutil.copytree(game, project)
    for name in ("project.hpp", "world_objects.hpp"):
        shutil.copyfile(ROOT / "templates/library/shared" / name, project / name)
    # Build from explicit source files outside the checkout. No ambient packages.
    shutil.copyfile(HERE / "Game.csproj", project / "Game.csproj")
    (project / "NuGet.Config").write_text("<configuration><packageSources><clear/></packageSources></configuration>")
    build = [dotnet / "dotnet.exe", "build", "Game.csproj", "-c", "Release",
             f"-p:NovaSdkDir={language.as_posix()}", "-p:UseSharedCompilation=false"]
    run(*build, "-o", out / "app", cwd=project)
    run("cmake", "-S", host, "-B", "consumer", "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_PREFIX_PATH={sdk.as_posix()}",
        f"-DGAME_PROJECT={project.as_posix()}", cwd=out)
    run("cmake", "--build", "consumer", cwd=out)
    tools = out / "tools"
    for name, script in (("NovaModules", "engine/bridges/registration/generate.py"),
                         ("NovaMetadata", "tools/binding_generator/library_metadata.py")):
        package = tools / "share" / name
        package.mkdir(parents=True)
        shutil.copyfile(ROOT / script, package / Path(script).name)
    content = write_project(out / "source")
    if multi:
        add_texture(content)
    receipt = build_project(content, out / "cooked", target="windows", profile="shipping", abi=3, tools=tools)
    delivery = out / "cooked" / receipt["directory"]
    command = [out / "consumer/host.exe", dotnet / "host/fxr" / version / "hostfxr.dll",
               out / "app/Game.runtimeconfig.json", out / "app/Game.dll", delivery,
               receipt["compatibility"], receipt["delivery"]["sha256"]]
    result = subprocess.run(command, cwd=out, stdout=subprocess.PIPE, timeout=60)
    print(result.stdout.decode("utf-8"), flush=True)
    expected = b"frames=8 records=16" if multi else b"frames=6 records=12"
    if result.returncode or b"MANAGED_GAME_PASS sessions=2 " + expected not in result.stdout:
        raise RuntimeError(f"wrong game output: {result!r}")
    if multi:
        # Keep the native SDK and managed language ABI identical. Only the
        # game wire revision changes, so a loader failure is not a pass.
        mixed_project = out / "mixed-project"
        shutil.copytree(project, mixed_project, ignore=shutil.ignore_patterns("obj", "bin"))
        source = mixed_project / "Nova.Game.cs"
        code = source.read_text(encoding="utf-8")
        if code.count("0x4e470002") != 1:
            raise RuntimeError("update mixed game protocol fixture")
        source.write_text(code.replace("0x4e470002", "0x4e470001"), encoding="utf-8")
        run(*build, "-o", out / "mixed", cwd=mixed_project)
        mixed = command.copy()
        mixed[2:4] = [out / "mixed/Game.runtimeconfig.json", out / "mixed/Game.dll"]
        rejection = subprocess.run(mixed, cwd=out, capture_output=True, timeout=30)
        if (rejection.returncode != 5 or b"ran=0 stopped=1" not in rejection.stdout or
                b"PROTOCOL_INCOMPATIBLE frames=0 sprites=0 submissions=0" not in rejection.stdout):
            raise RuntimeError(f"mixed protocol not rejected cleanly: {rejection!r}")
        print("mixed game protocol rejected before submission and released")
    for index, label in ((-2, "compatibility"), (-1, "delivery")):
        invalid = command.copy()
        invalid[index] = "0" * 64
        result = subprocess.run(invalid, cwd=out, capture_output=True, timeout=30)
        if result.returncode != 5 or b"ran=0 stopped=1" not in result.stdout:
            raise RuntimeError(f"{label} rejection or cleanup failed: {result!r}")
        print(label, "rejected and released")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--dotnet", type=Path, required=True, help=".NET 10 x64 SDK root")
    parser.add_argument("--version", default="10.0.16", help="Matching host pack and runtime")
    args = parser.parse_args()
    out = args.out.resolve()
    if out.is_relative_to(ROOT):
        parser.error("Use a fresh external directory")
    out.mkdir(parents=True)
    root = args.dotnet.resolve(strict=True)
    install(out, out / "prefix", root, args.version)
    sdk = out / "sdk"
    (out / "prefix").rename(sdk)
    exercise(out, sdk, root, args.version)
    multi = out / "multi"
    multi.mkdir()
    install(multi, multi / "prefix", root, args.version, halo=False)
    (multi / "prefix").rename(multi / "sdk")
    exercise(multi, multi / "sdk", root, args.version, multi=True)


if __name__ == "__main__":
    main()
