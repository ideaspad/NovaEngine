"""Collect the two tested trials, the read-only SDK example and portable frame reviews."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
from pathlib import Path
import shutil
import sys
from zipfile import ZipFile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from build import ROOT, VIEW, digest, inventory, require, save
from bundle import LABELS, SIZES, archive
from capture import pinned
from inspect_scene import save_pixels
from proof_args import Pin

sys.path.insert(0, str(VIEW / "reports"))
from scene_card import write_card

NAME = "Nova-S3-Windows"
FOLLOW = {"Starfall": (40, 80, 120), "Starport": (378, 420, 400),
          **{"Width-" + str(n): (378, 420, n) for n in (1, 2, 3)}}


def copy(source, target, pin):
    require(not target.exists() and digest(source) == pin, f"wrong input {source.name}")
    shutil.copyfile(source, target)
    require(digest(target) == pin, "copy mismatch")


def cards(source, pin, name, folder, manifest):
    report = pinned(source / "result.json", pin)
    port = name != "Starfall"
    game = "Starport" if port else "Starfall"
    field = "width" if port else "speed"
    require(report["ok"] is True and report["mode"] == "presented" and report["manifest"] == manifest and
            report["game"] == game, "different sample or game")
    rows = []
    for view, expected, stage in zip(report["views"], FOLLOW[name], ("original", "edited", "custom"), strict=True):
        placement = "16" if stage == "original" else "18"
        require(view["stage"] == stage and view["placement"] == placement and view["field"] == field and
                view["address"]["placements"] == [placement] and view["address"]["field"] == field,
                "different placement")
        event = view["presented"]
        pixel = event["pixel"]
        require(view["value"] == expected == event["runtime"] and event["hostBound"] is False and
                pixel["point"] == [v + .5 for v in event["point"]] and
                pixel["covered"] is (not port or expected > 2), "different field or coverage")
        image = source / stage / "client/pick.ppm"
        raw = image.read_bytes()
        require(sha256(raw).hexdigest() == event["screen"], "different displayed pixels")
        target = folder / stage
        target.mkdir(parents=True)
        save_pixels(raw, SIZES[game], target / "screen.png")
        require(digest(target / "screen.png") == digest(source / stage / "screen.png"), "different PNG")
        rows.append(dict(stage=stage, placement=placement, field=field, value=expected, file=view["file"],
                         path=view["path"], point=event["point"], pixel=pixel, screen=event["screen"]))
    path = write_card(folder, report)
    require(digest(path) == digest(source / "index.html"), "card generator or page changed")
    return dict(reportPin=pin, game=game, stages=rows, page=name + "/index.html")


def assemble(args):
    sources = [ROOT, args.trials, args.example.parent, args.showcase.parent, *args.cards]
    require(not any(args.out.is_relative_to(s) or s.is_relative_to(args.out) for s in sources),
            "use a separate external output")
    require(len(args.cards) == len(args.card_pins) == len(FOLLOW), "expected five scene examples")
    root = args.out / NAME
    args.out.mkdir(parents=True, exist_ok=False)
    root.mkdir()
    trials = pinned(args.trials / "trials.json", args.trials_pin)
    example = root / "Nova-S3-Inspect.zip"
    copy(args.example, example, args.example_pin)
    with ZipFile(example) as reader:
        raw = reader.read("Nova-S3-Inspect/sample.json")
    sample = json.loads(raw)
    manifest = sha256(raw).hexdigest()
    require(sample["trialsPin"] == args.trials_pin and sample["files"]["scene_card.py"] ==
            digest(VIEW / "reports/scene_card.py"), "unrelated sample or generator")
    for game in LABELS:
        record = trials[game]["archive"]
        filename = game + "-S3-win-x64.zip"
        require(record["file"] == filename and record["pin"] == sample["games"][game]["trial"],
                "trial is not the same development build")
        copy(args.trials / filename, root / filename, record["pin"])
    copy(args.showcase, root / "Showcase.html", args.showcase_pin)
    scenes = {name: cards(source, pin, name, root / name, manifest)
              for name, source, pin in zip(FOLLOW, args.cards, args.card_pins, strict=True)}
    shutil.copyfile(HERE / "start.html", root / "Start.html")
    save(root / "handoff.json", dict(scope="local-windows-x64-development", start="Start.html",
        sdk=sample["runtimePin"], build=sample["buildPin"], trials=trials,
        example=dict(file=example.name, entry="Nova-S3-Inspect/inspect_scene.py", samplePin=manifest,
                     agentPin=sample["agentPin"], writeSource=False), scenes=scenes, files=inventory(root)))
    files = inventory(root)
    with (root / "SHA256SUMS.txt").open("x", encoding="ascii", newline="\n") as out:
        for path, pin in sorted(files.items()):
            out.write(f"{pin}  {path}\n")
    return dict(archive=archive(root, args.out / (NAME + ".zip"), NAME), receipt=digest(root / "handoff.json"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("trials", "example", "showcase", "out"):
        parser.add_argument("--" + name, required=True, type=lambda p: Path(p).resolve())
        if name != "out":
            parser.add_argument("--" + name + "-pin", required=True, action=Pin)
    parser.add_argument("--cards", nargs=len(FOLLOW), type=lambda p: Path(p).resolve(), required=True,
                        help="Starfall, Starport, then widths 1, 2 and 3")
    parser.add_argument("--card-pins", nargs=len(FOLLOW), required=True)
    print(json.dumps(assemble(parser.parse_args())))
