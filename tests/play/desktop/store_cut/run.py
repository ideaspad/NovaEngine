"""Check a process kill on both sides of each atomic business journal replacement."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import capture
from audit import evidence, observations
from capture import CUTS, ROOT, UPDATE, application, archive, read, require


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("public", "build-root"):
        parser.add_argument("--" + name, type=Path, required=True, action=application.Once)
    parser.add_argument("--pin", required=True, action=application.Once)
    parser.add_argument("--dotnet", type=Path, action=application.Once)
    parser.add_argument("--result-pin", action=application.Once)
    operation = parser.add_mutually_exclusive_group(required=True)
    operation.add_argument("--out", type=Path, action=application.Once)
    operation.add_argument("--check", type=Path, action=application.Once)
    args = parser.parse_args(argv)
    if bool(args.dotnet) != bool(args.out) or bool(args.result_pin) != bool(args.check):
        parser.error("use --out with --dotnet or --check with --result-pin")
    api = UPDATE["build_game"]
    public = api.plain_path(args.public)
    builds = api.plain_path(args.build_root)
    inputs = capture.pairs(public, args.pin, builds)
    if args.check:
        out = api.plain_path(args.check)
        raw = read(out / "result.json", args.result_pin)
    else:
        exe = api.plain_path(args.dotnet)
        protected = [ROOT, builds, public.parent, exe.parent]
        for app, candidate, _, _ in inputs.values():
            protected.extend((app, candidate))
        out = application.fresh(api, args.out, *protected)
        out.mkdir(parents=True)
        command, env = capture.build(out, exe)
        for label, pair in inputs.items():
            for cut in CUTS:
                folder = out / label / cut
                capture.run_case(pair, cut, folder, command, env)
                observations(folder, cut, pair[3])
        require(capture.pairs(public, args.pin, builds) == inputs, "changed sealed inputs")
    report = evidence(out, inputs, args.pin)
    data = archive.canonical(report) + b"\n"
    if args.check:
        require(raw == data, "changed store evidence")
    else:
        with (out / "result.json").open("xb") as stream:
            stream.write(data)
    return dict(ok=True, scope=report["scope"], operation="check" if args.check else "run",
                cuts=len(inputs) * len(CUTS), coldReads=2 * len(inputs) * len(CUTS), pin=archive.sha(data))


if __name__ == "__main__":
    try:
        print(json.dumps(main(sys.argv[1:])))
    except (KeyError, OSError, RuntimeError, TypeError, IndexError, ValueError, AttributeError,
            subprocess.SubprocessError) as error:
        print(json.dumps(dict(ok=False, error=str(error))), file=sys.stderr)
        sys.exit(2)
