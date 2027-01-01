"""Cook Starfall's two themes for Nova LIB, then verify the copied deliveries.

Use a fresh external output directory. Assemble the game with project.h.
Each target/profile has p and q for --base and --alternate and both
delivery pins in pins.json. Content builds do not compile the game.
"""
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from cook_themes import main


if __name__ == "__main__":
    main("Starfall", __doc__)
