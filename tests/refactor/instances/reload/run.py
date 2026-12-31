"""RFSCENE-03. Reload source for a live game and an independent preview."""

import argparse
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess

if __package__:
    from . import build, variants
else:
    import build
    import variants


HERE = Path(__file__).resolve().parent
ROOMS = HERE.parent
ROOT = ROOMS.parents[2]
digest, inventory = build.rooms.digest, build.rooms.inventory


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def inputs():
    files = [HERE / name for name in (*build.SOURCES, "build.py", "variants.py", "run.py")]
    files.extend(ROOMS / name for name in ("build.py", "fixture.py", "Rooms.csproj", "Program.cs",
                                           "Devices.cs", "Bindings.cs", "Failures.cs"))
    files.extend(ROOT / "sdk/scene" / name for name in ("Nova.Scene.props", "Nova.Scene.cs",
                                                         "Nova.Transform.cs", "install.py",
                                                         "assets/Nova.Preview.cs", "assets/install.py",
                                                         "assets/Nova.SceneAssets.props",
                                                         "assets/Nova.SceneAssets.cs"))
    return {p.relative_to(ROOT).as_posix(): digest(p) for p in files}


def write(path, data):
    with path.open("x", encoding="utf-8", newline="\n") as stream:
        print(json.dumps(data, sort_keys=True, indent=2), file=stream)


def play(out, dotnet, game, projects, label, variant):
    temp = out / label
    temp.mkdir()
    env = {k: os.environ[k] for k in ("SYSTEMROOT", "WINDIR", "PROGRAMDATA", "PROGRAMFILES", "SYSTEMDRIVE")}
    env.update(TEMP=str(temp), TMP=str(temp), USERPROFILE=str(temp), DOTNET_CLI_HOME=str(temp),
               PATH=str(Path(env["SYSTEMROOT"]) / "System32"), DOTNET_ROOT=str(dotnet.parent),
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1")
    command = [str(dotnet), str(game), str(projects), variant]
    with (temp / "stdout.log").open("xb") as stdout, (temp / "stderr.log").open("xb") as stderr:
        result = subprocess.run(command, cwd=game.parent, env=env, stdout=stdout, stderr=stderr,
                                timeout=60, check=False)
    output = (temp / "stdout.log").read_text("utf-8").splitlines()
    error = (temp / "stderr.log").read_text("utf-8", errors="replace")
    record = {"command": command, "exit": result.returncode, "output": output, "error": error}
    write(temp / "run.json", record)
    if label == "invalid":
        require(result.returncode == 1 and "field_out_of_range" in error and "gate.json" in error,
                f"expected rejected reload of invalid gate data, see {temp}")
    else:
        live, preview = ("2.5", "2.5") if variant == "shadow" else ("1", "3")
        require(not result.returncode and not error and output == [
            f"Refresh variant={variant} live={live} preview={preview} local=2 argument=4 source=argument",
            f"Rejected variant={variant} invalid=field_out_of_range changed=source_changed "
            "stale=stale_request async=ok recovered=ok"], f"unexpected preview result, see {temp}")
    print(label, result.returncode, *output, sep="\n")
    return record


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--dotnet", type=Path, required=True, help=".NET 10 SDK host")
    parser.add_argument("--exporter-dotnet", type=Path, default=shutil.which("dotnet"), help=".NET 11 SDK host")
    args = parser.parse_args()
    if not args.exporter_dotnet:
        parser.error("provide the .NET 11 SDK executable with --exporter-dotnet")
    out = args.out.resolve()
    dotnet, exporter = args.dotnet.resolve(strict=True), args.exporter_dotnet.resolve(strict=True)
    if out.exists() or any(out.is_relative_to(p) for p in (ROOT, dotnet.parent, exporter.parent)):
        parser.error("use a fresh directory outside the checkout and both SDKs")
    pins = inputs()
    out.mkdir(parents=True)
    write(out / "inputs.json", pins)
    package = out / "package"
    game, types = build.build(package, dotnet, exporter)
    receipt = digest(package / "build.json")
    files = inventory(game.parent)
    projects = out / "projects"
    for variant in ("normal", "reordered", "shadow"):
        variants.make_project(projects / variant, types, variant=variant)

    # Keep a bad revision next to the legal ones. Reuse the same application
    # and untouched normal project after the failed reload.
    bad = projects / "invalid"
    shutil.copytree(projects / "normal", bad)
    shutil.copyfile(bad / "changes/invalid.json", bad / "changes/new.json")
    sources = inventory(projects)
    runs = {}
    for label in ("normal", "reordered", "shadow", "invalid", "retry"):
        folder = "normal" if label == "retry" else label
        variant = "normal" if label == "invalid" else folder
        runs[label] = play(out, dotnet, game, projects / folder, label, variant)
        require(inventory(projects) == sources and inventory(game.parent) == files,
                f"{label} left source or deployment edits")
    require(inputs() == pins and receipt == digest(package / "build.json"), "inputs changed during run")
    write(out / "summary.json", dict(test="TEST-011-07", step="RFSCENE-03", host=platform.platform(),
                                      python=platform.python_version(), inputs=pins, build=receipt, files=files,
                                      projects=sources, runs=runs))
    print("RFSCENE-03", digest(out / "summary.json"))


if __name__ == "__main__":
    main()
