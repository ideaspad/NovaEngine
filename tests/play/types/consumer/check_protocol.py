"""Reproduce SceneClient JSON compatibility with actual project assemblies and a late failing getter."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from probe import _environment
from run import ROOT, digest, require, save, verify
from scene_client import SOURCES, TEMPLATE


# The previous SDK2 authoring CLI used JsonSerializer.Serialize(object).
PREVIOUS = "8c7803d59f356b4d476a9c79d12e42386990e828e6a411f61611183a612fcfa1"
NUMBER = "1.00000011920928955078125"
EXTRA = r'''
    [DeclaredField(2, "rank", "index", "create", "prefab", "read", Default = "0")]
    public int Rank;

    private uint count;
    [DeclaredField(3, "count", "id", "create", "prefab", "read", Default = "0")]
    public uint Count
    {
        get => Rank == 77 ? throw new System.InvalidOperationException("测试 \"late\" <&>\n下一行") : count;
        set => count = value;
    }
'''


def build(dotnet, env, source, profile, type_bin, out):
    out.mkdir(parents=True)
    for name in SOURCES:
        shutil.copyfile(source / name, out / name)
    args = [dotnet, "build", out / "SceneClient.csproj", "-c", "Release", "--disable-build-servers",
            "--artifacts-path", out / "artifacts", "--output", out / "app", "-p:UseSharedCompilation=false",
            "-p:TypeBin=" + str(type_bin), "-p:Profile=" + profile]
    run = subprocess.run(args, cwd=out, env=env, capture_output=True, timeout=300)
    (out / "compile.log").write_bytes(run.stdout + run.stderr)
    run.check_returncode()
    return out / "app"


def same_path(dotnet, env, old, current, args, code, work):
    # Keep all absolute paths identical. Missing-file diagnostics contain the application directory.
    app = shutil.copytree(current, work / "app")
    results = []
    for label, client in (("previous", old), ("current", current)):
        shutil.copyfile(client / "SceneClient.dll", app / "SceneClient.dll")
        run = subprocess.run([dotnet, app / "SceneClient.dll", *args], cwd=work, env=env,
                             capture_output=True, timeout=120)
        (work / (label + ".json")).write_bytes(run.stdout)
        (work / (label + ".err")).write_bytes(run.stderr)
        require(run.returncode == code and len(run.stdout.splitlines()) == 1, f"invalid reply: {work}")
        results.append((run.stdout, run.stderr))
    require(results[0] == results[1], f"wire bytes changed: {work}")
    return sha256(results[1][0]).hexdigest()


def replay(args, env, root):
    data = json.loads((root / "report.json").read_bytes())
    require(data["ok"] and data["namespace"] in ("starfall", "starport"), "missing successful consumer run")
    outputs = {}
    for profile in ("preview", "pack"):
        inputs = data["inputs"][profile]
        project = Path(inputs["out"])
        require(verify(project, profile, inputs["pin"])["sdkPin"] == args.sdk_pin, "unexpected SDK")
        manifest = data[profile]["sceneClient"]
        require(manifest["sources"] == {name: digest(TEMPLATE / name) for name in SOURCES}, "old case source")
        work = args.out / data["namespace"] / profile
        old = build(args.dotnet, env, args.previous, profile, project / "bin", work / "previous")
        base = root / profile / "scene-client"
        for case, expected in manifest["results"].items():
            require(Path(case).name == case, "invalid case name")
            command = json.loads((base / "checks" / case / "command.json").read_bytes())
            current = Path(command[1]).resolve(strict=True)
            require(current.is_relative_to(base) and current.name == "SceneClient.dll", "unexpected application")
            outputs[profile + "/" + case] = same_path(args.dotnet, env, old, current.parent, command[2:],
                                                       0 if expected == "ok" else 2, work / case)
    return outputs


def precision(args, env):
    project = shutil.copytree(ROOT / "games/authoring/Starfall", args.out / "输入 样本")
    code = project / "Types/Thruster.cs"
    original = code.read_text(encoding="utf-8")
    code.write_text(original[:original.rindex("}")] + EXTRA + "}\n", encoding="utf-8")
    generated = args.out / "generated"
    command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", args.sdk / "tools/binding_generator/project_types.py",
               "--project", project, "--out", generated, "--profile", "preview", "--dotnet", args.dotnet,
               "--sdk", args.sdk, "--sdk-pin", args.sdk_pin]
    run = subprocess.run(command, cwd=args.out, capture_output=True, env=env, timeout=300)
    (args.out / "generation.log").write_bytes(run.stdout + run.stderr)
    run.check_returncode()
    old = build(args.dotnet, env, args.previous, "preview", generated / "bin", args.out / "old")
    new = build(args.dotnet, env, TEMPLATE, "preview", generated / "bin", args.out / "new")
    target = shutil.copytree(generated / "project", args.out / "活动 副本")
    asset = target / "Assets/ship.json"
    content = json.loads(asset.read_bytes())
    fields = content["children"][0]["components"][0]["fields"]
    outputs = {}
    for name, rank, count in (("minimum", -2147483648, 4294967295), ("maximum", 2147483647, 16777217),
                             ("late-failure", 77, 0)):
        fields.update(speed="FLOAT32", rank=rank, count=count)
        asset.write_bytes(json.dumps(content).replace('"FLOAT32"', NUMBER).encode("utf-8"))
        work = args.out / name
        outputs[name] = same_path(args.dotnet, env, old, new, ["--project", target, "--key", "starfall:hangar"],
                                   2 if rank == 77 else 0, work)
        raw = (work / "current.json").read_bytes()
        result = json.loads(raw)
        if rank == 77:
            require(result["ok"] is False and result["code"] == "InvalidOperationException"
                    and result["message"] == '测试 "late" <&>\n下一行' and "items" not in result,
                    "an incomplete success response escaped")
        else:
            require(result["ok"] and raw.count(NUMBER.encode()) == 2, "raw layer token changed")
            for row in result["items"]:
                expected = {"1": 1.0000001, "2": rank, "3": count}[row["field"]]
                require(row["resolved"] == row["value"] == expected
                        and type(row["value"]) is type(expected), "numeric value or kind changed")
    return outputs


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("dotnet", "previous", "sdk", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--sdk-pin", required=True)
    parser.add_argument("--cases", type=Path, action="append", default=[])
    args = parser.parse_args()
    for key in ("dotnet", "previous", "sdk", "out"):
        setattr(args, key, getattr(args, key).resolve())
    require(digest(args.previous / "Program.cs") == PREVIOUS, "unexpected previous CLI")
    for name in ("ProjectScene.cs", "SceneClient.csproj"):
        require(digest(args.previous / name) == digest(TEMPLATE / name), "unrelated template change")
    roots = [p.resolve(strict=True) for p in args.cases]
    require(not any(args.out.is_relative_to(p) for p in (ROOT, args.previous, args.sdk, args.dotnet.parent, *roots)),
            "output overlaps an input")
    args.out.mkdir(parents=True)
    env = _environment(args.dotnet, args.out)
    evidence = dict(previous=PREVIOUS, current=digest(TEMPLATE / "Program.cs"), sdkPin=args.sdk_pin,
                    extra=precision(args, env), cases=[replay(args, env, p) for p in roots])
    save(args.out / "protocol.json", evidence)
    print(json.dumps(dict(ok=True, extra=len(evidence["extra"]), replayed=sum(map(len, evidence["cases"])))))


if __name__ == "__main__":
    main()
