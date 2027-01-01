"""PLLOOP-04. Compile installed SDK consumers, capture both games and replay without a GPU."""
import argparse
import json
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build
import capture
import evidence
from capture import GAMES, ROOT, compiler, require, save, sha
from evidence import ROUTES


def command(out, dotnet, route, source, target):
    binary = out / "bin"
    program = [binary / (route + ".exe")] if route in ("native", "direct") else [dotnet, binary / "Managed.dll"]
    return [*program, "--mode", route, "--frames", source, "--out", target]


def replay(out, dotnet):
    for game in GAMES:
        folder = out / game
        for route in ROUTES:
            args = command(out, dotnet, route, folder / "input.bin", folder / route)
            compiler._run(out / "work", "replay_failed", *args)
            evidence.route(folder / route, capture.split((folder / "input.bin").read_bytes()), route)
        print(game, sha(folder / "input.bin"), flush=True)


def challenges(out, dotnet):
    work = out / "work"
    for game in GAMES:
        case = out / "challenges" / game
        case.mkdir(parents=True)
        swapped, invalid, _ = evidence.challenge(game, (out / game / "input.bin").read_bytes())
        (case / "invalid.bin").write_bytes(invalid)
        (case / "swapped.bin").write_bytes(swapped)
        for mode in ROUTES:
            target = case / ("rejected-" + mode)
            args = command(out, dotnet, mode, case / "invalid.bin", target)
            result = subprocess.run(args, cwd=work, env=compiler._environment(work, args[0]),
                                    encoding="utf-8", capture_output=True, timeout=60)
            save(case / (mode + ".json"), dict(exit=result.returncode, message=result.stderr.strip()))
            require(result.returncode == 4 and not target.exists(), f"{game}/{mode}: partial publish")
            args = command(out, dotnet, mode, case / "swapped.bin", case / mode)
            compiler._run(work, "swap_failed", *args)
    save(out / "summary.json", evidence.summary(out))


def produce(sdk, typesdk, dotnet, out, vcvars):
    require(not out.is_relative_to(ROOT) and not out.is_relative_to(sdk) and not out.is_relative_to(typesdk),
            "external output directory required")
    out.mkdir(parents=True)
    build.build(sdk, typesdk, out, dotnet, vcvars)
    capture.prepare(sdk, dotnet, out)
    replay(out, dotnet)
    challenges(out, dotnet)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("sdk", "typesdk", "dotnet", "out", "verify"):
        parser.add_argument("--" + flag, type=Path)
    parser.add_argument("--vcvars", default=build.VCVARS, type=Path)
    parser.add_argument("--pin", help="expected SHA-256 of the CPU summary")
    parser.add_argument("--gpu", type=Path, help="read-only inflight output directory")
    parser.add_argument("--gpu-pin", help="expected SHA-256 of the inflight summary")
    args = parser.parse_args()
    options = [args.sdk, args.typesdk, args.dotnet, args.out]
    if args.verify and not any(options):
        path = args.verify / "summary.json"
        pin = sha(path)
        require(not args.pin or args.pin == pin, "wrong CPU summary pin")
        receipt = evidence.summary(args.verify)
        require(evidence.load(path) == receipt and sha(path) == pin, "summary changed")
        result = dict(cpuPin=pin, firstDifference=receipt["firstDifference"], frames=capture.FRAMES,
                      routes=ROUTES, games=list(GAMES))
        if args.gpu or args.gpu_pin:
            require(args.gpu and args.gpu_pin, "supply --gpu and --gpu-pin together")
            script = capture.HERE.parent / "inflight/run.py"
            subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", script,
                            "verify", "--out", args.gpu, "--pin", args.gpu_pin],
                           check=True, stdout=subprocess.PIPE, timeout=120)
            result["pixels"] = evidence.pixels(receipt, evidence.load(args.gpu / "summary.json"))
            require(sha(args.gpu / "summary.json") == args.gpu_pin, "changed GPU summary")
            result["gpuPin"] = args.gpu_pin
        print(json.dumps(result, ensure_ascii=False))
    elif not any((args.verify, args.pin, args.gpu, args.gpu_pin)) and all(options):
        produce(*(p.resolve() for p in options), args.vcvars.resolve())
        print("summary", sha(args.out / "summary.json"))
    else:
        parser.error("pass --sdk --typesdk --dotnet --out, or --verify <output>")


if __name__ == "__main__":
    main()
