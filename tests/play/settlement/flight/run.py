"""PLSTATE-01. Drive the original simulation and a local fictional account. No window or network."""

import argparse
from pathlib import Path
import runpy
import sys

HERE = Path(__file__).resolve().parent
PLAY = HERE.parents[1]
sys.path.insert(0, str(PLAY / "loop/flight"))
from run import GAME, ORACLE, PROBE, ROOT, command, digest, load, require, save


def verify_accounts(out, report):
    """After process exit, compare the actual ledger rows with the recorded battles."""
    accounts = {}
    for key in {row["profile"] for row in report["cases"]}:
        rows = [row for row in report["cases"] if row["profile"] == key]
        path = out / "accounts" / key / "ledger/ledger.json"
        book = load(path)
        require((book["app"], book["player"], book["activity"]) ==
                ("Starfall", rows[0]["player"], rows[0]["activity"]), f"{key} qualification mismatch")
        expected = [dict(requestId=row["request"], won=row["battle"]["won"], crystals=row["battle"]["gems"],
                         minimum=row["minimum"], state=row["response"]["state"]) for row in rows if row["request"]]
        if key == "lost-receipt":
            lost = report["lost"]
            expected.insert(0, dict(requestId=lost["offline"]["requestId"], won=lost["battle"]["won"],
                                    crystals=lost["battle"]["gems"], minimum=8, state="claimed"))
        balance = sum(ticket["state"] == "claimed" for ticket in expected)
        require(book["data"] == dict(balance=balance, requests=expected) and balance <= 1, f"{key} ledger mismatch")
        accounts[key] = dict(balance=balance, requests=len(expected), sha256=digest(path))
    save(out / "accounts.json", dict(sorted(accounts.items())))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("host", "dotnet", "out"):
        parser.add_argument("--" + name, type=lambda value: Path(value).resolve(), required=True)
    opts = parser.parse_args()
    out = opts.out
    require(all(not out.is_relative_to(p) for p in (ROOT, opts.host, opts.dotnet.parent)),
            "use a fresh external directory")
    out.mkdir(parents=True)
    (out / "offline").mkdir()
    code = [HERE / name for name in ("Flight.csproj", "Flight.cs", "Program.cs", "run.py")]
    code += [PLAY / "loop/flight/run.py", ORACLE, PROBE, GAME / "Scripts/Simulation.cs",
             PLAY / "view/feedback/BadgeFeedback.cs", HERE.parent / "starfall/StarfallClaims.cs"]
    pins = {path.relative_to(ROOT).as_posix(): digest(path) for path in code}
    client = opts.host / "Starfall/preview/Flight"
    receipt = load(opts.host / "build.json")
    files = receipt["games"]["Starfall"]["jobs"]["preview/Flight"]["files"]
    libs = {name: files[name] for name in ("Game.Types.dll", "Nova.Scene.dll", "Nova.Language.dll",
                                         "Nova.Assets.dll", "Nova.Effects.dll", "NovaEffects.dll")}
    require(all(digest(client / key) == pin for key, pin in libs.items()), "mixed feedback SDK")
    oracle = runpy.run_path(str(ORACLE))
    save(out / "routes.json", {key: oracle["plan"](key)
                               for key in (*oracle["BOUNDARIES"], "RLRLRLRL", "midpoint")})
    env = runpy.run_path(str(PROBE))["_environment"](opts.dotnet, out)
    version = command([opts.dotnet, "--version"], out, env, "version")
    require(version.startswith("10."), "expected .NET 10")
    save(out / "inputs.json", dict(argv=sys.orig_argv, version=version, code=pins, libraries=libs,
                                  runtimePin=receipt["runtimePin"], oracle=digest(out / "routes.json")))
    command([opts.dotnet, "build", HERE / "Flight.csproj", "-c", "Release", "-m:1", "--disable-build-servers",
             "--source", out / "offline", "--artifacts-path", out / "build", "--output", out / "app",
             "-p:UseSharedCompilation=false", "-p:NuGetAudit=false", "-p:ImportDirectoryBuildProps=false",
             "-p:ImportDirectoryBuildTargets=false", f"-p:Client={client}"],
            out, env, "compile")
    require(all(digest(out / "app" / key) == pin for key, pin in libs.items()), "assembly mismatch")
    command([opts.dotnet, out / "app/Flight.dll", out / "routes.json"], out, env, "execute")
    result = load(out / "report.json")
    require(result["ok"] and len(result["cases"]) == 21, "incomplete settlement test")
    verify_accounts(out, result)
    require(all(digest(ROOT / key) == pin for key, pin in pins.items()), "input changed")
    print("PLSTATE-01", len(result["cases"]), digest(out / "report.json"))


if __name__ == "__main__":
    main()
