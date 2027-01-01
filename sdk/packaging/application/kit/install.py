"""Install one pinned SDK into a fresh prefix. Do not execute code from the archive."""
from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import stat
import sys
import tempfile
import zipfile


HERE = Path(__file__).absolute().parent
sys.path.insert(0, str(HERE))
try:
    import verify as v
finally:
    del sys.path[:1]


def members(stream):
    """Reject alternate spellings and file/directory conflicts before opening output files."""
    result, known = [], {}
    for entry in stream.infolist():
        parts = entry.orig_filename.split("/")
        v.require(len(parts) >= 2 and parts[0] == v.FOLDER and entry.orig_filename == entry.filename
                  and entry.file_size > 0 and stat.S_ISREG(entry.external_attr >> 16),
                  f"unexpected ZIP member: {entry.orig_filename!r}")
        parent = ()
        for index, name in enumerate(parts[1:], 2):
            parent += (v.valid_part(name),)
            folder = index < len(parts)
            if parent in known:
                v.require(folder and known[parent] == (name, True), f"conflicting ZIP names: {entry.filename}")
            known[parent] = (name, folder)
        result.append((entry, Path(*parts[1:])))
    v.require((v.MANIFEST,) in known, "missing SDK manifest")
    return result


def install(archive, archive_pin, sdk_pin, out):
    v.check_pin(archive_pin)
    v.check_pin(sdk_pin)
    archive = v.location(archive)
    dest = v.destination(out)
    v.require(v.digest(archive) == archive_pin, f"wrong archive SHA-256: {archive}")
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as temp:
        stage = Path(temp) / v.FOLDER
        try:
            with zipfile.ZipFile(archive) as stream:
                for entry, name in members(stream):
                    target = stage / name
                    target.parent.mkdir(parents=True, exist_ok=True)
                    with stream.open(entry) as src, target.open("xb") as dst:
                        shutil.copyfileobj(src, dst)
        except (zipfile.BadZipFile, RuntimeError) as error:
            raise ValueError(f"unreadable SDK archive: {error}") from error
        receipt = v.verify(stage, sdk_pin)
        v.require(v.digest(archive) == archive_pin and v.destination(out) == dest, "archive or output changed")
        stage.rename(dest)
    return receipt


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("archive", "out", "archive-pin", "sdk-pin"):
        parser.add_argument("--" + name, required=True, action=v.Once, type=str if name.endswith("pin") else Path)
    args = parser.parse_args()
    return install(args.archive, args.archive_pin, args.sdk_pin, args.out)


if __name__ == "__main__":
    raise SystemExit(v.cli(main))
