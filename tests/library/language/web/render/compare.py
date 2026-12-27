"""Offline comparison of independently captured Windows and Web Halo runs."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys

from check import digest, read, require, same_json

HERE = Path(__file__).resolve().parent
DESKTOP = HERE.parents[1] / "desktop/render"
COMMON = ("Game.cs", "native.cpp", "project/io.cpp", "project/io.hpp")
ORDER = ("native", "baseline", "edited", "recovery")
ROLES = (("native", "base"), ("managed", "base"), ("managed", "changed"), ("managed", "base"))


def sha(data):
    return hashlib.sha256(data).hexdigest()


def texture(directory, target):
    delivery = read(directory / "delivery.json")
    catalog = read(directory / "catalog.json")
    require(catalog["target"] == delivery["target"] == target and delivery["profile"] == "shipping" and
            delivery["abi"] == 3 and digest(directory / "catalog.json") == delivery["contentRevision"],
            f"wrong delivery for {target}")
    blade = catalog["assets"]["c300000000000012"]
    require(blade["type"] == "Texture" and blade["pack"] == "startup" and
            (blade["width"], blade["height"]) == (2, 2) and
            [item["rect"] for item in blade["slices"] if item["localId"] == "7"] == [[0, 0, 1, 1]],
            "wrong texture or slice")
    pack = (directory / "startup.pack").read_bytes()
    require(sha(pack) == delivery["packs"]["startup"]["sha256"], "wrong startup pack")
    offset, size = blade["offset"], blade["size"]
    require(type(offset) is int and type(size) is int and 0 <= offset < offset + size <= len(pack),
            "invalid texture extent")
    data = pack[offset:offset + size]
    require(sha(data) == blade["sha256"], "texture does not match the catalog")
    return data


def check_inputs(win_build, web_build):
    sources = read(win_build / "sources.json")
    inputs = read(web_build / "inputs.json")
    package = read(web_build / "built.json")
    require(all(sources[name] == inputs["source"][name] for name in COMMON), "different project sources")
    for label, directory in (("base", "baseline"), ("changed", "edited")):
        game = win_build / "projects" / directory / "Game.cs"
        require(digest(game) == package["apps"][label]["game"], "different game: " + label)
    # Catalog and delivery hashes are platform-specific. Compare the actual texture payload.
    blade = texture(win_build / "pack", "windows")
    require(texture(web_build / "publish-base/wwwroot/pack", "web") == blade, "different texture")
    return {name: sources[name] for name in COMMON} | {
        "edit": package["apps"]["changed"]["game"], "blade": sha(blade)
    }


def images(lines, fingerprints):
    result = [bytes.fromhex(line.split(" pixels=", 1)[1]) for line in lines if line.startswith("GPU ")]
    require(len(result) == 4 and all(len(image) == 64 * 32 * 4 for image in result), "missing or short frame")
    require(list(map(sha, result)) == fingerprints, "image records disagree")
    return result


def compare(win, browser, windows_dir, web_dir, hardware):
    require(win["hardware"] is hardware and list(win["attempts"]) == list(ORDER), "Windows case order")
    rows = browser["runs"][:4]
    require([(r["mode"], r["label"]) for r in rows] == list(ROLES), "Web case order")
    pairs = {}
    for index, name in enumerate(ORDER):
        native = win["attempts"][name]["observed"]
        wasm = rows[index]["result"]
        expected = [[1, 2, 128 if name == "edited" else 64], [2, 3, 255]] * 2
        require(same_json(native["draws"], expected) and same_json(wasm["draws"], expected),
                "different callback or frame: " + name)
        require(native["imageSha256"] == wasm["images"], "different image digests: " + name)
        if hardware:
            first = (windows_dir / (name + ".log")).read_text("ascii").splitlines()
            second = read(web_dir / f"run-{index + 1}/observed.json")["console"]
            require(images(first, native["imageSha256"]) ==
                    images([line["text"] for line in second], wasm["images"]), "pixel mismatch: " + name)
        else:
            require(not wasm["images"], "unexpected CPU image")
        pairs[name] = dict(draws=expected, images=wasm["images"])
    return pairs


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("windows-build", "windows", "web-build", "web"):
        parser.add_argument("--" + name, type=Path, required=True)
    for name in ("windows-pin", "web-pin"):
        parser.add_argument("--" + name, required=True, help="Expected SHA-256 of the run summary.json")
    parser.add_argument("--mode", choices=("cpu", "graphics"), required=True)
    args = parser.parse_args()
    hardware = args.mode == "graphics"
    windows, web = args.windows / "summary.json", args.web / "summary.json"

    def pinned():
        require(digest(windows) == args.windows_pin and digest(web) == args.web_pin, "run summary mismatch")

    pinned()
    win, browser = read(windows), read(web)
    # Each validator replays only the saved data. No game, VM, browser or GPU is launched.
    launcher = [sys.executable, "-B"]
    subprocess.run(launcher + [DESKTOP / "replay_receipts.py", "--build", args.windows_build,
                   "--work", args.windows], check=True, stdout=subprocess.DEVNULL)
    script = "run_window.py" if hardware else "run_cpu.py"
    subprocess.run(launcher + [HERE / script, "--build", args.web_build, "--pin", browser["pin"],
                   "--audit", args.web, "--summary-pin", args.web_pin], check=True, stdout=subprocess.DEVNULL)
    sources = check_inputs(args.windows_build, args.web_build)
    pairs = compare(win, browser, args.windows, args.web, hardware)
    pinned()
    print(json.dumps(dict(mode=args.mode, windows=args.windows_pin, web=args.web_pin, sources=sources,
                          pairs=pairs, draws=sum(len(p["draws"]) for p in pairs.values()),
                          comparisons=sum(len(p["images"]) for p in pairs.values())), indent=2))


if __name__ == "__main__":
    main()

