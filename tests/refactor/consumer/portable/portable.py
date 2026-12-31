"""Make the two Windows development kits from a pinned build.json and play/ only."""
import argparse
from hashlib import sha256
import importlib.util
from pathlib import Path
import re
import zipfile


HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("counter_runner", HERE.parent / "run.py")
run = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run)

# Canonical inventories of the approved Windows x64 10.0.16 runtime (including
# both license files) and unedited A. Do not accept extra SDK or user files
# even when someone has recomputed their own build manifest.
RUNTIME = "933674ecffa410897ef92ac13c24e8b5ec622fb8044a9e44a563095b7c0075fb"
PROJECT = "7a15b4cdafca7ec93acbc841efd20bcb108121c01b43428704651e8f43143e08"
FOLDER = "StarlightShop"
MARKER = b'SHOP_OFFLINE=0'
STAMP = (1980, 1, 1, 0, 0, 0)
GAME = "tests/refactor/consumer/game/"
REOPEN = (GAME + "Reopen.cs", GAME + "ReopenExercise.cs")
ASSET_ENTRY = "--exercise-assets".encode("utf-16le")


def guide_name(inputs, counter):
    # This checks distribution metadata only. Reopening the game is exercised
    # separately. Never infer an older build's controls from today's checkout.
    run.require(isinstance(inputs, dict) and GAME + "Program.cs" in inputs, "missing game inputs")
    for name in (GAME + "Program.cs", *REOPEN):
        if name in inputs:
            digest = inputs[name]
            run.require(isinstance(digest, str) and re.fullmatch("[0-9a-f]{64}", digest),
                        f"invalid input digest: {name}")
    reopen = ASSET_ENTRY in counter
    run.require(all((name in inputs) == reopen for name in REOPEN), "inconsistent reopen inputs and Counter.dll")
    return "guide.txt" if reopen else "guide-f5.txt"


def verified_inputs(build, pin):
    doc = run.pinned(build / "build.json", pin)
    run.check_manifest(doc)
    groups = {"app": doc["apps"]["source"], "project": doc["variants"]["normal"], "runtime": doc["runtime"]}
    for folder, reference in (("project", PROJECT), ("runtime", RUNTIME)):
        run.require(sha256(run.encode(groups[folder])).hexdigest() == reference, f"unexpected {folder} inventory")
    files = {f"{folder}/{name}": digest for folder, group in groups.items() for name, digest in group.items()}
    expected = files | {"Play.cmd": sha256(run.LAUNCHER).hexdigest()}
    run.require(run.inventory(build / "play") == expected, "play does not match the approved build")
    counter = (build / "play/app/Counter.dll").read_bytes()
    run.require(sha256(counter).hexdigest() == files["app/Counter.dll"], "changed input: app/Counter.dll")
    return files, guide_name(doc.get("inputs"), counter)


def verified(build, pin):
    return verified_inputs(build, pin)[0]


def text(name, encoding="utf-8"):
    body = (HERE / name).read_text(encoding="utf-8-sig")
    return body.replace("\n", "\r\n").encode(encoding)


def local_files(guide="guide.txt"):
    launcher = text("Play.cmd", "ascii")
    run.require(launcher.count(MARKER) == 1, "missing runtime selection")
    return {"Play.cmd": launcher, "messages.txt": text("messages.txt"), "试玩说明.txt": text(guide, "utf-8-sig")}


def check_paths(name, data):
    # The vendor runtime is verified byte for byte against RUNTIME above.
    for view in (data, data.replace(b"\x00", b"")):
        run.require(not re.search(rb"[A-Za-z]:[\\/]|/(?:Users|home)/|\\\\[^\\\s]+\\", view),
                    f"local path in {name}")


def assemble(out, play, files, extras, *, offline):
    profile = "offline" if offline else "slim"
    archive = out / (FOLDER + ("-offline-win-x64.zip" if offline else ".zip"))
    unpacked = out / profile / FOLDER
    if offline:
        extras = extras | {"Play.cmd": extras["Play.cmd"].replace(MARKER, b"SHOP_OFFLINE=1")}
    pins = {n: h for n, h in files.items() if offline or not n.startswith("runtime/")}
    pins.update({n: sha256(b).hexdigest() for n, b in extras.items()})
    names = sorted(pins)
    with zipfile.ZipFile(archive, "x") as package:
        for name in names:
            data = extras[name] if name in extras else (play / name).read_bytes()
            run.require(sha256(data).hexdigest() == pins[name], f"changed input: {name}")
            if not name.startswith("runtime/"):
                check_paths(name, data)
            path = unpacked / name
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open("xb") as stream:
                stream.write(data)
            entry = zipfile.ZipInfo(f"{FOLDER}/{name}", STAMP)
            entry.create_system = 0
            entry.external_attr = 0x20
            package.writestr(entry, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=3)

    with zipfile.ZipFile(archive) as package:
        run.require(package.namelist() == [f"{FOLDER}/{name}" for name in names], "archive order changed")
        for entry, name in zip(package.infolist(), names, strict=True):
            run.require(entry.date_time == STAMP and sha256(package.read(entry)).hexdigest() == pins[name],
                        f"wrong archived bytes: {name}")
    run.require(run.inventory(unpacked) == pins, "unpacked copy changed")
    return dict(archive=archive.name, bytes=archive.stat().st_size, sha256=run.digest(archive), files=pins)


def make(build, pin, out):
    build = build.resolve(strict=True)
    files, guide = verified_inputs(build, pin)
    extras = local_files(guide)
    directory = run.output(out, build)
    slim = assemble(directory, build / "play", files, extras, offline=False)
    offline = assemble(directory, build / "play", files, extras, offline=True)
    run.require((files, guide) == verified_inputs(build, pin) and extras == local_files(guide),
                "input changed while packaging")
    report = dict(task="RFFLOW-02-KIT", schema=1, buildPin=pin, slim=slim, offline=offline)
    return run.write(directory / "summary.json", report)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    try:
        print(make(args.build, args.pin, args.out))
    except (ValueError, KeyError, TypeError, OSError, zipfile.BadZipFile) as exc:
        parser.error(str(exc))
