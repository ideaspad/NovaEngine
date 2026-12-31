"""RFOBS-02-WIN. Run only the two private managed development packages.

Reserve Windows-CoreCLR, Windows-D3D12, device:gpu-10de-24c9 and device:gpu-01 first.
python -B tests/refactor/session/windows/drive.py --build <original-and-moved> --out <fresh-outside-repo>
No desktop input, activation or cursor control. The C++ host posts only to its own invisible HWND.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import time
import uuid

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
CASES = ("original", "moved", "overlay", "resize", "swap")
NATIVE = ("native_main.cpp", "capture.hpp", "capture.cpp", "hidden_window.hpp", "hidden_window.cpp")


def require(value, message):
    if not value:
        raise ValueError(message)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def inventory(root):
    result = {}
    for path in sorted(root.rglob("*")):
        require(not path.is_symlink() and path.resolve() == path, f"unexpected link in {root}")
        if path.is_file():
            result[path.relative_to(root).as_posix()] = digest(path)
    return result


def package(root, variant):
    report = root / variant / "report.json"
    raw = report.read_bytes()
    metadata = json.loads(raw)
    require(metadata["task"] == "RFOBS-02-BUILD" and metadata["variant"] == variant, "wrong build variant")
    for name in NATIVE:
        source = HERE / name
        require(metadata["tools"][source.relative_to(ROOT).as_posix()] == digest(source),
                f"build uses a different observer source: {name}")
    receipt = root / variant / "package/receipt.json"
    require(digest(receipt) == metadata["receipt"], f"changed {variant} package receipt")
    data = json.loads(receipt.read_bytes())
    require(data["target"] == "windows" and data["backend"] == "d3d12" and data["language"] == "managed" and
            data["profile"] == "development" and data["buildId"] == metadata["buildId"] and
            data["content"] == metadata["content"] and set(data["content"]) == {"p", "q"}, "wrong build profile")
    app = receipt.parent / "app"
    require(data["files"] == metadata["files"] == inventory(app) and "NovaGame.exe" in data["files"],
            f"changed {variant} game files")
    return app / "NovaGame.exe", hashlib.sha256(raw).hexdigest()


def row(line, tag):
    prefix, sep, payload = line.partition(" ")
    require(sep and prefix == tag, f"expected {tag}, got {prefix[:50]}")
    data = json.loads(payload)
    require(type(data) is dict, f"expected object for {tag}")
    return data


def check_records(lines, session, pid):
    require(len(lines) >= 5 and len(lines) % 3 == 2, "missing frame, window or stop receipt")
    window = row(lines[0], "RF_WINDOW")
    require(window["session"] == session and window["pid"] == pid and window["right"] < window["desktopLeft"]
            and window["visible"] is False and window["focused"] is False and window["injected"] is True,
            "window isolation failed")
    stop = row(lines[-1], "RF_STOP")
    count = len(lines) // 3
    require(stop["session"] == session and stop["ok"] is True and stop["closed"] is True and
            stop["open"] == 0 and stop["frames"] == count, "incomplete execution or cleanup")
    sizes = {}
    serial = 0
    for i in range(count):
        game, draw, present = [row(lines[3 * i + j], tag) for j, tag in enumerate(
            ("RF_GAME", "RF_DRAW", "RF_PRESENT"), 1)]
        require(present["session"] == session and present["frame"] == i + 1 and present["readback"] is True
                and present["presented"] is True and 0 < present["records"] == len(draw["rows"]) <= 128
                and all(present[k] == v for k, v in draw.items() if k != "rows")
                and all(present[k] == game[k] for k in ("id", "runtimeGeneration", "frame", "width", "height", "version")),
                f"unpaired submission at frame {i + 1}")
        event = present["input"]
        require(len(game["edges"]) == present["edges"] == int(event is not None), "unpaired input")
        if event is not None:
            serial += 1
            edge, = game["edges"]
            require(event["serial"] == serial and event["result"] == "game" and edge["injected"] is True and
                    all(event[k] == edge[k] for k in ("code", "x", "y")), "input not delivered exactly once")
        width, height = present["width"], present["height"]
        require((width, height) in ((960, 540), (768, 432)), "unexpected viewport")
        sizes[f"{i + 1}.rgba"] = width * height * 4
    return sizes


def execute(exe, name, folder):
    folder.mkdir()
    session = str(uuid.uuid4())
    script = "plain" if name in ("original", "moved") else name
    probe = script if script in ("swap", "overlay") else "plain"
    environment = dict(os.environ, NOVA_CIRCUIT_PROBE=probe, TEMP=str(folder), TMP=str(folder))
    stdout = folder / "stdout.log"
    stderr = folder / "stderr.log"
    start = time.monotonic_ns()
    with stdout.open("xb") as out, stderr.open("xb") as err:
        with subprocess.Popen([exe, session, script], cwd=folder, env=environment, stdin=subprocess.DEVNULL,
                              creationflags=subprocess.CREATE_NO_WINDOW, stdout=out, stderr=err) as process:
            try:
                code = process.wait(timeout=120)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
                raise
    elapsed = time.monotonic_ns() - start
    require(code == 0, f"{name}: host exited {code}, see {stdout} and {stderr}")
    lines = stdout.read_text(encoding="utf-8").splitlines()
    sizes = check_records(lines, session, process.pid)
    receipt = json.loads((exe.parent.parent / "receipt.json").read_bytes())
    require(row(lines[0], "RF_WINDOW")["build"] == receipt["buildId"], "window and package refer to different games")
    stop = row(lines[-1], "RF_STOP")
    require((stop["vendor"], stop["adapter"]) == (0x10de, 0x24c9), "unexpected adapter for this reservation")
    files = inventory(folder)
    require(set(files) == {"stdout.log", "stderr.log", *sizes}, f"{name}: unexpected output set")
    for path, expected in sizes.items():
        require((folder / path).stat().st_size == expected, f"short or oversized capture: {path}")
    return dict(session=session, files=files, pid=process.pid, frames=len(sizes), elapsedNs=elapsed)


def run(build, out):
    require(os.name == "nt", "requires the reserved Windows host")
    build = build.resolve(strict=True)
    out = out.resolve()
    require(not out.is_relative_to(ROOT) and not out.is_relative_to(build), "use a fresh external output")
    packages = {name: package(build, name) for name in ("original", "moved")}
    driver = digest(Path(__file__))
    out.mkdir(parents=True)
    cases = {}
    for name in CASES:
        source = "moved" if name == "moved" else "original"
        cases[name] = execute(packages[source][0], name, out / name)
        print(f"{name} frames={cases[name]['frames']}", flush=True)
    require(all(package(build, key) == value for key, value in packages.items()), "game changed during capture")
    require(driver == digest(Path(__file__)), "driver changed during capture")
    manifest = dict(task="RFOBS-02-WIN", driver=driver, builds={k: value[1] for k, value in packages.items()},
                    cases=cases)
    path = out / "manifest.json"
    path.write_text(json.dumps(manifest, sort_keys=True, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(dict(out=str(out), pin=digest(path))))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    run(args.build, args.out)
