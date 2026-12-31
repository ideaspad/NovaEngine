"""Cook Starfall's two themes for Nova LIB, then verify the copied deliveries.

Use a fresh output directory. Copy project.h into the game's source tree.
Each target/profile has p and q for --base and --alternate and both
delivery pins in pins.json. Content builds do not compile the game.
"""
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from cook_themes import Theme, main


# Slot order is part of the game's draw contract. IDs survive theme switches.
TEXTURES = (
    "white", "ship", "gem", "rock", "drone", "spark", "sky", "title",
    "start", "won", "lost", "retry", "pause", "resume", "heart", "paused",
)

if __name__ == "__main__":
    main(Theme("starfall", TEXTURES, 0x5FA1100000000001, "5fa1100000000100"), HERE.parents[1] / "games/Starfall/Assets", __doc__)
