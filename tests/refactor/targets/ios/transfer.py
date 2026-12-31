"""Read-only RFPORT-03 candidate transfer check. No signing, installation or execution."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import sys


_GROUPS = ("B", "BadSignature", "Missing", "Trial")
_LIMITS = {"Rule.dll": 4 << 20, "Eligibility.dll": 4 << 20, "manifest.json": 16384, "manifest.sig": 64}
_NAMES = {group: {name for name in _LIMITS if (group, name) != ("Missing", "Eligibility.dll")}
          for group in _GROUPS}
_FILES = {f"{group}/{name}" for group in _GROUPS for name in _NAMES[group]}
_PLAN_KEYS = {"mode", "target", "app", "runtime", "signed", "host", "binding", "content",
              "sdkBuildId", "modules", "manifests", "packages"}


class TransferError(ValueError):
    """The handoff or its pinned plan does not match the preparation contract."""


def _require(condition, message):
    if not condition:
        raise TransferError(message)


def _digest(data):
    return hashlib.sha256(data).hexdigest()


def _pin(value):
    return type(value) is str and re.fullmatch("[a-f0-9]{64}", value)


def _object(data, label):
    def unique(pairs):
        values = dict(pairs)
        _require(len(values) == len(pairs), f"{label}: duplicate JSON key")
        return values
    try:
        obj = json.loads(data.decode("utf-8"), object_pairs_hook=unique)
    except TransferError:
        raise
    except (ValueError, RecursionError):
        raise TransferError(f"{label}: invalid JSON") from None
    _require(type(obj) is dict, f"{label}: expected JSON object")
    return obj


def _stat(path, label, directory=False):
    info = path.lstat()
    linked = stat.S_ISLNK(info.st_mode) or (
        getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)
    _require(not linked, f"{label}: link or reparse point")
    if directory:
        _require(stat.S_ISDIR(info.st_mode), f"{label}: expected directory")
    else:
        _require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1, f"{label}: expected standalone file")
    return info


def _identity(info):
    return info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns, info.st_ctime_ns


def _read(path, label, limit):
    before = _stat(path, label)
    _require(0 < before.st_size <= limit, f"{label}: invalid size")
    with path.open("rb") as stream:
        _require(os.path.samestat(before, os.fstat(stream.fileno())), f"{label}: changed before read")
        data = stream.read(limit + 1)
    _require(len(data) == before.st_size and _identity(before) == _identity(_stat(path, label)),
             f"{label}: changed during read")
    return data, _identity(before)


def _directory(path, label, names):
    info = _stat(path, label, directory=True)
    actual = {entry.name for entry in path.iterdir()}
    missing = sorted(set(names) - actual)
    if missing:
        raise TransferError(f"{label}: missing {missing[0]}")
    extra = sorted(actual - set(names))
    if extra:
        raise TransferError(f"{label}: unexpected {extra[0]!r}")
    return _identity(info)


def _plan(path, pin, mode):
    _require(_pin(pin), "expected a lower-case SHA-256 plan pin")
    raw, _ = _read(path, "plan", 65536)
    _require(_digest(raw) == pin, "plan pin mismatch")
    plan = _object(raw, "plan")
    _require(set(plan) == _PLAN_KEYS, "unexpected plan fields")
    _require(mode in ("host", "mac") and plan["mode"] == mode, "wrong preparation mode")
    if mode == "mac":
        _require(plan["target"] == "ios-arm64" and plan["signed"] is True, "signed iOS plan required")
        _require(type(plan["app"]) is str and
                 re.fullmatch(r"[a-zA-Z0-9-]+(?:\.[a-zA-Z0-9-]+)+", plan["app"]), "invalid bundle ID")
    else:
        _require(plan["target"] == "win-x64" and plan["app"] == "host" and plan["signed"] is False,
                 "Windows preparation plan required")
    _require(type(plan["runtime"]) is str and re.fullmatch(r"11\.0\.[0-9]+", plan["runtime"]),
             "unexpected runtime")
    for key, names in (("modules", {"A", "B"}), ("manifests", {"Trial", "B"}), ("packages", _FILES)):
        values = plan[key]
        _require(type(values) is dict and set(values) == names, f"unexpected plan {key}")
        _require(all(_pin(value) for value in values.values()), f"invalid digest in plan {key}")
    _require(all(_pin(plan[k]) for k in ("host", "binding", "content", "sdkBuildId")), "invalid identity")
    _require(plan["modules"]["A"] != plan["modules"]["B"] and
             plan["manifests"]["Trial"] != plan["manifests"]["B"], "release identities collide")
    return plan


def _check_manifest(fields, group, plan):
    # The business application is always "reward". The iOS bundle ID is a separate plan field.
    version = "Trial" if group == "Trial" else "B"
    files = plan["packages"]
    _require(files[f"{group}/manifest.json"] == plan["manifests"][version],
             f"{group}: wrong manifest identity")
    expected = {key: plan[key] for key in ("target", "runtime", "host", "binding", "content")}
    expected.update(format="nova-reward/1", app="reward", version=version, entry="Business.Reward",
                    requiredFields="points:int32", module=plan["modules"]["B"],
                    eligibility=files["B/Eligibility.dll"])
    _require(fields == expected, f"{group}: manifest does not match the plan")
    _require(files[f"{group}/Rule.dll"] == expected["module"], f"{group}: wrong rule")
    if group != "Missing":
        _require(files[f"{group}/Eligibility.dll"] == expected["eligibility"],
                 f"{group}: wrong dependency")


def verify(plan_path: Path, plan_pin: str, candidates: Path, mode: str) -> dict:
    """Compare an explicit, quiescent Candidates tree with an independently pinned expected.json."""
    plan = _plan(plan_path, plan_pin, mode)
    _require(candidates.name == "Candidates", "select the exact Candidates directory")
    directories = [(candidates, "Candidates", _GROUPS)]
    directories.extend((candidates / group, group, _NAMES[group]) for group in _GROUPS)
    before = [_directory(*args) for args in directories]
    observed, identities = {}, {}
    for group in _GROUPS:
        for name in sorted(_NAMES[group]):
            rel = f"{group}/{name}"
            data, identities[rel] = _read(candidates / group / name, rel, _LIMITS[name])
            observed[rel] = _digest(data)
            _require(observed[rel] == plan["packages"][rel], f"{rel}: digest mismatch")
            if name == "manifest.json":
                _check_manifest(_object(data, rel), group, plan)
            elif name == "manifest.sig":
                _require(len(data) == 64 and (data == bytes(64)) == (group == "BadSignature"),
                         f"{rel}: unexpected signature fixture")
    _require(observed["B/manifest.sig"] == observed["Missing/manifest.sig"] and
             observed["B/manifest.sig"] != observed["Trial/manifest.sig"], "wrong signature fixtures")
    _require(before == [_directory(*args) for args in directories], "directory changed during check")
    for rel, identity in identities.items():
        _require(_identity(_stat(candidates / rel, rel)) == identity, f"{rel}: changed during check")
    return dict(task="RFPORT-03-TRANSFER", status="matched_files_offline_only", mode=mode,
                target=plan["target"], planPin=plan_pin, fileCount=len(observed), packages=observed,
                signatureVerified=False, deviceExecution="not_run", interpreterExecution="not_run",
                distributionApproved=False)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--mode", choices=("host", "mac"), required=True)
    parser.add_argument("--plan", nargs=2, metavar=("EXPECTED_JSON", "SHA256"), required=True)
    parser.add_argument("--candidates", type=Path, required=True)
    args = parser.parse_args(argv)
    try:
        report = verify(Path(args.plan[0]), args.plan[1], args.candidates, args.mode)
    except (TransferError, OSError) as exc:
        print(f"transfer rejected: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(report, sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
