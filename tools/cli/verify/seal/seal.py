"""Seal the four installed Windows A candidates or recheck an existing receipt. No game launch."""
from __future__ import annotations

import argparse
import base64
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import sys
import tempfile
import zipfile
import zlib

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from seal_archive import PROFILES, READER, build_check, canonical, inventory, package, parse, pin, read, require, sha
from seal_capture import operation, utc


SCHEMA = "nova.application.installed.v1"


def _stamp(path):
    return datetime.fromtimestamp(path.stat().st_mtime, timezone.utc).isoformat()


def _matrix(receipt):
    entries = receipt["entries"]
    apps = receipt["projects"]
    require(receipt["schema"] == SCHEMA and len(entries) == 4 and len(set(apps)) == len(apps) == 2,
            "expected two projects and four entries")
    packages = {(e["package"]["project"], e["package"]["profile"]): e["package"] for e in entries}
    require(set(packages) == {(app, profile) for app in apps for profile in PROFILES}, "incomplete profile matrix")
    for key in ("runtimePin", "sdkPin", "runtime"):
        require(len({p[key] for p in packages.values()}) == 1, "different " + key)
    for key in ("windowsPin", "runtimePin", "dotnetSdk"):
        require(len({e["build"][key] for e in entries}) == 1, "different build input " + key)
    for key in ("manifestPin", "modulePin", "baselinePin"):
        require(len({p[key] for p in packages.values()}) == 4, "reused " + key)
    for profile in PROFILES:
        a, b = (packages[n, profile] for n in apps)
        for dll in ("NovaSurface.dll", "NovaEffects.dll", "Nova.Language.dll", "Nova.Scene.dll"):
            require(a["libraries"][dll] == b["libraries"][dll], "different common framework " + dll)
        require(a["typeDigest"] != b["typeDigest"] and a["declarationPin"] != b["declarationPin"],
                "reused declaration")
    for app in apps:
        a, b = (packages[app, profile] for profile in PROFILES)
        for key in ("name", "sourceRevision", "typeDigest", "projectPin", "declarationPin"):
            require(a[key] == b[key], "changed project " + key)
        require(a["libraries"][READER] != b["libraries"][READER], "same reader in both profiles")
    for row in entries:
        run = row["run"]
        require(utc(receipt["expectedUtc"]) <= utc(row["build"]["recordedUtc"]) <= utc(run["startedUtc"])
                <= utc(run["confirmedUtc"]) <= utc(run["endedUtc"]) <= utc(receipt["sealedUtc"]),
                "the oracle, build, installed process, confirmation and seal must be in order")
        require(run["pictures"]["first"]["step"] < run["pictures"]["valid"]["step"]
                and run["pictures"]["first"]["pin"] != run["pictures"]["valid"]["pin"], "same observation")


def _picture_name(game, label):
    return f'{game["name"]}-{game["profile"]}-{label}.ppm'


def collect(index_path, expected, *, sealed=None, output=None):
    index = parse(read(index_path, expected))

    def source(value):
        return Path(os.path.abspath(index_path.parent / value))

    oracle_file, actions_file = source(index["oracle"]), source(index["actions"])
    oracle = parse(read(oracle_file, index["oraclePin"]))
    actions = parse(read(actions_file, index["actionsPin"]))
    projects = sorted(oracle["source"])
    require(oracle["business"] == "A" and all(pin(v) for v in oracle["source"].values())
            and {item["game"].lower() for item in actions if item["steps"]} == set(projects),
            "independent plan does not cover these projects")
    trust, sdk = pin(index["trustPin"]), pin(index["sdkPin"])
    reference = {"expected.json": index["oraclePin"], "actions.json": index["actionsPin"]}
    require(type(index["entries"]) is list and len(index["entries"]) == 4, "need four installed candidates")
    entries, pictures = [], {}
    for plan in index["entries"]:
        path, root, report, capture = (source(plan[k]) for k in ("build", "install", "report", "capture"))
        require(not root.is_relative_to(path.parent / "app") and not root.is_relative_to(path.parent / "work"),
                "use the separately unpacked installation")
        require(output is None or not output.is_relative_to(root), "do not modify an installation")
        build = parse(read(path, plan["buildPin"]))
        name, profile = build["name"], build["profile"]
        try:
            require(sha(base64.b64decode(build["trust"], validate=True)) == trust, "build issuer")
            game, files, config, original = package(path.parent / build["archive"]["file"],
                                                   build["archive"], name, profile, sdk, trust)
            pins = build_check(build, files, game, config, original)
            require(inventory(root) == files, "installation differs from ZIP")
            images, run = operation(plan, report, capture, root, game, files, reference)
            for label, pixels in images.items():
                pictures[_picture_name(game, label)] = pixels
            entries.append(dict(package=game, run=run,
                                build=dict(pins, pin=plan["buildPin"], recordedUtc=_stamp(path),
                                           dotnetSdk=build["dotnetSdk"])))
        except (KeyError, TypeError, ValueError, OSError) as exc:
            raise ValueError(f"{name}/{profile}: {exc}") from exc
    receipt = dict(schema=SCHEMA, scope="local-windows-x64-d3d12-installed-a", indexPin=expected,
                   oraclePin=index["oraclePin"], actionsPin=index["actionsPin"], projects=projects,
                   sdkPin=sdk, trustPin=trust, expectedUtc=max(_stamp(oracle_file), _stamp(actions_file)),
                   sealedUtc=sealed or datetime.now(timezone.utc).isoformat(),
                   entries=sorted(entries, key=lambda e: e["package"]["name"] + "-" + e["package"]["profile"]))
    _matrix(receipt)
    require(len(pictures) == 8, "duplicate application names")
    return canonical(receipt) + b"\n", pictures


def saved(directory, expected, archives=None):
    raw = read(directory / "receipt.json", pin(expected))
    receipt = parse(raw)
    _matrix(receipt)
    members = {"receipt.json": expected}
    for entry in receipt["entries"]:
        game = entry["package"]
        if archives is not None:
            identity, *_ = package(archives / game["archive"]["file"], game["archive"], game["name"],
                                   game["profile"], receipt["sdkPin"], receipt["trustPin"])
            require(identity == game, "packaged application differs from signed combination")
        for label in ("first", "valid"):
            members[_picture_name(game, label)] = pin(entry["run"]["pictures"][label]["pin"])
    require(len(members) == 9 and inventory(directory) == members, "incomplete or altered receipt")
    return raw


class _Once(argparse.Action):
    def __call__(self, parser, namespace, values, option_string=None):
        if getattr(namespace, self.dest, None) is not None:
            parser.error(f"duplicate option {option_string}")
        setattr(namespace, self.dest, values)


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    commands = parser.add_subparsers(dest="operation", required=True)
    for mode in ("create", "verify", "check"):
        sub = commands.add_parser(mode, allow_abbrev=False)
        if mode != "check":
            sub.add_argument("--index", type=Path, required=True, action=_Once)
            sub.add_argument("--pin", required=True, action=_Once)
        if mode != "create":
            sub.add_argument("--receipt", type=Path, required=True, action=_Once)
            sub.add_argument("--receipt-pin", required=True, action=_Once)
        if mode == "create":
            sub.add_argument("--out", type=Path, required=True, action=_Once)
        if mode == "check":
            sub.add_argument("--archives", type=Path, required=True, action=_Once)
    args = parser.parse_args(argv)
    if args.operation == "create":
        out = Path(os.path.abspath(args.out))
        require(not os.path.lexists(out) and out.resolve() == out, "choose a new output path")
        raw, pictures = collect(args.index, args.pin, output=out)
        out.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=out.parent, prefix=".receipt-") as temp:
            stage = Path(temp) / "receipt"
            stage.mkdir()
            for name, data in {**pictures, "receipt.json": raw}.items():
                (stage / name).write_bytes(data)
            saved(stage, sha(raw))
            stage.rename(out)
    elif args.operation == "verify":
        raw = saved(args.receipt, args.receipt_pin)
        rebuilt, _ = collect(args.index, args.pin, sealed=parse(raw)["sealedUtc"])
        require(raw == rebuilt, "archived proof differs from current source material")
    else:
        raw = saved(args.receipt, args.receipt_pin, args.archives)
    result = parse(raw)
    return dict(ok=True, operation=args.operation, pin=sha(raw), sealedUtc=result["sealedUtc"],
                projects=result["projects"], packages=len(result["entries"]), pictures=8,
                checkedLiveInputs=args.operation != "check")


if __name__ == "__main__":
    try:
        print(json.dumps(main(sys.argv[1:]), ensure_ascii=False))
    except (ValueError, OSError, KeyError, TypeError, IndexError, AttributeError, OverflowError,
            RuntimeError, EOFError, zlib.error, zipfile.BadZipFile) as error:
        print(json.dumps(dict(ok=False, reason=str(error)), ensure_ascii=False), file=sys.stderr)
        sys.exit(2)
