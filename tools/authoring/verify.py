"""Exercise the reviewed RFC-0022 example. All outputs go in a fresh external directory."""

import argparse
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys

SOURCE = Path(__file__).resolve().parent
ROOT = SOURCE.parents[1]
TESTS = ROOT / "tests/authoring/agent"


def require(ok, reason):
    if not ok:
        raise RuntimeError(reason)


def run(work):
    require(not work.is_relative_to(ROOT), "choose a new work directory outside this repository")
    work.mkdir(parents=True, exist_ok=False)
    project = work / "compiler"
    project.mkdir()
    temp = work / "tmp"
    temp.mkdir()
    env = dict(os.environ, TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp), PYTHONDONTWRITEBYTECODE="1",
               PYTHONUTF8="1", npm_config_update_notifier="false", DOTNET_CLI_HOME=str(work / "dotnet"),
               DOTNET_NOLOGO="1", DOTNET_CLI_TELEMETRY_OPTOUT="1")
    cache = os.environ.get("npm_config_cache", str(work / "npm-cache"))
    for file in ["package.json", "package-lock.json", "compile.mjs", "test.mjs", "example.tsx",
                 "nova/index.ts", "nova/jsx-dev-runtime.ts"]:
        (project / file).parent.mkdir(exist_ok=True)
        shutil.copyfile(SOURCE / file, project / file)

    def execute(*args):
        proc = subprocess.run(args, env=env, cwd=project, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, encoding="utf-8", errors="replace", timeout=180)
        with (work / "verify.log").open("a", encoding="utf-8") as log:
            log.write("\n$ " + " ".join(map(str, args)) + "\n" + proc.stdout)
        require(proc.returncode == 0, proc.stdout[-1600:])
        return proc.stdout.strip()

    def result(*args):
        return json.loads(execute(*args).splitlines()[-1])

    npm = shutil.which("npm.cmd" if os.name == "nt" else "npm")
    require(npm, "npm is required")
    versions = dict(os=platform.system(), python=platform.python_version(), node=execute("node", "-v"),
                    npm=execute(npm, "-v"), dotnet=execute("dotnet", "--version"))
    execute(npm, "ci", "--cache", cache, "--include=dev", "--ignore-scripts", "--no-fund", "--no-audit", "--prefer-offline",
            "--fetch-timeout=20000", "--fetch-retries=2")
    execute("node", "--test", "test.mjs")

    def compile_ts(entry, name):
        return result("node", "compile.mjs", "--trusted", entry, work / name)["files"]

    def check(name, edges, image, count, x=20, width=80):
        args = [work / name, work / "consumers"]
        cooked = result(sys.executable, "-B", TESTS / "test_v05.py", *args)
        managed = result(sys.executable, "-B", TESTS / "test_managed.py", *args)
        require(cooked["ok"] and cooked["edges"] == edges and cooked["rejected"] == "missing_slice"
                and cooked["recovered"] and cooked["placementImageLocalId"] == image, str(cooked))
        require(managed == dict(scope="host-memory", x=x, y=10, width=width, height=32, count=count,
                                lifetimeMs=500, disabledClicks=0, clicks=1, redrawStable=True, remaining=0),
                str(managed))
        return dict(baker=cooked, sdk=managed)

    source = project / "example.tsx"
    original = compile_ts(source, "base")
    require(original == compile_ts(source, "repeat"), "cold builds differ")
    baseline = check("base", 4, "8", 12)

    def uses(record, slice_id):
        return [ref for ref in record["baker"]["references"]
                if ref["target"] == "c300000000000012" and ref["slice"] == slice_id]

    references = uses(baseline, "8")
    require(len(references) == 1 and references[0]["field"] == "1", "missing or ambiguous image reference")
    identity = references[0]["site"]
    site = result("node", "compile.mjs", "--locate", source, work / "base", identity)
    require(site["kind"] == "Instance" and site["identitiesAtSite"] == 1, "shared or wrong source")
    tag = result("node", "compile.mjs", "--describe", site["kind"])
    require(any(f["name"] == "image" and f["optional"] for f in tag["fields"]), "image is required")
    edit = result("node", "compile.mjs", "--propose-drop-image", source, work / "base", identity)
    require(edit["before"] == {"key": "gear/blade", "localId": "8"}, "the site has a different binding")
    candidate = work / "example.tsx"
    candidate.write_bytes(edit.pop("candidate").encode("utf-8"))
    changed = compile_ts(candidate, "right")
    verified = result("node", "compile.mjs", "--check-drop-image", source, work / "base",
                      edit["identity"], work / "right")
    require(verified["status"] == "verified_data_diff", "unexpected placement edit")
    require({name for name in changed if original[name] != changed[name]} == {"main.json", "origins.json"},
            "placement change escaped its scope")
    right = check("right", 3, None, 12)
    require(not uses(right, "8") and uses(right, "7") == uses(baseline, "7"), "wrong cooked reference removed")
    require(right["baker"]["contentRevision"] != baseline["baker"]["contentRevision"], "stale pack")

    def variant(name, old, new, **options):
        folder = work / (name + "-source")
        folder.mkdir()
        entry = folder / source.name
        entry.write_bytes(source.read_bytes().replace(old, new))
        files = compile_ts(entry, name)
        require({key for key in files if original[key] != files[key]} == {"reward.json", "origins.json"},
                name + " change escaped its scope")
        value = check(name, 4, "8", **options)
        require(value["baker"] == baseline["baker"], "the separate SDK input changed the pack")
        return value

    stars = variant("effect", b"starsPerRay = 3", b"starsPerRay = 2", count=8)
    button = variant("button", b"x={20} y={10} width={80}", b"x={140} y={10} width={96}",
                     count=12, x=140, width=96)
    return dict(versions=versions, identicalColdBuilds=True, files=original, base=baseline, site=site, tag=tag, proposal=edit,
                verified=verified, right=right, effect=stars, button=button)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("work", type=Path)
    work = parser.parse_args().work.resolve()
    report = run(work)
    (work / "result.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report))
