"""Build a relocated Nova::Language SDK from installed Web Runtime and shipping Halo.
Run with --root path/to/NovaEngine --sdk path/to/consumer-sdk plus Emscripten kit paths.
This command does not run a web server, browser, device, or the application.
"""
import argparse
import os
from pathlib import Path
import shutil
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("root", "sdk", "emscripten", "node", "cache", "out"):
        parser.add_argument("--" + option, required=True, type=Path)
    args = parser.parse_args()
    for key, value in vars(args).items():
        setattr(args, key, value.resolve())
    root, sdk, work = args.root, args.sdk, args.out
    if work.is_relative_to(root) or work.is_relative_to(sdk) or work.is_relative_to(args.cache):
        parser.error("use a fresh external --out")
    work.mkdir(parents=True)
    sys.path.insert(0, str(root / "tests/library/resources"))
    from run_web import WasmBuild, inventory, digest, read, write, require

    inputs = read(sdk.with_name(sdk.name + ".json"))
    manifest = {path: checksum for path, checksum in inputs.items() if path.startswith(("runtime/", "shipping/"))}
    prefixes = work / "installed"
    for dependency in ("runtime", "shipping"):
        shutil.copytree(sdk / dependency, prefixes / dependency)
    require(inventory(prefixes) == manifest, "SDK dependency pin mismatch")
    source = work / "source"
    code = {}
    for folder in ("engine/scripting/language", "sdk/csharp"):
        for path in sorted((root / folder).rglob("*")):
            if not path.is_file() or path.suffix not in (".cpp", ".hpp", ".txt", ".in", ".py", ".cs", ".json"):
                continue
            relative = path.relative_to(root)
            target = source / relative
            target.parent.mkdir(exist_ok=True, parents=True)
            shutil.copyfile(path, target)
            code[relative.as_posix()] = digest(path)
    require(inventory(source) == code, "producer changed while staging")
    write(work / "inputs.json", {"scripting": code, "sdk": manifest})
    home = work / "home"
    home.mkdir()
    tools = WasmBuild(args)
    tools.env.update(HOME=str(home), USERPROFILE=str(home), APPDATA=str(home), LOCALAPPDATA=str(home),
                     BINARYEN_CORES="1", EMCC_CORES="1")
    packages = {"NovaRuntime": prefixes / "runtime", "NovaHalo": prefixes / "shipping"}
    built = tools.compile("language", source / "engine/scripting/language", packages,
                          f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}")
    tools.run("install", "cmake", "--install", built, "--prefix", prefixes / "language")
    require(inventory(source) == code, "source drift")
    sdk_files = inventory(prefixes)
    require(all(sdk_files.get(k) == v for k, v in manifest.items()), "dependency drift")
    lang = read(prefixes / "language/share/NovaLanguage/manifest.json")
    require(lang["platform"] == "web", "wrong platform")
    prefixes.rename(work / "sdk")
    write(work / "sdk.json", sdk_files)
    write(work / "result.json", dict(platform=lang["platform"], buildId=lang["buildId"],
          sdk=digest(work / "sdk.json"), source=digest(work / "inputs.json"),
          logs=inventory(tools.logs), commands=digest(work / "commands.jsonl")))
    print("ok", lang["buildId"])


if __name__ == "__main__":
    main()
