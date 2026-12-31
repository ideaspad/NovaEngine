"""Rebuild only the managed game. Confirm an edited behavior and reject a mismatched SDK."""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys

from exercise import APP_FILES, digest, read, records, require, validate


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path, help="absolute VS 2022 installation root instead of vswhere")
    args = parser.parse_args()
    repo = args.repo.resolve(strict=True)
    build = args.build.resolve(strict=True)
    work = args.work.resolve()
    sys.path.insert(0, str(repo / "tests/library"))
    from embed.run_isolated import Run, inventory, write_json
    from language.coreclr.run_coreclr import runtime

    require(args.work.is_absolute() and not work.is_relative_to(repo) and not work.is_relative_to(build),
            "fresh external directory required")
    work.mkdir(parents=True, exist_ok=False)
    run = Run(work, vs_root=args.vs_root)
    run.env.update(DOTNET_PROCESSOR_COUNT="2")
    details = runtime(run)
    summary = read(build / "summary.json")
    original = read(build / "artifacts.json")
    require(read(build / "runtime.json") == details and digest(build / "artifacts.json") == summary["artifacts"],
            "build, runtime or SDK changed")
    source_hashes = read(build / "sources.json")
    require(digest(build / "sources.json") == summary["source"], "source inventory changed")
    sdk_hashes = read(build / "inputs.json")
    require(digest(build / "inputs.json") == summary["sdk"], "SDK inventory changed")
    original_sdk = {Path(k).name: v for k, v in sdk_hashes.items() if k.startswith("share/NovaLanguage/")}
    require(inventory(build / "managed/sdk") == original_sdk, "managed SDK drift")
    for name in ("Game.cs", "Desktop.csproj"):
        require(digest(build / "consumer" / name) == source_hashes[name], f"{name} drift")
    host = work / "managed.exe"
    shutil.copyfile(build / "managed/managed.exe", host)
    require(digest(host) == original["managed/managed.exe"], "host changed")
    changed = {}

    def compile_variant(name):
        module = work / name
        project = module / "project"
        sdk = module / "sdk"
        project.mkdir(parents=True)
        shutil.copytree(build / "managed/sdk", sdk)
        for file in ("Desktop.csproj", "Game.cs"):
            shutil.copyfile(build / "consumer" / file, project / file)
        if name == "variant":
            target = project / "Game.cs"
            before, after = b"8 => 0.25f", b"8 => 0.50f"
        else:
            target = sdk / "Nova.Language.g.cs"
            body = target.read_bytes()
            anchor = re.search(rb"return new uint\[\]\s*\{\s*Version,", body)
            require(anchor, "layout anchor missing")
            before = anchor[0]
            after = before.replace(b"Version,", b"Version ^ 1u,")
        source = target.read_bytes()
        require(source.count(before) == 1, "edit site ambiguous")
        previous = digest(target)
        target.write_bytes(source.replace(before, after))
        app = module / "app"
        run(name + "-build", details["dotnet"], "build", project / "Desktop.csproj", "-c", "Release", "-m:1",
            "--configfile", work / "NuGet.Config", "--disable-build-servers", "-p:UseSharedCompilation=false",
            f"-p:NovaSdkDir={sdk}", "-o", app)
        require(digest(app / "Desktop.dll") != original["app/Desktop.dll"], "no assembly difference")
        changed[name] = {"target": target.name, "before": previous, "after": digest(target),
                         "artifacts": {file: digest(app / file) for file in APP_FILES}}
        return app

    variant = compile_variant("variant")
    bad = compile_variant("wrong-layout")
    observations = []

    def launch(name, app):
        argv = [host, details["hostfxr"], app / "Desktop.runtimeconfig.json", app / "Desktop.dll", "Enter"]
        log = work / f"{name}.log"
        trace = work / f"{name}.trace"
        require(digest(host) == original["managed/managed.exe"], "host changed")
        with subprocess.Popen(argv, env={**run.env, "DOTNET_HOST_TRACE": "1", "DOTNET_HOST_TRACEFILE": str(trace)}, cwd=work,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              creationflags=subprocess.CREATE_NO_WINDOW) as proc:
            try:
                output, _ = proc.communicate(timeout=120)
            except subprocess.TimeoutExpired:
                proc.kill()
                output, _ = proc.communicate()
                log.write_bytes(output)
                raise
        log.write_bytes(output)
        rows = records(output)
        observations.append({"name": name, "argv": [str(a) for a in argv], "pid": proc.pid,
                             "exit": proc.returncode, "trace": digest(trace), "log": digest(log),
                             "assembly": digest(app / "Desktop.dll")})
        write_json(work / "observations.json", observations)
        print(name, proc.returncode, flush=True)
        require("coreclr.dll" in trace.read_text("utf-8", errors="replace").lower(), "CoreCLR trace missing")
        if app == bad:
            require(proc.returncode == 3 and len(rows) == 1 and rows[0][0] == "LOAD" and
                    rows[0][1]["status"] == 1 and rows[0][1]["stage"] == 8, f"expected bind rejection: {rows}")
            return None
        require(proc.returncode == 0, f"see {log}")
        return validate(rows, summary["buildId"], True, proc.pid, modified=app == variant)

    original_result = launch("original", build / "app")
    edited = launch("variant", variant)
    differences = [(a, b) for a, b in zip(original_result, edited, strict=True) if a != b]
    require(len(differences) == 2 and all(a["command"] == 8 and a["opacity"] == 25 and
            {**a, "opacity": 50} == b for a, b in differences), f"unexpected changes: {differences}")
    launch("reject-layout", bad)
    require(launch("recovery", build / "app") == original_result, "recovery drift")
    require(all(digest(build / name) == sha for name, sha in original.items()), "original package changed")
    result = work / "summary.json"
    write_json(result, {"build": digest(build / "summary.json"), "test": digest(Path(__file__)),
                        "verifier": digest(Path(__file__).with_name("exercise.py")),
                        "host": digest(host), "changes": changed, "differences": differences,
                        "observations": digest(work / "observations.json")})
    print(digest(result))


if __name__ == "__main__":
    main()
