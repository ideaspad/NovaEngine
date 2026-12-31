"""Build two independently linked wasm32 Halo applications against installed SDKs only."""
import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent


def main():
    command = argparse.ArgumentParser(description=__doc__)
    for name in ("repo", "graphics", "provider", "emscripten", "build-node", "cache", "feed", "work"):
        command.add_argument("--" + name, type=Path, required=True)
    command.add_argument("--webgl", action="store_true")
    command.add_argument("--variant", action="store_true", help="also publish a disposable opacity-only edit")
    args = command.parse_args()
    for name, value in vars(args).items():
        if isinstance(value, Path):
            setattr(args, name, value.resolve())
    web = args.repo / "tests/library/language/web"
    sys.path.insert(0, str(web))
    from run_web import cmake_work
    from verify import require

    work, gfx, provider = args.work, args.graphics, args.provider
    for parent in (args.repo, HERE, gfx, provider, args.cache, args.feed, args.emscripten):
        require(not work.is_relative_to(parent), "external --work required")
    work.mkdir(parents=True)
    with cmake_work(work, cache=args.cache) as scratch:
        return build_consumer(args, web, scratch)


def build_consumer(args, web, scratch):
    from run_web import setup, write
    from signatures import audit
    from verify import digest, inventory, read, require

    work, gfx, provider = args.work, args.graphics, args.provider
    logs = work / "logs"
    logs.mkdir()
    env = setup(args, scratch)

    def run(label, *argv, cwd=work):
        cmd = list(map(str, argv))
        if cmd[0] == "cmake":
            cwd = scratch
        job = subprocess.run(cmd, cwd=cwd, env=env, timeout=1800, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        path = logs / (label + ".log")
        path.write_bytes(job.stdout)
        with (work / "commands.jsonl").open("a", encoding="utf-8") as stream:
            print(json.dumps(dict(cmd=cmd, cwd=str(cwd), exit=job.returncode, log=path.name)), file=stream)
        print(label, job.returncode, flush=True)
        text = job.stdout.decode("utf-8", errors="replace")
        require(job.returncode == 0, f"{path}\n{text[-2200:]}")
        return text

    sdk = gfx / "b/sdk"
    language = provider / "sdk/language"
    game = web.parent / "desktop/render"
    project = web.parents[1] / "resources/project"
    tree = gfx / "data/out/s/web/v05"
    args_v05 = read(gfx / "data/argv.json")["s/web/v05"]
    delivery = read(tree / "delivery.json")
    require(args_v05 == ["s/web/v05", "web", "shipping", "3", delivery["compatibility"],
                         digest(tree / "delivery.json")], "V05 input mismatch")
    require(re.fullmatch(r"[0-9a-f]{64}", delivery["compatibility"]) and
            re.fullmatch(r"[0-9a-f]{64}", delivery["buildId"]), "invalid V05 identity")
    require(delivery["catalog"]["file"] == "catalog.json" and
            {p["file"] for p in delivery["packs"].values()} == {"startup.pack", "onDemand.pack"},
            "unexpected V05 file names")
    for part in (delivery["catalog"], *delivery["packs"].values()):
        require(digest(tree / part["file"]) == part["sha256"], "V05 hash mismatch")
    results = read(gfx / "b/results.json")
    producer = read(provider / "result.json")
    require(results["sdk"] == digest(gfx / "b/sdk.json") and inventory(sdk) == read(gfx / "b/sdk.json"),
            "graphics SDK mismatch")
    require(producer["sdk"] == digest(provider / "sdk.json") and
            inventory(provider / "sdk") == read(provider / "sdk.json"), "language SDK mismatch")
    for key in ("runtime", "shipping"):
        require(inventory(sdk / key) == inventory(provider / "sdk" / key), "different " + key)
    packages = {"NovaLanguage": language, "NovaRuntime": sdk / "runtime", "NovaHalo": sdk / "shipping",
                "NovaResources": sdk / "resources", "NovaWorld": sdk / "world"}
    if args.webgl:
        packages["NovaGraphics"] = sdk / "graphics/ship"
    moved, source, build = work / "packages moved", work / "inputs", work / "build"
    for name, directory in packages.items():
        shutil.copytree(directory, moved / name)
    originals = {name: HERE / name for name in ("host.cpp", "Render.cs", "Render.csproj", "CMakeLists.txt",
                                                "wwwroot/index.html", "wwwroot/main.js")}
    originals.update({name: game / name for name in ("Game.cs", "native.cpp")})
    originals.update({"project/" + name: project / name for name in ("io.cpp", "io.hpp")})
    for name, path in originals.items():
        (source / name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, source / name)
    (source / "fixture.hpp").write_text(
        'constexpr char kCompatibility[] = "' + args_v05[4] + '";\nconstexpr char kDelivery[] = "' +
        args_v05[5] + '";\n', encoding="utf-8")
    inputs = dict(webgl=args.webgl, sdk=inventory(moved), source=inventory(source), pack=inventory(tree),
                  graphics=results["sdk"], language=producer["sdk"], tools={path.name: digest(path) for path in
                  (Path(__file__), web / "run_web.py", web / "verify.py", web / "signatures.py")})
    write(work / "inputs.json", inputs)
    toolchain = args.emscripten / "cmake/Modules/Platform/Emscripten.cmake"
    run("configure", "cmake", "-G", "Ninja", "-S", source, "-B", build,
        f"-DCMAKE_TOOLCHAIN_FILE={toolchain.as_posix()}",
        f"-DCMAKE_CROSSCOMPILING_EMULATOR={args.build_node.as_posix()}",
        "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_CXX_FLAGS_RELEASE=-O1 -g2 -DNDEBUG",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
        "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF", "-DNOVA_WEBGL=" + ("ON" if args.webgl else "OFF"),
        *(f"-D{name}_DIR={(moved / name / 'lib/cmake' / name).as_posix()}" for name in packages))
    run("compile", "cmake", "--build", build, "--parallel", "1", "--verbose")
    run("dependencies", "ninja", "-C", build, "-t", "deps")
    app = work / "game"
    (build / "app").rename(app)
    staged = inventory(app)
    require(staged["Game.cs"] == inputs["source"]["Game.cs"], "game changed")
    for name, fingerprint in inputs["sdk"].items():
        if name.endswith((".a", ".cs", "manifest.json")):
            require(staged["sdk/" + Path(name).name] == fingerprint, "staging mismatch " + name)
    moved.rename(work / "archived-sdk")
    source.rename(work / "archived-source")
    apps = {"base": app}
    if args.variant:
        other = work / "changed"
        shutil.copytree(app, other)
        before = (other / "Game.cs").read_bytes()
        require(before.count(b"TargetOpacity = 0.25f") == 1, "unexpected game")
        (other / "Game.cs").write_bytes(before.replace(b"TargetOpacity = 0.25f", b"TargetOpacity = 0.50f"))
        apps["changed"] = other
    archives = {"runtime", "halo", "world", "world_resources", "resources", "language"}
    if args.webgl:
        archives.add("graphics")

    def check_link(path, managed):
        text = path.read_text(encoding="utf-8", errors="replace")
        linked = set(re.findall(r"(?:lib)?nova_([a-z_]+)\.a\(", text))
        require(linked == archives | ({"web_bridge"} if managed else set()), f"unexpected archives {linked}")
        require(("mono_wasm" in text) == managed and ("BindNative(" in text) != managed, "VM boundary")
        require(("nova::graphics::Draw(" in text) == args.webgl, "wrong rendering path")
        for symbol in ("NovaRenderStart", "NovaRenderTick", "NovaLangBind", "nova::halo::",
                       "nova::world::SubmitDraws(", "nova::resources::Mount("):
            require(symbol in text, "absent symbol " + symbol)
        return dict(map=digest(path), archives=sorted(linked))

    native = check_link(build / "native.map", False)
    receipts = {}
    for label, folder in apps.items():
        frozen = inventory(folder)
        publish = work / ("publish-" + label)
        output = run(label, "dotnet", "publish", "Render.csproj", "-c", "Release", "--source", args.feed,
                     "-o", publish, "-m:1", "-warnaserror", cwd=folder)
        require(not re.search(r"warning [A-Z]+[0-9]+", output), "unexpected publish warning")
        signatures = audit(folder)
        write(work / (label + "-dispatch.json"), signatures)
        require(not signatures["missing"] and signatures["buildId"] == producer["buildId"], "wasm dispatch")
        managed = check_link(folder / "render.map", True)
        require(all(digest(folder / name) == pin for name, pin in frozen.items()), "link input drift")
        site = publish / "wwwroot"
        for name in ("native.mjs", "native.wasm"):
            shutil.copyfile(build / name, site / name)
        shutil.copytree(tree, site / "pack")
        require(inventory(site / "pack") == inputs["pack"], "different V05 deployment")
        receipts[label] = dict(game=frozen["Game.cs"], staged=frozen, link=managed, files=inventory(site),
                               dispatch=digest(work / (label + "-dispatch.json")))
    require(inventory(work / "archived-sdk") == inputs["sdk"] and
            inventory(work / "archived-source") == inputs["source"], "frozen input drift")
    require(all(digest(path) == inputs["source"][name] for name, path in originals.items()), "source drift")
    require(all(inventory(directory) == inventory(work / "archived-sdk" / name)
                for name, directory in packages.items()), "upstream SDK drift")
    require(inventory(tree) == inputs["pack"] and all(
            inventory(work / ("publish-" + label) / "wwwroot") == item["files"]
            for label, item in receipts.items()), "deployment changed during build")
    write(work / "built.json", dict(inputs=digest(work / "inputs.json"), buildId=producer["buildId"], apps=receipts,
          webgl=args.webgl, native=native, logs=inventory(logs), commands=digest(work / "commands.jsonl")))
    print("built.json", digest(work / "built.json"))


if __name__ == "__main__":
    main()
