"""Assemble the approved offline Windows lab. No programs from the inputs are run."""
import argparse
from hashlib import sha256
import importlib.util
from pathlib import Path
import zipfile


HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("lab_consumer", HERE.parent / "run.py")
run = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run)
examples = run.load("reopen/examples")
require = run.require
FOLDER = "StarlightLab"
# External pins for the approved release. Rehashing edited inputs cannot approve a new lab.
APPROVED = (
    "1226ccd00d73668eb8de7be30da507de2a9f2a8869e30814d5e43ebb9ad2bc84",
    "89289eae992e26e3f2d7ddbdd766e9d1b1beddec07fd4e10706d75fce725f988",
    "6d821be76c521d254cf47bf1850f6ecd39421a6af5147931ffdf48797a3b4f31",
)
LIBRARIES = ("tests/refactor/consumer/portable/scope.py", "tests/refactor/consumer/run.py",
             "tools/qa_cli/preview_regions.py")


def regular(path):
    require(path.is_file() and path.resolve() == path and path.stat().st_nlink == 1, f"invalid file: {path}")
    return path


def manifest(folder, pin, task):
    doc = run.pinned(regular(folder / "summary.json"), pin)
    require(run.matching(doc, task=task, schema=1), "unexpected lab input")
    return doc


def under(files, folder):
    prefix = folder + "/"
    return {k.removeprefix(prefix): v for k, v in files.items() if k.startswith(prefix)}


def collect(kit, kit_pin, code, code_pin, record, record_pin):
    require((kit_pin, code_pin, record_pin) == APPROVED, "expected approved lab pins")
    release = manifest(kit, kit_pin, "RFFLOW-02-KIT")
    source = manifest(code, code_pin, "RFFLOW-01-CS")
    trace = manifest(record, record_pin, "RFFLOW-01-CS-LIVE")
    require(source["buildPin"] == release["buildPin"] == trace["buildPin"] and
            trace["kitPin"] == code_pin and trace["archive"] == source["sha256"], "mixed lab builds")
    shop, project = kit / "offline/StarlightShop", code / "StarlightCode"
    packed, original, files = release["offline"]["files"], source["files"], trace["files"]
    require(len(packed) == 223 and run.inventory(shop) == packed, "changed offline kit")
    require(len(original) == 45 and run.inventory(project) == original, "changed source kit")
    require(run.inventory(record) == files | {"summary.json": record_pin} and
            files["kit.json"] == code_pin and under(files, "StarlightCode") == original, "changed recording")

    app = under(packed, "app")
    assets = under(packed, "project")
    runtime = {n: v for n, v in app.items() if n not in ("Counter.dll", "Counter.deps.json",
                                                          "Counter.runtimeconfig.json")}
    require(len(runtime) == 13 and runtime == under(original, "sdk") and assets.keys() == run.PROJECT and
            assets == under(original, "project"), "different SDK or unedited project")
    samples = examples.example_files({n: (shop / "project" / n).read_bytes() for n in assets})
    changed = assets | {run.SCENE: sha256(samples["01-scene/scene.json"]).hexdigest()}
    require(changed != assets, "missing scene edit")

    # Only use file names from inventories already matched to actual, regular files.
    parts = {"StarlightShop": (shop, packed), "StarlightCode": (project, original)}
    for mode, label, wanted in (("play", "A", assets), ("play-b", "B", changed)):
        require(under(files, mode + "/project") == wanted and under(files, mode + "/app") == app and
                trace["counter"][mode] == app["Counter.dll"], f"wrong sample inputs: {label}")
        checked = run.play_check(record / mode)
        require(run.matching(trace["states"][mode], **checked), f"wrong sample session: {label}")
        parts["Samples/" + label] = (record / mode / "evidence", under(files, mode + "/evidence"))
    run.play_pair(record)
    data = {prefix + "/" + n: (folder / n, pin) for prefix, (folder, pins) in parts.items()
            for n, pin in pins.items()}
    for n, raw in samples.items():
        data["StarlightAssets/" + n] = (raw, sha256(raw).hexdigest())
    for n in ("Review.py", "Start.txt", *LIBRARIES):
        path = regular((run.ROOT if n in LIBRARIES else HERE) / n)
        require(path.stat().st_size, f"empty lab tool: {n}")
        data[n] = (path, run.digest(path))
    require(len(data) == 323, "incomplete lab")
    return release["buildPin"], data


def make(kit: Path, kit_pin: str, code: Path, code_pin: str, record: Path, record_pin: str, out: Path) -> str:
    args = (kit.resolve(strict=True), kit_pin, code.resolve(strict=True), code_pin,
            record.resolve(strict=True), record_pin)
    build, data = collect(*args)
    destination = run.output(out, kit, code, record)
    root, archive = destination / FOLDER, destination / (FOLDER + ".zip")
    files = {name: data[name][1] for name in sorted(data)}
    with zipfile.ZipFile(archive, "x") as package:
        for name, pin in files.items():
            item = data[name][0]
            raw = item if isinstance(item, bytes) else regular(item).read_bytes()
            require(sha256(raw).hexdigest() == pin, f"changed during packaging: {name}")
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open("xb") as stream:
                stream.write(raw)
            entry = zipfile.ZipInfo(FOLDER + "/" + name, (1980, 1, 1, 0, 0, 0))
            entry.create_system = 0
            entry.external_attr = 0x20
            package.writestr(entry, raw, compress_type=zipfile.ZIP_DEFLATED, compresslevel=3)

    with zipfile.ZipFile(archive) as package:
        require(package.namelist() == [FOLDER + "/" + name for name in files], "changed archive inventory")
        for entry, name in zip(package.infolist(), files, strict=True):
            require(sha256(package.read(entry)).hexdigest() == files[name], f"wrong ZIP bytes: {name}")
    require(run.inventory(root) == files and collect(*args) == (build, data), "lab changed during packaging")
    return run.write(destination / "summary.json", dict(schema=1, task="RFFLOW-01-LAB", buildPin=build,
                     kitPin=kit_pin, codePin=code_pin, recordPin=record_pin, archive=archive.name,
                     bytes=archive.stat().st_size, sha256=run.digest(archive), files=files))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for group in ("kit", "code", "record"):
        parser.add_argument("--" + group, required=True, type=Path)
        parser.add_argument("--" + group + "-pin", required=True)
    parser.add_argument("--out", required=True, type=Path)
    try:
        print(make(**vars(parser.parse_args())))
    except (KeyError, OSError, ValueError, TypeError, zipfile.BadZipFile) as error:
        parser.error(str(error))
