"""Export the recipient-side scripts and their existing image judges, never the release or evidence."""
import argparse
from io import BytesIO
from pathlib import Path
import sys
from zipfile import ZipFile, ZipInfo

sys.path.insert(0, str(Path(__file__).resolve().parent))
from receipt import HERE, PLAY, TOOLS, Release, digest, require

ROOT = PLAY.parents[1]
SOURCES = (
    "acceptance/desktop.py", "acceptance/frames.py", "acceptance/origins/starport.json",
    "desktop/receipt/receipt.py", "desktop/receipt/capture.py", "desktop/receipt/audit.py",
    "desktop/fall_pack/accounts.py", "desktop/fall_pack/battle.py", "desktop/port_pack/flights.py",
    "flow/player/verify_player.py", "flow/player_fall/course.py", "flow/player_fall/pixels.py",
    "flow/player_fall/review.py", "flow/player_port/review.py", "flow/player_port/scenarios.py",
    "flow/player_port/visual.py",
)


def tool_bytes(path):
    raw = path.read_bytes()
    return raw.replace(b"\r\n", b"\n") if path.suffix in (".py", ".md", ".json") else raw


def bundle(release, out):
    require(out.suffix.lower() == ".zip" and not any((p / ".git").exists() for p in out.parents)
            and not out.is_relative_to(release.source), "choose a new ZIP outside release and checkout")
    release.verify()
    sources = [PLAY / name for name in SOURCES]
    sources += [ROOT / "tests/library/platform/mobile_web" / name
                for name in ("check_screenshots.py", "verify_mobile.py")]
    sources += [ROOT / f"games/Starport/Assets/p/{slot:02}.png" for slot in (1, *range(7, 15))]
    data = {path.relative_to(ROOT).as_posix(): tool_bytes(path) for path in sources}
    data["README.md"] = tool_bytes(HERE / "README.md")
    with ZipFile(BytesIO(release.tools()[0])) as toolkit:
        data["GUIDE.md"] = toolkit.read(TOOLS + "/GUIDE.md")
    with ZipFile(out, "x") as z:
        for name in sorted(data):
            entry = ZipInfo(name)
            entry.create_system = 0
            entry.external_attr = 0x20
            # Stored entries are independent of the host zlib implementation.
            z.writestr(entry, data[name])
    with ZipFile(out) as z:
        require(z.namelist() == sorted(data) and all(z.read(k) == v for k, v in data.items()), "bad output")
    print(digest(out.read_bytes()))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("release", "pins", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    bundle(Release(args.release, args.pins), args.out.resolve())
