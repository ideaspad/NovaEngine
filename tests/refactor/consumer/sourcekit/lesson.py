"""Copy an unbuilt StarlightCode export and apply the two edits in its guide.

The caller authenticates the extracted SDK against the approved export manifest.
This step neither compiles nor runs it. --sequence adds test inputs only to the
new copy, leaving the ordinary exercise's replay and original project intact.
"""

import argparse
from hashlib import sha256
import importlib.util
from pathlib import Path


spec = importlib.util.spec_from_file_location("starlight_export", Path(__file__).with_name("export.py"))
export = importlib.util.module_from_spec(spec)
spec.loader.exec_module(export)
run = export.run

_EDITS = {
    "Shop.cs": ("if (!accepted) return false;",
                "if (!accepted || (card == Right && !Left.Claimed)) return false;"),
    "Play.cs": ('feedback = "领取失败，点击卡片可重试";',
                'feedback = accepted && right && !shop.Left.Claimed ? "请先领取左卡" : "领取失败，点击卡片可重试";'),
}

# Same mode and game throughout. Publish each press before releasing. For
# each successful claim the birth draw precedes the 125 ms and 500 ms samples.
_SEQUENCE = b"""            Send(Down, 224, y);
            Save("leftDown");
            Send(Up, 224, y);
            Draw(panel, 0, false);
            Save("left", 125_000);
            Save("leftEnd", 375_000);
            Send(Down);
            Save("rightDown");
            Send(Up);
            Draw(panel, 0, false);
            Save("right", 125_000);
            Save("rightEnd", 375_000);
            Send(Down);
            Save("repeatDown");
            Send(Up);
            Save("repeat");
"""


def render(root: Path, sequence: bool = False) -> dict[str, bytes]:
    """Return only the two changed files, preserving all other source bytes."""
    run.require(type(sequence) is bool, "sequence must be boolean")
    edited = {}
    for name, (old, new) in _EDITS.items():
        source = export.checked(root / name, run.digest(export.GAME / name))
        run.require(source.count(old.encode()) == 1, f"expected one guide edit in {name}")
        edited[name] = source.replace(old.encode(), new.encode())
    if sequence:
        play = edited["Play.cs"]
        newline = b"\r\n" if b"\r\n" in play else b"\n"
        end = b'            Save("expired", 375_000);' + newline
        reset = b"            Send(KeyDown, (int)Reset, 0);"
        run.require(play.count(end + reset) == 1, "expected the original pre-reset replay")
        extra = _SEQUENCE.replace(b"\n", newline)
        edited["Play.cs"] = play.replace(end + reset, end + extra + reset)
    return edited


def _inventory(root):
    pins = run.inventory(root)
    run.require(len(pins) == 45 and pins.keys() == export.names(), "expected an unbuilt source kit")
    directories = {path.relative_to(root).as_posix() for path in root.rglob("*") if path.is_dir()}
    parents = {parent.as_posix() for name in pins for parent in Path(name).parents if parent != Path(".")}
    run.require(directories == parents, "unexpected source kit directory")
    # Reuse the exporter's check of the explicit Compile list and all 15 files.
    export.game_files({export.portable.GAME + name: pin for name, pin in pins.items()
                       if name.endswith((".csproj", ".cs"))})
    for name, data in export.local_files().items():
        run.require(pins[name] == sha256(data).hexdigest(), f"changed project setup: {name}")
    project = {name: pins["project/" + name] for name in run.PROJECT}
    run.require(sha256(run.encode(project)).hexdigest() == export.portable.PROJECT, "expected original project A")
    empty = sha256(b"").hexdigest()
    run.require(all(pins["sdk/" + name] != empty for name in export.DLLS), "empty SDK file")
    return pins


def make(root: Path, out: Path, *, sequence: bool = False) -> None:
    """Create a fresh external exercise. Never modify the extracted project."""
    root = root.absolute()
    run.require(not root.is_relative_to(run.ROOT), "use an extracted external project")
    run.require(out.absolute() == out.resolve(), "expected a direct output path")
    original = _inventory(root)
    edited = render(root, sequence)
    # Complete source checks before creating the destination. Never copy a
    # new directory member or let a later edit change a partially copied kit.
    files = {name: export.checked(root / name, digest) for name, digest in original.items()}
    run.require(_inventory(root) == original, "input changed during preparation")
    target = run.output(out, root)
    for name, source in files.items():
        path = target / name
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("xb") as stream:
            stream.write(edited.get(name, source))
    expected = original | {name: sha256(data).hexdigest() for name, data in edited.items()}
    run.require(run.inventory(target) == expected, "unexpected exercise output")
    run.require(_inventory(root) == original, "input changed during copy")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--sequence", action="store_true")
    options = parser.parse_args()
    try:
        make(options.project, options.out, sequence=options.sequence)
    except (ValueError, OSError) as error:
        parser.error(str(error))
