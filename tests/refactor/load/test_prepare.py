"""Exercise rejected inputs and recovery with the installed SDK and real .NET compiler."""
import json
from pathlib import Path
import shutil

from prepare import SDK_FILES, arguments, digest, isolated, prepare


def verify(out: Path, dotnet: Path, sdk: Path, sdk_pin: str, types: Path):
    out, dotnet, sdk, types = isolated(out, dotnet, sdk, types)
    out.mkdir(parents=True)
    copied = out / "baseline/sdk"
    catalog = out / "baseline/full/types.json"
    catalog.parent.mkdir(parents=True)
    shutil.copyfile(types, catalog)
    shutil.copyfile(types.with_name("Nova.Types.g.cs"), catalog.with_name("Nova.Types.g.cs"))
    for relative in SDK_FILES:
        target = copied / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(sdk / relative, target)
    manifest = copied.parent / "sdk.json"
    shutil.copyfile(sdk.parent / "sdk.json", manifest)

    work = out / "prepared"
    rejected = []

    def expect_error(message):
        try:
            prepare(work, dotnet, copied, sdk_pin, catalog)
        except ValueError as exc:
            if str(exc) != message:
                raise
            rejected.append(message)
        else:
            raise AssertionError(f"accepted invalid input: {message}")

    for path in (manifest, copied / SDK_FILES[0], catalog, catalog.with_name("Nova.Types.g.cs")):
        # A trailing newline keeps the files valid and preserves embedded digest strings.
        original = path.read_bytes()
        path.write_bytes(original + b"\n")
        expect_error("wrong SDK manifest" if path == manifest else f"unexpected input: {path.name}")
        if work.exists():
            raise AssertionError("created build output before checking inputs")
        path.write_bytes(original)

    # Ambient project settings outside this build must not change its outputs.
    (out / "Directory.Build.props").write_text(
        "<Project><PropertyGroup><AssemblyName>Unrelated</AssemblyName></PropertyGroup></Project>", "utf-8")
    dll = prepare(work, dotnet, copied, sdk_pin, catalog)
    report = json.loads((work / "prepare.json").read_bytes())
    if dll != work / "host/Host.dll" or report["sdk"] != sdk_pin or report["types"] != digest(types):
        raise AssertionError("wrong host or baseline")
    expect_error("expected a new isolated output directory")
    runtime = out / "runtime"
    shutil.copytree(dll.parent, runtime)
    files = {p.name: digest(p) for p in runtime.iterdir()}
    if files.keys() != {"Host.dll", "Host.deps.json", "Host.runtimeconfig.json"} or files != report["files"]:
        raise AssertionError("changed or unexpected deployment files")
    result = dict(rejected=rejected, prepared=digest(work / "prepare.json"), deployed=files)
    (out / "result.json").write_text(json.dumps(result, indent=2, sort_keys=True) + "\n", "utf-8")
    print(json.dumps(result))


if __name__ == "__main__":
    verify(**vars(arguments(__doc__)))
