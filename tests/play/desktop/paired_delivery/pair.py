"""Build a *new* pinned recipient from a sealed four-application A and four signed B records."""
from argparse import ArgumentParser, Namespace
from datetime import datetime
from pathlib import Path
import subprocess
import sys
from zipfile import ZipFile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
ROUND = ROOT / "tools/cli/verify/round"
sys.path[:0] = [str(ROUND / "delivery"), str(HERE.parent / "receipt"), str(HERE.parent / "delivery")]
import bundle
import prepare
import recheck
import seal
from seal_archive import canonical, inventory, parse, pin, read, require, sha


def cli(script, *arguments):
    # Keep the checker independent of the caller's Python imports and working directory.
    result = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", script, *arguments],
                            capture_output=True, timeout=240)
    require(result.returncode == 0 and not result.stderr, result.stderr.decode("utf8", "replace"))
    return parse(result.stdout)


def write(path, value):
    raw = canonical(value) + b"\n"
    with path.open("xb") as f:
        f.write(raw)
    return sha(raw)


def matrix(args, receipt):
    expected = {(game, profile) for game in recheck.GAMES for profile in ("preview", "pack")}
    cases = {(game, profile): (Path(issued).resolve(strict=True), pin(update_pin))
             for game, profile, issued, update_pin in args.update}
    require(len(cases) == len(args.update) and cases.keys() == expected, "expected four distinct updates")
    pairs = {name: {} for name in recheck.GAMES}
    for entry in receipt["entries"]:
        package = entry["package"]
        game, profile = package["name"], package["profile"]
        app = args.installs / profile / game
        issued, update_pin = cases[game, profile]
        evidence = issued / "update.json"
        data = parse(read(evidence, update_pin))
        require(evidence.stat().st_mtime > datetime.fromisoformat(receipt["sealedUtc"]).timestamp(),
                "update record predates the seal")
        reply = cli(ROUND / "update.py", "--check", issued, "--pin", update_pin, "--version", "B",
                    "--receipt", args.sealed / "receipt/receipt.json", "--receipt-pin", args.receipt_pin,
                    "--sdk-pin", receipt["sdkPin"], "--app", app, "--project", args.projects / game,
                    "--overlay", args.overlays / game)
        require(reply["ok"] is True and reply["signed"] is True and reply["pin"] == update_pin
                and reply["profile"] == profile and reply["project"] == game.lower()
                and reply["manifestPin"] == data["candidate"]["manifest.json"]
                and package["manifestPin"] == data["originalManifestPin"], "unexpected update identity")
        # Strictly compare every installed file, not just the subset used by update.py.
        identity, files, *_ = seal.package(args.sealed / "packages" / package["archive"]["file"],
                                          package["archive"], game, profile, receipt["sdkPin"], receipt["trustPin"])
        require(identity == package and inventory(app) == files, "installed files differ from sealed archive")
        pairs[game][profile] = dict(app=str(app), candidate=str(issued / "candidate"), updatePin=update_pin,
                                    aManifestPin=package["manifestPin"], manifestPin=reply["manifestPin"],
                                    modulePin=reply["modulePin"], effectiveRevision=data["effectiveRevision"])
    for profiles in pairs.values():
        require(profiles["preview"]["effectiveRevision"] == profiles["pack"]["effectiveRevision"],
                "different B source sets across profiles")
    return pairs


def bind_recipient(source, target):
    # Generate a separate, fixed-pin copy. No trust-on-first-use switch in the delivered recorder.
    prior = b'PIN = "24c14968a2b8a55a85d7fb2e0085394daf816ad85aa7d9b709ea0e4a5d0418f6"'
    binding = f'PIN = "{pin(target)}"'.encode()
    require(binding != prior and source.splitlines().count(prior) == 1 and source.count(prior) == 1,
            "stale recipient template or original release")
    return source.replace(prior, binding).replace(b'"""B02 recipient.', b'"""Paired release recipient.').replace(
        b'"wrong B02 release receipt"', b'"wrong paired release receipt"')


def make_kit(out, target):
    paths = [bundle.PLAY / name for name in bundle.SOURCES]
    paths += [ROOT / "tests/library/platform/mobile_web" / name
              for name in ("check_screenshots.py", "verify_mobile.py")]
    paths += [ROOT / f"games/Starport/Assets/p/{slot:02}.png" for slot in (1, *range(7, 15))]
    paths.append(HERE.parent / "metrics/measure.py")
    files = {p.relative_to(ROOT).as_posix(): bundle.tool_bytes(p) for p in paths}
    recorder = "tests/play/desktop/receipt/receipt.py"
    files[recorder] = bind_recipient(files[recorder], target)
    metrics = "tests/play/desktop/metrics/measure.py"
    files[metrics] = files[metrics].replace(b"a fresh, verified A01/B02 receipt", b"a paired receipt")
    files["README.md"] = bundle.tool_bytes(HERE / "README.md")
    files["GUIDE.md"] = bundle.tool_bytes(ROUND / "delivery/GUIDE.md")
    prepare.archive(out / "kit.zip", files)
    with ZipFile(out / "kit.zip") as archive:
        require(archive.namelist() == sorted(files) and all(archive.read(k) == v for k, v in files.items()),
                "recipient differs from generated sources")
        archive.extractall(out / "kit")
    source = out / "kit" / recorder
    result = cli(source, "verify", "--release", out / "release", "--pins", out / "release.json")
    require(result == dict(release=target, archives=5, windowsLaunched=0), "recipient verification failed")
    return sha(read(out / "kit.zip"))


def build(args):
    seal_raw = seal.saved(args.sealed / "receipt", args.receipt_pin, args.sealed / "packages")
    checked = matrix(args, parse(seal_raw))
    out = prepare.receive.workspace(args.out, fresh=True)
    for source in (args.sealed, args.projects, args.overlays, args.installs, args.issuer,
                   *(Path(case[2]).resolve(strict=True) for case in args.update)):
        require(not out.is_relative_to(source), "output inside protected input")
    out.mkdir()
    path = out / "matrix.json"
    matrix_pin = write(path, checked)
    for name in ("release", "repeat"):
        record = prepare.prepare(Namespace(sealed=args.sealed, receipt_pin=args.receipt_pin,
                                           issuer=args.issuer, issuer_pin=args.issuer_pin, matrix=path,
                                           matrix_pin=matrix_pin, out=out / name))
        write(out / (name + ".json"), record)
    raw = read(out / "release.json")
    require(raw == read(out / "repeat.json"), "independent builds disagree")
    target = sha(raw)
    report = recheck.recheck(Namespace(release=out / "release", second=out / "repeat", pins=out / "release.json",
                                       pins_pin=target, out=out / "checks", dotnet=args.dotnet))
    require(report["ok"] and report["cases"] == 18 and report["windowsLaunched"] == 0, "handoff incomplete")
    return dict(releasePin=target, kitPin=make_kit(out, target), matrixPin=matrix_pin, checks=report)


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("sealed", "installs", "projects", "overlays", "issuer", "dotnet", "out"):
        parser.add_argument("--" + key, type=Path, required=True)
    for key in ("receipt-pin", "issuer-pin"):
        parser.add_argument("--" + key, required=True)
    parser.add_argument("--update", action="append", nargs=4, required=True,
                        metavar=("GAME", "PROFILE", "DIRECTORY", "UPDATE_PIN"))
    options = parser.parse_args()
    for key in ("sealed", "installs", "projects", "overlays", "issuer", "dotnet"):
        setattr(options, key, getattr(options, key).resolve(strict=True))
    print(canonical(build(options)).decode())
