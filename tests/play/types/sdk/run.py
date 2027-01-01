"""Rebuild and relocate the project SDK, then use only its installed commands."""
import argparse
from hashlib import file_digest
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
BUILDER = ROOT / "tools/binding_generator/project_sdk.py"
PROJECTS = ROOT / "games/authoring"
GENERATOR = "tools/binding_generator/project_types.py"
PYTHON = (sys.executable, "-I", "-B", "-S", "-X", "utf8")


def sha(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def inventory(root):
    return {p.relative_to(root).as_posix(): sha(p) for p in root.rglob("*") if p.is_file()}


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def check_groups(invoke, sdk, pin, dotnet, out, baseline):
    # Keep the declarations unchanged. Load the prefab first, the scene later.
    project, build, package = out / "分组输入", out / "分组构建", out / "分组内容"
    shutil.copytree(PROJECTS / "Starfall", project)
    path = project / "nova.project.json"
    doc = json.loads(path.read_bytes())
    args = (sdk / GENERATOR, "--sdk", sdk, "--sdk-pin", pin, "--dotnet", dotnet,
            "--project", project, "--profile", "pack", "--out", build)
    doc["groups"] = dict(startup=[1.25], onDemand=["starfall:hangar"])
    path.write_text(json.dumps(doc), encoding="utf-8")
    invoke("bad-groups", *args, error="invalid_key")
    error = json.loads((out / "bad-groups.log").read_bytes())["error"]
    require(not build.exists() and error["path"] == path.name and error["field"] == "groups.startup[0]",
            "wrong group diagnostic")
    doc["groups"]["startup"] = ["starfall:ship"]
    path.write_text(json.dumps(doc), encoding="utf-8")
    info = invoke("repair-groups", *args)
    receipt = invoke("deliver-groups", sdk / "tools/binding_generator/project_sdk.py", "--delivery", build,
                     "--pin", info["pin"], "--sdk-pin", pin, "--out", package)
    catalog = json.loads((package / "delivery/catalog.json").read_bytes())
    require(info["digest"] == baseline["digest"] and receipt["startup"] == ["c211000000000002"]
            and receipt["onDemand"] == ["c211000000000001"], "wrong group membership")
    for group in ("startup", "onDemand"):
        require(sha(package / "delivery" / (group + ".pack")) == catalog["packs"][group]["sha256"],
                f"wrong pack hash for {group}")
    return receipt


def run(sdk, dotnet, out):
    sdk, dotnet = sdk.resolve(strict=True), dotnet.resolve(strict=True)
    require(not os.path.lexists(out) and not any(out.resolve().is_relative_to(p) for p in
            (ROOT, sdk, dotnet.parent)), "use a new directory outside the repository and both SDKs")
    out = out.resolve()
    out.mkdir(parents=True)
    before = inventory(sdk)
    # Any unguarded parent MSBuild import, NuGet lookup or SDK selection must fail.
    for name in ("Directory.Build.props", "Directory.Build.targets", "NuGet.Config", "global.json"):
        (out / name).write_bytes(b"invalid parent configuration")

    def invoke(tag, *args, error=None):
        command = [str(x) for x in (*PYTHON, *args)]
        process = subprocess.run(command, cwd=out, capture_output=True, timeout=300)
        log = out / f"{tag}.log"
        log.write_bytes(process.stdout + process.stderr)
        with (out / "commands.jsonl").open("a", encoding="utf-8") as file:
            print(json.dumps(dict(cmd=command, exit=process.returncode, log=log.name, expected=error)), file=file)
        if error is not None:
            require(process.returncode == 2 and error in log.read_text("utf-8"), f"expected {error}, see {log}")
            return
        require(process.returncode == 0, f"command failed, see {log}")
        return json.loads(process.stdout)

    common = (BUILDER, "--sdk", sdk, "--dotnet", dotnet)
    first, second = out / "first", out / "another prefix" / "第二次"
    invoke("wrong-source", *common, "--sdk-pin", "0" * 64, "--out", first, error="pin mismatch")
    require(not first.exists(), "unexpected publication for wrong source pin")
    result = invoke("first", *common, "--sdk-pin", before["sdk.json"], "--out", first)
    other = invoke("second", *common, "--out", second)
    require(result == other and inventory(first) == inventory(second), "rebuild changed project SDK")
    require(result["tools"] and result["sourcePin"] == before["sdk.json"], "incorrect SDK provenance")
    pin = result["installPin"]
    installed = second.rename(out / "搬迁 SDK")
    tool = installed / GENERATOR
    expected = {**result["files"], "project-sdk.json": pin}
    require(inventory(installed) == expected, "relocation changed installed files")

    builds, deliveries = {}, {}
    for name in ("Starfall", "Starport"):
        project = out / f"接收 {name}"
        shutil.copytree(PROJECTS / name, project)
        inputs = inventory(project)
        for profile in ("preview", "pack"):
            tag = f"{name}-{profile}"
            dest = out / tag
            args = (tool, "--sdk", installed, "--sdk-pin", pin, "--dotnet", dotnet,
                    "--project", project, "--profile", profile, "--out", dest)
            if not builds:
                source = installed / "share/NovaAssets/Nova.Assets.props"
                backup = source.rename(out / source.name)
                try:
                    invoke("missing-package", *args, error="invalid_sdk")
                    require(not dest.exists(), "unexpected publication without reader")
                finally:
                    backup.rename(source)
            info = invoke(tag, *args)
            verified = invoke("verify-" + tag, tool, "--verify", dest, "--pin", info["pin"])
            require(info == verified and info["sdkPin"] == pin and info["namespace"] == name.lower()
                    and info["profile"] == profile, f"wrong project or SDK in {tag}")
            for lib in ("Nova.Language.dll", "Nova.Scene.dll"):
                require(sha(dest / "bin" / lib) == expected[lib], f"framework changed in {tag}")
            builds[tag] = info
            package = out / f"交付 {name}"
            delivery = (installed / "tools/binding_generator/project_sdk.py", "--delivery", dest,
                        "--sdk-pin", pin, "--out", package, "--pin")
            if profile == "preview":
                invoke("reject-" + tag, *delivery, info["pin"], error="verified --profile pack")
                require(not package.exists(), "unexpected preview delivery")
                continue
            invoke("wrong-receipt-" + tag, *delivery, "0" * 64, error="receipt_mismatch")
            require(not package.exists(), "unexpected delivery for wrong build pin")
            if name == "Starport":
                mixed = out / "混入另一份工厂"
                shutil.copytree(dest, mixed)
                shutil.copyfile(out / "Starfall-pack/bin/Game.Factory.dll", mixed / "bin/Game.Factory.dll")
                invoke("mixed-factory", delivery[0], "--delivery", mixed, "--pin", info["pin"],
                       "--sdk-pin", pin, "--out", package, error="file_mismatch")
                require(not package.exists(), "unexpected delivery for mixed factory")
            receipt = invoke("deliver-" + tag, *delivery, info["pin"])
            require(receipt == json.loads((package / "receipt.json").read_bytes()), "incorrect receipt")
            files = inventory(package)
            require(set(files) == {"receipt.json", "sources.json", "delivery/catalog.json",
                                   "delivery/startup.pack"}, f"unexpected delivery files: {files.keys()}")
            catalog = json.loads((package / "delivery/catalog.json").read_bytes())
            require(receipt["contentRevision"] == files["delivery/catalog.json"]
                    and receipt["buildId"] == catalog["buildId"] == sha(dest / "bin/Game.Factory.dll")
                    and catalog["declarations"]["sha256"] == info["digest"]
                    and catalog["abi"] == 1 and catalog["target"] == "windows"
                    and catalog["namespace"] == name.lower(), f"delivery mismatch: {tag}")
            deliveries[name] = receipt
        require(inventory(project) == inputs, f"modified input project {name}")
    require(len({v["digest"] for v in builds.values()}) == 2, "expected two independent type catalogs")
    groups = check_groups(invoke, installed, pin, dotnet, out, builds["Starfall-pack"])
    require(inventory(installed) == expected and inventory(sdk) == before, "modified SDK input")
    report = dict(sourcePin=before["sdk.json"], installPin=pin, files=len(expected),
                  builds=builds, deliveries=deliveries, groups=groups)
    (out / "summary.json").write_text(json.dumps(report, sort_keys=True, indent=2) + "\n", encoding="utf-8")
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("sdk", "dotnet", "out"):
        parser.add_argument("--" + key, required=True, type=Path)
    print(json.dumps(run(**vars(parser.parse_args())), sort_keys=True))
