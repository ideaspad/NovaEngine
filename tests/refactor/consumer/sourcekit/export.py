"""Export the F6 Windows C# sample from a trusted build.json and its play/."""
import argparse
from hashlib import sha256
import importlib.util
from pathlib import Path
import zipfile


HERE = Path(__file__).resolve().parent
GAME = HERE.parent / "game"
spec = importlib.util.spec_from_file_location("counter_portable", HERE.parent / "portable/portable.py")
portable = importlib.util.module_from_spec(spec)
spec.loader.exec_module(portable)
run = portable.run
sdk = run.load("sdk")
DLLS = sdk.DLLS | run.NATIVE | {run.PREVIEW}
FOLDER = "StarlightCode"
TEMPLATES = {
    "Directory.Build.props.in": "Directory.Build.props",
    "Directory.Build.targets.in": "Directory.Build.targets",
    "global.json.in": "global.json",
    "NuGet.Config.in": "NuGet.Config",
    "launchSettings.json.in": "Properties/launchSettings.json",
}

# SHA-256 of run.encode() for the b03 wake fix input graph and matching application
# files. Native PE timestamps and the Language build ID vary on rebuild. Their
# exact file digests come from the independently supplied build pin.
INPUTS = "8546aa50bdd1f8e99cd3421f511043a859627ae7f39962abead624ced4c47025"
MANAGED = "2513997ba9d2a586a80ff8d18bb67e0a28c249bff645cd2d33e7e3db777ef2dc"
# The instructions and five project templates are reviewed together. Hash
# their {exported relative name: SHA-256} map using the same canonical encoding.
SETUP = "665f143e1bc51f52e5bf908b9407497af4c5313c52c75c53eb7283d4e02e1fc4"


def names() -> set[str]:
    return ({p.name for p in sdk.game_sources(GAME / "Counter.csproj")} |
            {"sdk/" + name for name in DLLS} | {"project/" + name for name in run.PROJECT} |
            set(TEMPLATES.values()) | {"README.md"})


def checked(path, expected):
    data = path.read_bytes()
    run.require(sha256(data).hexdigest() == expected, f"changed input: {path.name}")
    return data


def game_files(inputs):
    pins = {k.removeprefix(portable.GAME): v for k, v in inputs.items() if k.startswith(portable.GAME)}
    run.require(len(pins) == 15 and run.inventory(GAME) == pins, "game sources do not match the build")
    run.require(pins.keys() == {p.name for p in sdk.game_sources(GAME / "Counter.csproj")},
                "unexpected Counter project files")
    return {name: checked(GAME / name, pin) for name, pin in pins.items()}


def local_files():
    templates = HERE / "files"
    pins = run.inventory(templates)
    run.require(pins.keys() == TEMPLATES.keys(), "unexpected project templates")
    guide = HERE / "GUIDE.md"
    run.require(guide.resolve() == guide and guide.is_file() and guide.stat().st_nlink == 1, "bad guide")
    data = {"README.md": guide.read_bytes(),
            **{name: checked(templates / src, pins[src]) for src, name in TEMPLATES.items()}}
    hashes = {name: sha256(raw).hexdigest() for name, raw in data.items()}
    run.require(sha256(run.encode(hashes)).hexdigest() == SETUP, "wrong development guide or templates")
    return data


def verified(build: Path, pin: str) -> dict[str, bytes]:
    files, guide = portable.verified_inputs(build, pin)
    doc = run.pinned(build / "build.json", pin)
    run.require(guide == "guide.txt" and sha256(run.encode(doc["inputs"])).hexdigest() == INPUTS,
                "expected the F6 sample and matching build inputs")
    stable = {n: v for n, v in doc["apps"]["source"].items() if n in run.MANAGED and n != "Nova.Language.dll"}
    run.require(sha256(run.encode(stable)).hexdigest() == MANAGED, "wrong development profile")
    data = game_files(doc["inputs"]) | local_files()
    for name in DLLS:
        data["sdk/" + name] = checked(build / "play/app" / name, files["app/" + name])
    for name in run.PROJECT:
        data["project/" + name] = checked(build / "play/project" / name, files["project/" + name])
    title = "星辉商店 · Nova    F5 更新右卡    F6 重开并重置进度"
    run.require(title.encode("utf-16le") in data["sdk/NovaCounter.dll"], "missing F6 window")
    run.require(len(data) == 45 and data.keys() == names(), "unexpected source kit contents")
    for name, raw in data.items():
        run.require(raw, f"empty file: {name}")
        portable.check_paths(name, raw)
    return data


def make(build: Path, pin: str, out: Path) -> str:
    build = build.resolve(strict=True)
    data = verified(build, pin)
    directory = run.output(out, build)
    root = directory / FOLDER
    archive = directory / (FOLDER + ".zip")
    files = {name: sha256(data[name]).hexdigest() for name in sorted(data)}
    with zipfile.ZipFile(archive, "x") as package:
        for name in files:
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open("xb") as stream:
                stream.write(data[name])
            entry = zipfile.ZipInfo(FOLDER + "/" + name, portable.STAMP)
            entry.create_system = 0
            entry.external_attr = 0x20
            package.writestr(entry, data[name], compress_type=zipfile.ZIP_DEFLATED, compresslevel=3)

    with zipfile.ZipFile(archive) as package:
        run.require(package.namelist() == [FOLDER + "/" + name for name in files], "archive order changed")
        for entry, name in zip(package.infolist(), files, strict=True):
            run.require(entry.date_time == portable.STAMP and package.read(entry) == data[name],
                        f"wrong archived bytes: {name}")
    run.require(run.inventory(root) == files, "unpacked copy changed")
    run.require(verified(build, pin) == data, "input changed while packaging")
    report = dict(schema=1, task="RFFLOW-01-CS", buildPin=pin, archive=archive.name,
                  bytes=archive.stat().st_size, sha256=run.digest(archive), files=files)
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
