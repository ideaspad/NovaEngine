"""Run PLTYPE-02/03 source isolation and recovery checks with the installed compiler."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time


ROOT = Path(__file__).resolve().parents[4]
FIXTURE = ROOT / "games/authoring/Starfall"
LIBS = {"Nova.Language", "Nova.Scene", "Game.Types", "Nova.Assets", "Nova.SceneAssets", "Game.Factory"}


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def files(root):
    return {p.relative_to(root).as_posix(): sha256(p.read_bytes()).hexdigest()
            for p in sorted(root.rglob("*")) if p.is_file()}


def run(sdk, sdk_pin, dotnet, out, extractor=None):
    sdk, out, dotnet = sdk.resolve(strict=True), out.resolve(), dotnet.resolve(strict=True)
    require(not os.path.lexists(out) and not any(out.is_relative_to(root) for root in (ROOT, sdk, dotnet.parent)),
            "Choose a fresh output outside the source tree and SDKs")
    before = files(sdk)
    require(before.get("project-sdk.json") == sdk_pin, "Unexpected installation pin")
    tool = sdk / "tools/binding_generator/project_types.py"
    require(tool.is_file(), "A full project SDK with its own compiler is required")
    out.mkdir(parents=True)
    project = out / "隔离 工程"
    shutil.copytree(FIXTURE, project)
    # A duplicate base name must compile. An unrequested source, inherited property,
    # project initializer and per-configuration declarations must never run here.
    entry = project / "Types/Thruster.cs"
    nested = project / "Types/分组 ; 100% (2)" / entry.name
    nested.parent.mkdir()
    nested.write_text("""#if RELEASE || TRACE || NET10_0 || NOVA_PACK_ONLY
#error Exporter and target saw different declarations
#endif
#pragma warning disable CA2255
internal static class BuildSentinel
{
    [System.Runtime.CompilerServices.ModuleInitializer]
    internal static void Initialize() => throw new System.Exception("project code ran at build time");
}
""", encoding="utf-8")
    (project / "Ignored.cs").write_bytes(b"#error Not a Types input")
    (out / "Directory.Build.targets").write_bytes(
        b'<Project><Target Name="Parent" BeforeTargets="CoreCompile"><Error Text="Parent target"/></Target></Project>')
    source = files(project)
    base = [sys.executable, "-I", "-B", "-S", "-X", "utf8", str(tool)]
    options = ["--sdk", sdk, "--sdk-pin", sdk_pin, "--dotnet", dotnet]
    records = []

    def invoke(*args, expected=None, during=None):
        command = base + list(map(str, args))
        with subprocess.Popen(command, cwd=out, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as process:
            try:
                if during:
                    deadline = time.monotonic() + 240
                    while not next(out.glob("*/candidate/generated/ProjectFactory.g.cs"), None):
                        require(process.poll() is None and time.monotonic() < deadline, "Build did not reach compile")
                        time.sleep(.025)
                    during()
                stdout, stderr = process.communicate(timeout=300)
            finally:
                if process.poll() is None:
                    process.kill()
                    process.communicate()
        record = dict(command=command, exit=process.returncode, stdout=stdout.decode("utf-8", "replace"),
                      stderr=stderr.decode("utf-8", "replace"))
        records.append(record)
        with (out / "commands.jsonl").open("a", encoding="utf-8") as log:
            log.write(json.dumps(record, ensure_ascii=False) + "\n")
        result = json.loads(stdout)
        require(not stderr and process.returncode == (2 if expected else 0), record)
        require(result["ok"] is (not expected) and result.get("error", {}).get("code") == expected, result)
        return result

    def compile_project(name, profile="preview", extra=(), source_root=project, **kwargs):
        target = out / name
        result = invoke("--project", source_root, *options, "--out", target, "--profile", profile, *extra, **kwargs)
        require(result["ok"] == target.exists(), "Failed candidate was published")
        if result["ok"]:
            require(result["sdkPin"] == sdk_pin and result["profile"] == profile, result)
            require(files(target / "bin").keys() == {name + ".dll" for name in LIBS}, "Unexpected runtime files")
            require(invoke("--verify", target, "--pin", result["pin"]) == result, "Verify changed build identity")
        return result

    preview = compile_project("preview")
    stable = files(out / "preview")
    original = entry.read_bytes()
    try:
        compile_project("raced", during=lambda: entry.write_bytes(original + b"\n"), expected="source_changed")
    finally:
        entry.write_bytes(original)
    require(files(out / "preview") == stable, "Source change damaged the previous build")
    invoke("--verify", out / "preview", "--pin", preview["pin"])
    restored = compile_project("restored")
    require(restored["pin"] == preview["pin"] and files(out / "restored") == stable, "Recovery not reproducible")
    pack = compile_project("pack", "pack")
    changed = {k for k, v in files(out / "pack").items() if stable.get(k) != v}
    require(changed == {"bin/Nova.Assets.dll", "bin/Nova.SceneAssets.dll", "build.json"}, changed)
    require(preview["digest"] == pack["digest"], "Profile changed the public declaration catalog")
    result = dict(sdkPin=sdk_pin, preview=preview, pack=pack, restored=restored, changed=sorted(changed))
    # A previous generated project is a valid authoring input, including its ID history.
    history = out / "历史 工程"
    shutil.copytree(out / "preview/project", history)
    old = history / "Types/Thruster.cs"
    edited = original.replace(b"DeclaredField(1,", b"DeclaredField(2,")
    require(edited != original, "No field to renumber")
    old.write_bytes(edited)
    conflict = compile_project("renumber", source_root=history, expected="catalog_failed")
    require("reassigned from field 1 to 2" in conflict["error"]["reason"], conflict)
    old.write_bytes(original)
    types = history / "types.json"
    raw = types.read_bytes()
    types.write_bytes(raw + b" ")
    compile_project("stale", source_root=history, expected="catalog_digest_mismatch")
    types.write_bytes(raw)
    result["history"] = compile_project("history", source_root=history)
    require(files(out / "history/bin") == files(out / "preview/bin"), "History changed the recovered binaries")
    if extractor:
        other = compile_project("other", extra=("--extractor", extractor.resolve(strict=True)))
        require(other["extractor"].startswith("11."), "Expected a separate .NET 11 extractor")
        delta = {k for k, v in files(out / "other").items() if stable.get(k) != v}
        require(delta == {"build.json"}, delta)
        result["other"] = other
    require(files(project) == source and files(sdk) == before, "Installation or original sources changed")
    result.update(commands=len(records), source=source)
    (out / "result.json").write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("sdk", "dotnet", "out", "extractor"):
        parser.add_argument("--" + key, type=Path, required=key != "extractor")
    parser.add_argument("--sdk-pin", required=True)
    print(json.dumps(run(**vars(parser.parse_args())), indent=2))
