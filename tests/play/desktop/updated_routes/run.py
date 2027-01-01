"""Run one sealed Windows update trial, then repeat the original offline checks."""
import argparse
from hashlib import file_digest, sha256
import json
import os
from pathlib import Path
import subprocess
import sys

DESKTOP = Path(__file__).resolve().parent.parent
ROOT = DESKTOP.parents[2]
sys.path.insert(0, str(DESKTOP.parent / "flow/driver"))
import update

GAMES = {"fall": "Starfall", "port": "Starport"}
ROUTES = {f"{tag}_{kind}": (name, profile) for tag, name in GAMES.items()
          for kind, profile in (("pack", "pack"), ("play", "preview"))}


def require(value, msg):
    if not value:
        raise ValueError(msg)


def digest(path):
    with path.open("rb") as f:
        return file_digest(f, "sha256").hexdigest()


def pinned(path, pin):
    raw = path.read_bytes()
    require(sha256(raw).hexdigest() == pin, f"different input: {path}")
    return update._parse(raw)


def separate(out, matrix, *sources):
    protected = (Path(row[key]) for profiles in matrix.values()
                 for row in profiles.values() for key in ("app", "candidate"))
    require(not any(out.is_relative_to(p.resolve()) for p in (*protected, *sources) if p),
            "separate output required")


def release(path, pin):
    cfg = pinned(path, pin)
    receipt = pinned(Path(cfg["receipt"]), cfg["receiptPin"])
    require(cfg["sealUtc"] == receipt["sealedUtc"] and
            all(cfg[k] == receipt[k] for k in ("trustPin", "sdkPin")), "different seal or SDK")
    matrix = pinned(path.with_name("matrix.json"), cfg["matrixPin"])
    return cfg, receipt, matrix


def validate(cfg, receipt, matrix, game, profile):
    ref, = [e["package"] for e in receipt["entries"]
            if (e["package"]["name"], e["package"]["profile"]) == (game, profile)]
    row = matrix[game][profile]
    client = update.Live(row["app"], row["candidate"], cfg["dotnet"],
                         cfg["issuer"], cfg["trust"], cfg["sdkPin"])
    inputs = client.inputs
    require(all(inputs[k] == ref[k] for k in ("baselinePin", "hostPin", "sdkPin"))
            and inputs["exePin"] == ref["executablePin"]
            and inputs["application"] == game.lower() and inputs["profile"] == profile
            and inputs["trustPin"] == cfg["trustPin"]
            and all(inputs["A"][k] == ref[k] for k in ("version", *update.FILES))
            and inputs["A"]["manifestPin"] == row["aManifestPin"]
            and inputs["B"]["manifestPin"] == row["manifestPin"], "mixed input set")
    return client


def invoke(script, args):
    command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", str(script), *map(str, args)]
    print(subprocess.list2cmdline(command), file=sys.stderr, flush=True)
    result = subprocess.run(command, cwd=ROOT, stdout=subprocess.PIPE)
    lines = result.stdout.splitlines()
    for row in (lines if result.returncode else lines[:-1]):
        print(row.decode("utf8", errors="replace"), file=sys.stderr)
    result.check_returncode()
    response = json.loads(lines[-1])
    require(response["ok"] is True, "child failed")
    return response


def report_pin(value):
    return value.get("pin") or value["sha256"]


def commands(route, out, cfg, matrix):
    game, profile = ROUTES[route]
    row = matrix[game][profile]
    args = ["--app", row["app"], "--candidate", row["candidate"], "--issuer", cfg["issuer"],
            "--dotnet", cfg["dotnet"], "--trust", cfg["trust"], "--sdk-pin", cfg["sdkPin"], "--out", out]
    extra = []
    if route == "port_pack":
        extra = ["--manifest-pin", row["aManifestPin"], "--trust-pin", cfg["trustPin"]]
    return args + extra, extra


def verify_case(route, out, pin, extra, inputs):
    require(pinned(out / "report.json", pin)["inputs"] == inputs, "report from another trial")
    args = ["--out", out, "--verify", pin] if route == "fall_play" else ["--verify", out, "--pin", pin]
    response = invoke(DESKTOP / route / "run.py", args + extra)
    require(report_pin(response) == pin and digest(out / "report.json") == pin, "replay mismatch")
    return response


def run(args):
    out = args.out.resolve()
    if args.action != "verify":
        require(not out.exists() and not out.is_relative_to(ROOT), "choose a fresh external output")
    cfg, receipt, matrix = release(args.public, args.pin)
    separate(out, matrix)
    route = args.route
    game, profile = ROUTES[route]
    client = validate(cfg, receipt, matrix, game, profile)
    if args.action == "prepare":
        out.mkdir(parents=True)
        inputs = client.inputs
        save = out / "local/Nova" / inputs["application"] / profile
        save.mkdir(parents=True)
        result = update.publish(inputs, save, out, client)
        require(result == update.publish(inputs, save, out), "stage receipt mismatch")
        client.check()
        return dict(stage=result["ready"], windows=0)
    launch, extra = commands(route, out, cfg, matrix)
    if args.action == "verify":
        return verify_case(route, out, args.report_pin, extra, client.inputs)
    os.environ.update(NOVA_CAPTURE_FLOATING="1", NOVA_TEST_PLAYER_FOCUS="restore")
    original = invoke(DESKTOP / route / "run.py", launch)
    pin = report_pin(original)
    print("capture", pin, file=sys.stderr, flush=True)
    response = verify_case(route, out, pin, extra, client.inputs)
    require(original == response, "different replay summary")
    client.check()
    return response


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("action", choices=("prepare", "live", "verify"))
    parser.add_argument("route", choices=ROUTES)
    parser.add_argument("--public", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--report-pin")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--exclusive-desktop", action="store_true")
    args = parser.parse_args()
    require(args.exclusive_desktop == (args.action == "live"), "only live requires --exclusive-desktop")
    require(bool(args.report_pin) == (args.action == "verify"), "only verify requires --report-pin")
    result = run(args)
    print(json.dumps(dict(publicPin=args.pin, route=args.route, action=args.action, result=result)))


if __name__ == "__main__":
    main()
