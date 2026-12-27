"""Run an unchanged .NET browser-wasm publication under Node without a server or GPU."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def inventory(path):
    return {p.relative_to(path).as_posix(): digest(p) for p in sorted(path.rglob("*")) if p.is_file()}


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def require(ok, reason):
    if not ok:
        raise RuntimeError(reason)


def expected_lines(source):
    rows = source.read_text(encoding="utf-8").splitlines()
    injected = [i for i, row in enumerate(rows, 1) if "if (inject) throw" in row]
    vector = [i for i, row in enumerate(rows, 1) if "Check(status == words[10]" in row]
    require(len(injected) == 2 and len(vector) == 1, "unexpected Game.cs diagnostics")
    return injected + vector


def validate(text, build, expected=None):
    rows = iter(line.strip() for line in text.splitlines() if line.strip())

    def take(wanted):
        got = next(rows, None)
        require(got == wanted, f"expected {wanted}, got {got}")

    take("BROWSER rejected=202 recovered=202")
    take(f"BROWSER abi=202 build={build}")
    scenarios = ((0, 0), (1, 4), (0, 0), (2, 12), (0, 0), (3, 14), (0, 0), (4, 14), (0, 0))
    generation, runtime, locations = 0, None, []
    for mode, status in scenarios:
        version = next(rows, "")
        if not runtime:
            require(re.fullmatch(r"GAME runtime=10\.0\.\d+ arch=Wasm", version), "unexpected managed runtime")
            runtime = version
        require(runtime == version, "runtime changed")
        if mode != 1:
            generation += 1
            entered = int(mode != 2)
            if mode == 0:
                take("GAME frame=1 vectors=22 utf8=9 opacity=0.25")
            else:
                phase = "start" if mode == 2 else "frame"
                reason = "vector-22" if mode == 4 else "injected"
                detail = (f"GAME exception={phase} type=InvalidOperationException context={reason} build={build} "
                          f"id=1 generation={generation} registration={generation} frameId={entered} line=")
                match = re.fullmatch(re.escape(detail) + r"([0-9]+)", next(rows, ""))
                require(match, f"wrong failure identity for mode {mode}")
                locations.append(int(match[1]))
            take(f"GAME delivered={entered} settled=1 cancelled={1-entered}")
            take("GAME stop=1")
            take(f"WEB slot=1 generation={generation} status={status} frames={entered} closed=1")
        take(f"RESULT mode={mode} code={status}")
    take("NovaWebPreflight OK")
    require(next(rows, None) is None, "trailing output")
    if expected is not None:
        require(locations == expected, f"source lines {locations} differ from {expected}")
    return dict(modes=len(scenarios), success=5, failure=4, generations=generation,
                rejectedWords=202, diagnosticLines=locations, runtime=runtime)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("app", "node", "out"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--pin", required=True, help="Expected SHA256 of published.json")
    args = parser.parse_args()
    folder, node, work = args.app.resolve(), args.node.resolve(), args.out.resolve()
    require(not work.is_relative_to(folder), "use a new --out outside the application folder")
    receipt = folder / "published.json"
    require(digest(receipt) == args.pin, "publication receipt mismatch")
    record = read(receipt)
    manifest = folder / "manifest.json"
    require(digest(manifest) == record["manifest"], "manifest mismatch")
    original = folder / "publish/wwwroot"
    files = read(manifest)
    require(inventory(original) == files, "deployment drift")
    native = [value for key, value in files.items() if key.startswith("_framework/dotnet.native.")
              and key.endswith(".wasm")]
    require(native == [record["native"]], "native wasm mismatch")
    game = folder / "consumer/Game.cs"
    require(digest(game) == record["game"], "managed game mismatch")
    lines = expected_lines(game) if record["strict"] else None
    work.mkdir(parents=True)
    site = work / "wwwroot"
    shutil.copytree(original, site)
    (work / "package.json").write_text('{"type":"module"}\n', encoding="utf-8")
    env = dict(os.environ, UV_THREADPOOL_SIZE="1", TEMP=str(work), TMP=str(work), HOME=str(work))
    for key in ("NODE_OPTIONS", "NODE_PATH"):
        env.pop(key, None)
    cmd = [str(node), "--v8-pool-size=1", "main.js"]
    evidence = {"command": cmd, "node": digest(node), "nodeVersion": subprocess.check_output(
        [str(node), "--version"], cwd=work, env=env, text=True).strip(), "receipt": args.pin,
        "deployment": record["manifest"], "native": record["native"], "platform": "Node CPU", "runs": []}
    for index in (1, 2):
        require(inventory(site) == files, "staging mismatch")
        run = subprocess.run(cmd, cwd=site, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=180)
        path = work / f"run-{index}.log"
        path.write_bytes(run.stdout)
        require(run.returncode == 0, f"node exit {run.returncode}, see {path}")
        result = validate(run.stdout.decode("utf-8"), record["buildId"], lines)
        evidence["runs"].append(dict(result, log=digest(path)))
        require(inventory(site) == files == inventory(original), "deployment changed")
    (work / "summary.json").write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(evidence, indent=2))


if __name__ == "__main__":
    main()
