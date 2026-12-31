"""Export seven cumulative, valid edits from an unmodified StarlightShop project."""

import argparse
import importlib.util
import os
from pathlib import Path
import stat


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
# The parent consumer also has a project.py. Load the local save plan by path.
spec = importlib.util.spec_from_file_location("reopen_project", HERE / "project.py")
project = importlib.util.module_from_spec(spec)
spec.loader.exec_module(project)

PROFILES = {
    "initial": "00-original",
    "scene": "01-scene",
    "prefab": "02-prefab",
    "label": "03-ui-text",
    "width": "04-ui-width",
    "vfx": "05-vfx",
    "scoped": "06-keep-progress",
}
FILES = ("scene.json", "sword.json", "panel.json", "stars.json")


def _read(source):
    files = {}
    for folder in (source, source / "art", source / "assets"):
        for path in folder.iterdir():
            info = path.lstat()
            if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
                raise ValueError(f"indirect source: {path}")
            if stat.S_ISDIR(info.st_mode) and folder == source and path.name in ("art", "assets"):
                continue
            if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
                raise ValueError(f"unexpected source entry: {path}")
            files[path.relative_to(source).as_posix()] = path.read_bytes()
    return files


def example_files(original):
    """Relative output names and original JSON bytes, excluding invalid trials."""
    edits = project.variants(original)
    current = original.copy()
    result = {}
    for step in project.STEPS:
        if step in edits:
            current.update(edits[step])
        if step in PROFILES:
            for name in FILES:
                result[f"{PROFILES[step]}/{name}"] = current[f"assets/{name}"]
    if current != original or len(result) != 28:
        raise ValueError("incomplete save plan")
    return result


def export(source, out):
    source = source.resolve(strict=True)
    destination = out.resolve()
    if (os.path.lexists(out) or not source.is_dir()
            or destination.is_relative_to(source) or destination.is_relative_to(ROOT)):
        raise ValueError("use a new directory outside the project and repository")
    files = example_files(_read(source))
    destination.mkdir(parents=True)
    for name, raw in files.items():
        path = destination / name
        path.parent.mkdir(exist_ok=True)
        with path.open("xb") as stream:
            stream.write(raw)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        export(args.project, args.out)
    except (OSError, ValueError) as error:
        parser.error(str(error))
