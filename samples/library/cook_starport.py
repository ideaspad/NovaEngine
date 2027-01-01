"""Cook Starport's p and q themes into a fresh external --out directory.

Override the game's Assets directory with --art. Each theme contains
00.png through 15.png in slot order. Slot 0 must be a
single opaque white pixel. Slot 1 also supplies the optional preview slice.
Use project.h for the game and <target>/<profile>/{p,q,pins.json} for export.
"""
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from cook_themes import main


if __name__ == "__main__":
    main("Starport", __doc__)
