"""Install the optional C# scene sources under a fresh, relocatable prefix."""
import argparse
import os
from pathlib import Path
import re
import sys
import tempfile
from xml.etree import ElementTree

PROPS = "Nova.Scene.props"
SOURCE = "Nova.Scene.cs"
INCLUDE = re.compile(r"\$\(MSBuildThisFileDirectory\)([A-Za-z_][A-Za-z0-9_.]*\.cs)")


def _package(source: Path) -> dict[str, bytes]:
    # The explicit Compile items also serve as the package file list. Never
    # sweep neighbouring C# files into a project or depend on its working path.
    def read(name: str) -> bytes:
        path = source / name
        if path.is_symlink() or path.resolve().parent != source:
            raise ValueError(f"expected a local file for {name}")
        return path.read_bytes()

    files = {PROPS: read(PROPS)}
    project = ElementTree.fromstring(files[PROPS])
    if project.tag != "Project" or project.find(".//Import") is not None:
        raise ValueError(f"{PROPS} must be a self-contained MSBuild project")
    seen = set()
    for item in project.iter("Compile"):
        include = item.get("Include", "")
        match = INCLUDE.fullmatch(include)
        if not match:
            raise ValueError(f"{PROPS} requires an explicit sibling source, got {include!r}")
        name = match[1]
        if name.casefold() in seen:
            raise ValueError(f"{PROPS} lists {name} more than once")
        seen.add(name.casefold())
        files[name] = read(name)
    if SOURCE not in files:
        raise ValueError(f"{PROPS} must include {SOURCE}")
    return files


def install(prefix: Path) -> Path:
    """Publish one complete source package. Return the project's import path."""
    if os.path.lexists(prefix):
        raise FileExistsError(f"prefix already exists: {prefix}")
    files = _package(Path(__file__).resolve().parent)
    prefix.parent.mkdir(parents=True, exist_ok=True)
    relative = Path("share/NovaScene")
    with tempfile.TemporaryDirectory(dir=prefix.parent) as temporary:
        stage = Path(temporary) / "package"
        (stage / relative).mkdir(parents=True)
        for name, data in files.items():
            (stage / relative / name).write_bytes(data)
        stage.rename(prefix)
    return prefix / relative / PROPS


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", required=True, type=Path, help="new directory for this SDK")
    args = parser.parse_args()
    try:
        print(install(args.prefix))
    except (OSError, ValueError, ElementTree.ParseError) as error:
        print(f"NovaScene: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
