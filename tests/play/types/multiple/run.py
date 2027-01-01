"""PLTYPE-03. Check direct class opt-in before publishing any project assembly."""
import argparse
from contextlib import redirect_stdout
from hashlib import sha256
from io import StringIO
import json
from pathlib import Path
import shutil
import sys
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[4]
PROJECTS = ROOT / "games/authoring"
OPTION = "-scene-multiplicity:"


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def snapshot(root):
    return {f.relative_to(root).as_posix(): sha256(f.read_bytes()).hexdigest()
            for f in sorted(root.rglob("*")) if f.is_file()}


def save(path, obj):
    path.write_bytes((json.dumps(obj, ensure_ascii=False, indent=2) + "\n").encode())


def example(project, game, case):
    shutil.copytree(PROJECTS / game, project)
    file = "Assets/ship.json" if game == "Starfall" else "Assets/launch.json"
    asset = project / file
    data = json.loads(asset.read_bytes())
    node = data["children"][0]
    first = node["components"][0]
    second = dict(first, localId="12")
    if case == "nodes":
        node["children"] = [dict(localId="13", components=[second])]
    else:
        node["components"].append(second)
    source = project / "Types" / (first["type"] + ".cs")
    original = source.read_bytes().decode("utf-8")
    if case == "direct":
        original = original.replace("[DeclaredType(", "[AllowMultiple]\n[DeclaredType(")
    elif case == "alias":
        original = ("using Repeat = global::Nova.Gameplay.AllowMultipleAttribute;\n"
                    + original.replace("[DeclaredType(", "[Repeat]\n[DeclaredType("))
    elif case == "inherited":
        original = original.replace(": Behaviour", ": Shared")
        original += "\n[AllowMultiple] public abstract class Shared : Behaviour {}\n"
    elif case == "lookalike":
        original = original.replace("[DeclaredType(", "[AllowMultiple]\n[DeclaredType(")
        original += "\npublic sealed class AllowMultipleAttribute : System.Attribute {}\n"
    elif case == "namespaces":
        second["type"] = "OtherThruster"
        (project / "Types/Other.cs").write_text("""
using Nova.Declarations;
namespace Other;
[DeclaredType("e888000000000001", "OtherThruster", "Other")]
public sealed class Thruster : Nova.Gameplay.Behaviour
{
    [DeclaredField(1, "speed", "px/s", "create", "read", "prefab")]
    public float Speed { get; set; }
}
""", encoding="utf-8")
    if case in ("direct", "alias", "inherited", "lookalike"):
        source.write_bytes(original.encode())
    ledger = project / "assets.ids.json"
    history = json.loads(ledger.read_bytes())
    for local in (("13", "12") if case == "nodes" else ("12",)):
        history["events"].append(dict(addLocal=data["guid"], localId=local))
    save(asset, data)
    save(ledger, history)
    return file, asset.read_bytes().rindex(json.dumps(second["type"]).encode())


def standalone(compile_tool, work, exe, args, expected):
    """Reuse the built exporter, never recompile to check the historical command."""
    reader, option, *inputs = args
    require(option.startswith(OPTION), args)
    before = snapshot(work)
    raw = compile_tool(work, "ordinary", exe, reader, *inputs)
    require(raw == expected and snapshot(work) == before, "Optional output changed the historical command")
    plain = work / "Plain.cs"
    plain.write_text("""
using Nova.Declarations;
[DeclaredType("e888000000000002", "Plain", "Example")]
public sealed class Plain
{
    [DeclaredField(1, "count", "items", "create", "read")]
    public int Count;
}
""", encoding="utf-8")
    ordinary = json.loads(compile_tool(work, "ordinary", exe, reader, plain))
    require(ordinary["types"][0]["managedType"] == "Plain", ordinary)
    return sha256(raw.encode()).hexdigest()


def run(sdk, sdk_pin, dotnet, out, baseline=None, extractor=None):
    sdk, dotnet, out = sdk.resolve(strict=True), dotnet.resolve(strict=True), out.resolve()
    roots = [ROOT, sdk, dotnet.parent]
    if baseline:
        roots.append(baseline.resolve(strict=True))
    require(not any(out.is_relative_to(p) for p in roots), "Choose an isolated output")
    before = snapshot(sdk)
    require(before.get("project-sdk.json") == sdk_pin, "Installation pin mismatch")
    sys.path[:0] = [str(sdk / "tools/binding_generator"), str(sdk / "tools/asset_baker")]
    import project_build
    import project_types
    require(project_types.ROOT == project_build.ROOT == sdk, "Expected installed tools")
    out.mkdir(parents=True)
    runner = project_build._run
    records = []

    def check(game, case, profile, accepted, other=None):
        label = f"{game}-{case}-{profile}"
        target = out / label
        source = PROJECTS / game
        if case != "original":
            source = out / ("source-" + label)
            file, offset = example(source, game, case)
        inputs = snapshot(source)
        commands = []
        legacy = []

        def capture(work, code, exe, *args):
            if args[0] != "--version":
                commands.append("build " + Path(args[1]).name if args[0] == "build" else Path(args[0]).name)
            stdout = runner(work, code, exe, *args)
            if code == "declaration_failed" and ((case == "original" and profile == "pack") or other):
                legacy.append(standalone(runner, work, exe, args, stdout))
            return stdout

        args = ["--project", source, "--sdk", sdk, "--sdk-pin", sdk_pin, "--dotnet", dotnet,
                "--out", target, "--profile", profile]
        if other:
            args.extend(("--extractor", other.resolve(strict=True)))
        output = StringIO()
        with patch.object(project_build, "_run", capture), redirect_stdout(output):
            status = project_types.main(list(map(str, args)))
        result = json.loads(output.getvalue())
        record = dict(name=label, exit=status, command=list(map(str, args)), result=result,
                      phases=commands, standaloneDigest=legacy)
        records.append(record)
        save(out / "cases.json", records)
        require(result["ok"] is accepted and status == (0 if accepted else 2), result)
        require(target.exists() == accepted and snapshot(source) == inputs, "Invalid publication or mutated inputs")
        expected = ["build ExportDeclarations.csproj", "ExportDeclarations.dll"]
        if accepted:
            expected.append("build Check.csproj")
        require(commands == expected, commands)
        if not accepted:
            error = result["error"]
            require(error["code"] == "duplicate_component_type" and error["file"] == file
                    and error["path"] == "/children/0/components/1/type" and error["offset"] == offset, error)
            return
        require(dict(ok=True, **project_types.verify(target, result["pin"])) == result, "Verification mismatch")
        files = snapshot(target)
        require(not any("scene-multiplicity" in k for k in files), "Build-only rules escaped")
        if case == "original" and baseline:
            reference = snapshot(baseline / (profile + "-" + game))
            require(files.keys() == reference.keys() and
                    all(files[k] == reference[k] for k in files if k != "build.json"), "Unexpected code/data change")

    for game in ("Starfall", "Starport"):
        check(game, "duplicate", "pack", False)
        check(game, "original", "pack", True)
        check(game, "original", "preview", True)
    check("Starfall", "inherited", "preview", False)
    check("Starfall", "lookalike", "pack", False)
    check("Starfall", "direct", "pack", True)
    check("Starport", "alias", "preview", True, extractor)
    check("Starfall", "nodes", "pack", True)
    check("Starfall", "namespaces", "pack", True)
    require(snapshot(sdk) == before, "Installation changed")
    return dict(sdkPin=sdk_pin, passed=len(records), rejected=sum(r["exit"] == 2 for r in records))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("sdk", "dotnet", "out", "extractor", "baseline"):
        parser.add_argument("--" + key, type=Path, required=key not in ("extractor", "baseline"))
    parser.add_argument("--sdk-pin", required=True)
    print(json.dumps(run(**vars(parser.parse_args())), indent=2))
