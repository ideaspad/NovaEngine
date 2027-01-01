"""Inspect both source versions. Optionally cross-check actual Win32 / Direct3D 12 presentations."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
import os
import re
from pathlib import Path
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import zlib

ROOT = Path(__file__).resolve().parent
GAMES = {"Starfall": ("speed", 40, 80), "Starport": ("width", 378, 420)}


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def inventory(folder):
    result = {}
    for file in sorted(folder.rglob("*")):
        info = file.lstat()
        require(not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
                and (stat.S_ISDIR(info.st_mode) or stat.S_ISREG(info.st_mode)), "unexpected link or device")
        if file.is_file():
            result[file.relative_to(folder).as_posix()] = digest(file)
    return result


def write(path, data):
    with path.open("x", encoding="utf-8", newline="\n") as out:
        json.dump(data, out, ensure_ascii=False, allow_nan=False, indent=2)
        out.write("\n")
    return path


def verify(pin):
    path = ROOT / "sample.json"
    if pin is not None:
        require(re.fullmatch(r"[a-fA-F0-9]{64}", pin) and digest(path) == pin.lower(), "unexpected manifest")
    manifest = json.loads(path.read_bytes())
    require(inventory(ROOT) == dict(manifest["files"], **{"sample.json": digest(path)}),
            "package changed, extract the original ZIP to a new folder")
    return manifest


def invoke(out, manifest, command, project=None, request=None, observation=None, *, pixel=False):
    require(command in ("doctor", "discover", "inspect", "select"), "only read-only queries")
    require(not pixel or command == 'select' and observation is not None, 'expected a presented field')
    path = out / ('pixel' if pixel else command)
    path.mkdir()
    argv = [sys.executable, "-I", "-B", "-S", "-X", "utf8", ROOT / "NovaAgent/nova_agent.py",
            "--install-pin", manifest["agentPin"], command]
    if project:
        argv.extend(("--project", project))
    if request:
        argv.extend(("--request", write(path / "request.json", request)))
    if observation:
        obs = write(path / "observation.json", observation)
        argv.extend(("--observation", obs, "--observation-pin", digest(obs)))
    child = subprocess.run(argv, cwd=path, capture_output=True, timeout=60)
    reply = path / "reply.json"
    reply.write_bytes(child.stdout)
    (path / "stderr.log").write_bytes(child.stderr)
    require(child.returncode == 0 or pixel and child.returncode == 3, f"{command} failed, see {path}")
    result = json.loads(child.stdout)
    require(result["ok"] is (child.returncode == 0), reply)
    return result


def distinct(pairs):
    result = dict(pairs)
    require(len(pairs) == len(result), "duplicate JSON key")
    return result


def custom_scene(game, reference, source):
    """The example accepts just a numeric change to the 18 override, never code or a new type."""
    require(source.suffix.lower() == ".json" and source.is_file() and source.stat().st_size <= 65536,
            "supply a small .json scene copied from Examples")
    raw = source.read_bytes()
    scene = json.loads(raw.decode("utf-8-sig"), object_pairs_hook=distinct)
    original = json.loads(reference.read_bytes())
    key, _, saved = GAMES[game]
    reason = f"copy {game}/project/Assets/{reference.name} from Examples and change placement 18 {key}"
    require(type(scene) is dict and scene.get("guid") == original["guid"], reason)
    try:
        target, = (item for item in scene["children"] if item["localId"] == "18")
        change, = (row for row in target["overrides"] if row["field"] == key)
        value = change["value"]
    except (ValueError, KeyError, TypeError) as error:
        raise ValueError(reason) from error
    require(type(value) is int and (0 <= value <= 1000 if game == "Starfall" else 1 <= value <= 540),
            "use an integer speed 0..1000 or width 1..540 for this sample")
    require(value != saved, f"unchanged {key} {saved}, supply a new integer value or omit --scene")
    change["value"] = saved
    require(json.dumps(scene, sort_keys=True) == json.dumps(original, sort_keys=True),
            "only the value of the 18 override may change")
    return raw.removeprefix(b"\xef\xbb\xbf"), value


def address_for(found, placement, field):
    scene, = (entry for entry in found["assets"] if entry["type"] == "Scene")
    row, = (item for item in scene["entries"] if item["localId"] == placement)
    prefab, = (entry for entry in found["assets"] if entry["guid"] == row["targetGuid"])
    component, = (e for e in prefab["entries"] if e["kind"] == "component")
    kind, = (t for t in found["types"] if t["name"] == component["type"])
    declaration, = (f for f in kind["fields"] if f["name"] == field)
    return dict(rootGuid=scene["guid"], placements=[placement], node=component["parentId"],
                component=component["localId"], field=field, stableId=declaration["stableId"], typeGuid=kind["guid"])


def save_pixels(frame, size, dest):
    """Lossless RGB encoding of the matched client pixels. No resizing or annotation."""
    w, h = size
    header = f"P6\n{w} {h}\n255\n".encode("ascii")
    require(frame.startswith(header) and len(frame) == len(header) + w * h * 3, "unexpected image")
    rgb = frame[len(header):]
    lines = b"".join(b"\0" + rgb[i:i+3*w] for i in range(0, len(rgb), 3*w))

    def chunk(kind, raw):
        return struct.pack(">I", len(raw)) + kind + raw + struct.pack(">I", zlib.crc32(kind + raw))

    with dest.open("xb") as file:
        file.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                   chunk(b"IDAT", zlib.compress(lines)) + chunk(b"IEND", b""))


def sample_center(folder, manifest, project, hit, obs, rgba, size, selected):
    """Keep the original mouse coordinate. Query raster coverage separately, in the same frame."""
    x, y = hit["point"]
    w, h = size
    require(all(type(v) in (float, int) and v == int(v) for v in (x, y))
            and 0 <= x < w and 0 <= y < h and len(rgba) == 4 * w * h, "unexpected client sample")
    point = [x + .5, y + .5]
    pixel = invoke(folder, manifest, "select", project, dict(hit, point=point), obs, pixel=True)
    require(pixel["point"] == point and all(pixel[k] == hit[k] for k in ("viewport", "frame", "submission"))
            and pixel["mode"] == "presented" and not pixel["writesAuthorized"] and not pixel["hostBound"] and
            pixel["observationPinned"] and pixel["observationPin"] == selected["observationPin"], "different observation")
    contributions = [item for item in pixel["contributors"] if item["instance"] == hit["instance"]]
    if pixel["ok"]:
        require(pixel["status"] == "selected" and pixel["selected"]["id"] == hit["instance"] and
                pixel["address"] == hit["address"] and pixel["selected"] == selected["selected"] and
                contributions and all(item["objectGeneration"] == selected["selected"]["objectGeneration"]
                                      and item["contribution"] > 0 for item in contributions), "different pixel target")
    else:
        require(pixel["status"] == "refused" and pixel["reasons"] == ["no_hit"] and not contributions
                and not pixel["hitStack"], "uncertain pixel coverage")
    offset = 4 * (int(y) * w + int(x))
    sample = dict(point=point, covered=bool(contributions), rgb="#" + rgba[offset:offset + 3].hex())
    if not contributions:
        sample["warning"] = "输入坐标命中该实例，但它没有在这个像素中心贡献颜色。"
    return sample


def presented(folder, manifest, game, found, inspected, placement, value):
    require(os.name == "nt" and struct.calcsize("P") == 8, "--show requires x64 Windows and x64 Python")
    require(found["sourceRevision"], "use --out on a local volume with file version support (USN)")
    sys.path.insert(0, str(ROOT / "driver/tests/play/view/desktop"))
    from window import Window
    args = SimpleNamespace(model=manifest["games"][game], build=ROOT / "host", profile="preview", case="source",
                           build_pin=manifest["buildPin"], game=game, dotnet=ROOT / "runtime/dotnet.exe", passive=True)
    size = tuple(args.model["canvas"])
    masks = json.loads((args.build / game / "masks.json").read_bytes())
    session = folder / "session"
    path = folder / "client"
    with Window(args, path, session, "Select", game + " / Source", size) as win:
        require(win.divisor == 1 and win.phase == (0, 0), "need one-to-one client sampling")
        load = win.frame("load", 500_000_000, discovery=dict(found, textureMasks=masks), value=1, sample=False)
        item, = (it for it in load["view"]["items"] if it["placement"] == placement)
        xy = round(item["x"]), round(item["y"])
        if game == "Starfall":
            require(item["dx"] == value * .5 and xy[1] == (126 if placement == "16" else 414), "wrong flight")
        else:
            require(xy == (324, 612), "wrong button")
        down, up = win.tap("pick", xy)
        require(load["rows"] == down["rows"] == up["rows"] and up["clientUpdated"], "presentation changed")
        obs, hit = (up["confirmation"][key] for key in ("observation", "selection"))
        require(hit["point"] == list(xy) and hit["frame"] == up["receipt"]["frame"] and
                hit["submission"] == up["receipt"]["completion"] and hit["instance"] == item["id"] and
                hit["address"] == inspected["address"] and obs["instancesComplete"], "different object")
        require(all(obs[k] == found[k] for k in ("sdkId", "buildId", "contentRevision", "sourceRevision")),
                "stale frame")
    selected = invoke(folder, manifest, "select", session / "project", hit, obs)
    require(all(selected[k] == hit[k] for k in ("viewport", "frame", "submission", "point"))
            and selected["status"] == "selected" and selected["mode"] == "presented" and
            selected["observationPinned"] and not selected["hostBound"] and not selected["writesAuthorized"] and
            selected["address"] == hit["address"] and selected["selected"]["id"] == hit["instance"] and
            selected["selected"]["runtime"] == value == item["value"] and
            selected["selected"]["layers"] == selected["layers"] == inspected["layers"], "different source")
    raw = (path / up["filename"]).read_bytes()
    require(sha256(raw).hexdigest() == up["sha256"] and digest(path / up["file"]) == up["screen"], "changed capture")
    pixel = sample_center(folder, manifest, session / "project", hit, obs, raw, size, selected)
    save_pixels((path / up["file"]).read_bytes(), size, folder / "screen.png")
    return dict(frame=hit["frame"], submission=hit["submission"], point=xy, pixel=pixel, instance=hit["instance"],
                runtime=selected["selected"]["runtime"], hostBound=selected["hostBound"], screen=up["screen"],
                observationPin=selected["observationPin"], png=str(folder / "screen.png"))


def examine(manifest, game, folder, stage, show, extra):
    field, original, changed = GAMES[game]
    install = ROOT / "candidate3" / ("preview-" + game)
    session = folder / "session"
    session.mkdir(parents=True)
    shutil.copyfile(install / "session.json", session / "session.json")
    shutil.copytree(install / "client", session / "client")
    source = install if stage == "original" else ROOT / "Examples" / game
    project = session / "project"
    scene = manifest["games"][game]["changed"][0]
    placement, value = ("16", original) if stage == "original" else ("18", changed)
    if stage == "custom":
        raw, value = extra
        shutil.copytree(source / "project", project, ignore=shutil.ignore_patterns(Path(scene).name))
        with (project / scene).open("xb") as file:
            file.write(raw)
    else:
        shutil.copytree(source / "project", project)
    before = inventory(session)
    discovery = invoke(folder, manifest, "discover", project)
    require(discovery["mode"] == "offline" and discovery["sdkId"] == manifest["authoringPin"] and
            discovery["sessionPin"] == before["session.json"] and not discovery["permissions"]["writeSource"]
            and not discovery["capabilities"]["select"], "unexpected preview")
    address = address_for(discovery, placement, field)
    inspected = invoke(folder, manifest, "inspect", project, dict(address=address))
    require(inspected["address"] == address and inspected["source"]["authored"] == value and
            inspected["source"]["override"]["supplied"] == (placement == "18") and
            inspected["contentRevision"] == discovery["contentRevision"], "source mismatch")
    result = dict(stage=stage, placement=placement, field=field, value=value, file=inspected["source"]["file"],
                  path=inspected["source"]["path"], layers=inspected["layers"], address=address,
                  buildId=discovery["buildId"], contentRevision=discovery["contentRevision"],
                  sourceRevision=discovery["sourceRevision"], project=str(project))
    if show:
        result["presented"] = presented(folder, manifest, game, discovery, inspected, placement, value)
    require(before == inventory(session), "query changed the project")
    return result


def run(args):
    sys.dont_write_bytecode = True
    manifest = verify(args.pin)
    extra = None
    if args.scene:
        scene = ROOT / "Examples" / args.game / "project" / manifest["games"][args.game]["changed"][0]
        extra = custom_scene(args.game, scene, args.scene)
    if args.out:
        out = args.out.resolve()
        require(not out.is_relative_to(ROOT), "--out must be outside the package")
        out.mkdir(parents=True, exist_ok=False)
    else:
        temp = Path(tempfile.gettempdir()).resolve()
        require(not temp.is_relative_to(ROOT), "supply --out outside the package")
        out = Path(tempfile.mkdtemp(prefix="Nova-" + args.game + "-", dir=temp))
    print("Output " + str(out), file=sys.stderr, flush=True)
    doctor = invoke(out, manifest, "doctor")
    require(doctor["authoringPin"] == manifest["authoringPin"] and
            doctor["installPin"] == manifest["agentPin"], "Agent SDK mismatch")
    stages = ("original", "edited", "custom") if args.scene else ("original", "edited")
    views = [examine(manifest, args.game, out / name, name, args.show, extra) for name in stages]
    first, second = views[:2]
    require(all(v["buildId"] == first["buildId"] for v in views) and
            first["contentRevision"] != second["contentRevision"] and
            first["layers"] == second["layers"][:-1], "expected an override in the same project")
    if extra:
        custom = views[2]
        require(custom["address"] == second["address"] and custom["layers"][:-1] == first["layers"] and
                custom["contentRevision"] != second["contentRevision"], "wrong custom override")
    if args.show:
        require(first["presented"]["screen"] != second["presented"]["screen"], "unchanged screen")
    report = dict(ok=True, game=args.game, mode="presented" if args.show else "offline",
                  manifest=digest(ROOT / "sample.json"), views=views)
    sys.path.insert(0, str(ROOT))
    from scene_card import write_card
    page = write_card(out, report)
    require(verify(args.pin) == manifest, "received folder changed")
    result = write(out / "result.json", report)
    rows = [{k: row[k] for k in ("stage", "placement", "field", "value", "file", "path", "presented")
             if k in row} for row in views]
    return dict(ok=True, game=args.game, views=rows, result=str(result), page=str(page), pin=digest(result))


class Once(argparse.Action):
    def __call__(self, parser, namespace, values, option_string=None):
        if getattr(namespace, self.dest) is not None:
            parser.error("repeated argument " + option_string)
        setattr(namespace, self.dest, values)


def arguments(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("game", choices=GAMES)
    parser.add_argument("--show", action="store_true", help="Open visible D3D12 previews and check point selection")
    parser.add_argument("--out", type=Path, action=Once, help="New folder outside this package, defaults to a new temp folder")
    parser.add_argument("--scene", type=Path, action=Once, help="Optional external copy with the 18 override value adjusted")
    parser.add_argument("--pin", action=Once, help="Expected SHA-256 of sample.json from the sender")
    return parser.parse_args(argv)


if __name__ == "__main__":
    try:
        print(json.dumps(run(arguments()), ensure_ascii=False, indent=2))
    except (ValueError, KeyError, TypeError, OSError, RecursionError, subprocess.SubprocessError) as error:
        print(json.dumps(dict(ok=False, error=str(error)), ensure_ascii=False), file=sys.stderr)
        sys.exit(2)
