"""SPEC-012 PLPAIR. Preserve the pre-migration draw slots through V05 preparation."""
import json
from pathlib import Path
import re
import sys
from tempfile import TemporaryDirectory
import unittest


ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools/project_builder"), str(ROOT / "tools/asset_baker")]
try:
    from nova_builder import game_content
    from nova_builder.managed_game import load_project
finally:
    del sys.path[:2]


class TextureSlots(unittest.TestCase):
    def check_game(self, name, orientation, first, preview, slots):
        game = load_project(ROOT / "games" / name)
        self.assertEqual(game.orientation, orientation)
        self.assertEqual(game_content.THEMES, ("p", "q"))
        header = game_content.texture_header(game)
        # Read the bridge in draw order. Its numeric IDs alone survive a slot swap.
        text = header.decode("ascii")
        self.assertRegex(text, rf"#define\s+NOVA_GAME_TEXTURE\s+0x{first:016x}ULL\b")
        ids = re.findall(r"\{\s*0x([0-9a-f]{16})ULL,", text)
        self.assertEqual(ids, [f"{first + i:016x}" for i in range(len(slots))])
        with TemporaryDirectory() as temp:
            self.assertFalse(Path(temp).resolve().is_relative_to(ROOT))
            for theme in game_content.THEMES:
                dest = Path(temp) / theme
                # Stop before cooking targets. The bridge body is opaque to this stage.
                game_content._source(game, game.art / theme, dest, header, b"")
                art = dest / "art"
                for index, slot in enumerate(slots):
                    with self.subTest(game=name, theme=theme, index=index, texture=slot):
                        meta = json.loads((art / f"{slot}.png.meta").read_bytes())
                        self.assertEqual((meta["guid"], meta["key"]),
                                         (ids[index], f"{name.lower()}:art/{slot}"))
                        if index == 1:
                            self.assertIn("1", [s["localId"] for s in meta["import"]["slices"]])
                prefab = json.loads((art / "preview.json").read_bytes())
                self.assertEqual((prefab["guid"], prefab["key"]), (preview, f"{name.lower()}:hangar/preview"))
                self.assertEqual(prefab["nodes"][0]["image"], {"guid": ids[1], "localId": "1"})

    # The old cook_starfall / cook_starport tables are independent of today's manifests.
    def test_starfall(self):
        names = "white ship gem rock drone spark sky title start won lost retry pause resume heart paused"
        self.check_game("Starfall", "landscape", 0x5FA1100000000001, "5fa1100000000100", names.split())

    def test_starport(self):
        # starport_art.bake order: white, dusk, planet, runway, rocket, jet, spark,
        # title EN/ZH, switch ZH/EN, LAUNCH, LAND, 升空, 降落, spare button.
        self.check_game("Starport", "portrait", 0x57A2700000000001, "57a2700000000100",
                        [f"{i:02d}" for i in range(16)])


if __name__ == "__main__":
    unittest.main()
