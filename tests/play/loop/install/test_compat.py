"""Verify the exact project SDK upgrade boundary before issuing a runtime."""
from copy import deepcopy
from hashlib import sha256
from pathlib import Path
import sys
import unittest


ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT))
try:
    from sdk.packaging.runtime import install
    from tools.binding_generator import project_sdk
finally:
    sys.path.pop(0)


SCENE = "Nova.Scene.dll"
STORE = "share/NovaAssets/SourceStore.cs"


def baseline():
    paths = {SCENE, "Nova.Language.dll", *project_sdk.CHECKER, *project_sdk.TOOLS}
    for folder, files in project_sdk.PACKAGES.items():
        paths.update(f"share/{folder}/{file}" for file in files)
    return dict(schema=project_sdk.SCHEMA, tools=True, dotnet=project_sdk.VERSION, sourcePin="1" * 64,
                languageBuildId="2" * 64, files={path: sha256(path.encode()).hexdigest() for path in paths})


class Upgrade(unittest.TestCase):
    def test_baseline_scene_only_store_only_and_both(self):
        old = baseline()
        for changes in ((), (SCENE,), (STORE,), (SCENE, STORE)):
            with self.subTest(changes=changes):
                new = deepcopy(old)
                for path in changes:
                    new["files"][path] = "3" * 64
                before = deepcopy(new)
                install._compatible(old, new)
                self.assertEqual(old, baseline())
                self.assertEqual(new, before)

    def test_all_other_file_changes_still_fail(self):
        old = baseline()
        self.assertIn("share/NovaAssets/PreviewLoader.cs", old["files"])
        for path in sorted(old["files"].keys() - {SCENE, STORE}):
            with self.subTest(path=path):
                new = deepcopy(old)
                new["files"].update({SCENE: "3" * 64, STORE: "4" * 64, path: "5" * 64})
                with self.assertRaises(ValueError) as error:
                    install._compatible(old, new)
                self.assertIn(path, str(error.exception))

    def test_missing_and_additional_inputs(self):
        for path in (STORE, SCENE, "share/NovaAssets/PreviewLoader.cs"):
            for side in (0, 1):
                pair = [baseline(), baseline()]
                del pair[side]["files"][path]
                with self.subTest(path=path, side=side), self.assertRaises(ValueError):
                    install._compatible(*pair)
        new = baseline()
        new["files"]["share/NovaAssets/New.cs"] = "6" * 64
        with self.assertRaisesRegex(ValueError, "New[.]cs"):
            install._compatible(baseline(), new)

    def test_release_identity_remains_pinned(self):
        for field in ("tools", "dotnet", "languageBuildId", "sourcePin", "schema"):
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, field):
                install._compatible(baseline(), dict(baseline(), **{field: None}))


if __name__ == "__main__":
    unittest.main()
