"""Cook Starport's p and q themes from --art into a fresh --out directory.

Each theme contains 00.png through 15.png in slot order. Slot 0 must be a
single opaque white pixel. Slot 1 also supplies the optional preview slice.
Use project.h for the game and <target>/<profile>/{p,q,pins.json} for export.
"""
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from cook_themes import Theme, main


if __name__ == "__main__":
    names = tuple(f"{index:02d}" for index in range(16))
    main(Theme("starport", names, 0x57A2700000000001, "57a2700000000100"), HERE.parents[1] / "games/Starport/Assets", __doc__)
