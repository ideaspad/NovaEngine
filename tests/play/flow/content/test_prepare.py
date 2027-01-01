"""Fast contract checks. The actual .NET reader matrix is separate in prove.py."""
from __future__ import annotations

import importlib.util
import os
from pathlib import Path
import tempfile
import unittest


TOOL = Path(__file__).resolve().parents[4] / "sdk/packaging/application/content/prepare.py"
SPEC = importlib.util.spec_from_file_location("application_content", TOOL)
content = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(content)
PROOF = importlib.util.spec_from_file_location("content_proof", Path(__file__).with_name("prove.py"))
proof = importlib.util.module_from_spec(PROOF)
PROOF.loader.exec_module(proof)


def save(path, doc):
    path.write_bytes(content.canonical(doc))
    return content.digest(path)


class ContentTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)

    def test_pinned_component_does_not_consume_an_unlisted_tool(self):
        (self.root / "tool.py").write_text("print(1)")
        tag = self.root / "example.json"
        token = save(tag, dict(files=content.inventory(self.root)))
        content.component(self.root, tag.name, token)
        (self.root / "extra.py").write_text("print(1)")
        with self.assertRaisesRegex(ValueError, "component changed"):
            content.component(self.root, tag.name, token)

    def test_unexpected_pin_is_refused_before_reading_files(self):
        tag = self.root / "example.json"
        tag.write_text("not-json")
        with self.assertRaisesRegex(ValueError, "pin mismatch"):
            content.component(self.root, tag.name, "0" * 64)

    def test_application_proof_requires_a_separate_build_pin(self):
        (self.root / "build.json").write_text("unverified content")
        with self.assertRaisesRegex(ValueError, "independent build pin"):
            proof.released([self.root], [])
        with self.assertRaisesRegex(ValueError, "unexpected build"):
            proof.released([self.root], ["0" * 64])

    def test_hardlink_is_not_an_independent_input(self):
        item = self.root / "primary"
        item.write_bytes(b"x")
        os.link(item, self.root / "other")
        with self.assertRaisesRegex(ValueError, "single-link"):
            content.inventory(self.root)

    def art(self):
        project = dict(namespace="tiny", textures=dict(firstGuid="0000000000000009", slots=["a", "b"]))
        packs = {}
        for group in ("startup", "onDemand"):
            path = self.root / (group + ".pack")
            path.write_bytes(group.encode())
            packs[group] = dict(file=path.name, sha256=content.digest(path), size=path.stat().st_size)
        assets = {f"{index:016x}": dict(type="Texture", pack="startup", key="tiny:art/" + name)
                  for index, name in enumerate(("a", "b"), 9)}
        tag = save(self.root / "catalog.json", dict(schema="nova.library.catalog", assets=assets,
                                                    target="windows", compatibility="x"))
        delivery = dict(schema="nova.library.delivery.v1", profile="shipping", target="windows", linked=False,
                        compatibility="x", catalog=dict(file="catalog.json", sha256=tag),
                        contentRevision=tag, packs=packs)
        return project, delivery

    def test_slot_order_cannot_be_inferred_from_file_names(self):
        project, data = self.art()
        pin = save(self.root / "delivery.json", data)
        self.assertEqual(content.texture_pack(self.root, pin, project), "x")
        project["textures"]["slots"].reverse()
        with self.assertRaisesRegex(ValueError, "binding: b"):
            content.texture_pack(self.root, pin, project)

    def test_pack_requires_shipping(self):
        project, data = self.art()
        data["profile"] = "development"
        pin = save(self.root / "delivery.json", data)
        with self.assertRaisesRegex(ValueError, "wrong texture profile"):
            content.texture_pack(self.root, pin, project)

    def test_no_source_pictures_in_a_delivery(self):
        project, data = self.art()
        pin = save(self.root / "delivery.json", data)
        (self.root / "a.png").write_bytes(b"not packaged")
        with self.assertRaisesRegex(ValueError, "delivery changed"):
            content.texture_pack(self.root, pin, project)

    def test_shipped_texture_bytes_are_bound_even_when_size_is_identical(self):
        project, data = self.art()
        pin = save(self.root / "delivery.json", data)
        (self.root / "startup.pack").write_bytes(b"STARTUP")
        with self.assertRaisesRegex(ValueError, "delivery changed"):
            content.texture_pack(self.root, pin, project)
        (self.root / "startup.pack").write_bytes(b"startup")
        self.assertEqual(content.texture_pack(self.root, pin, project), "x")

    def test_cross_profile_or_project_session_rejected_before_copy(self):
        session = self.root / "session"
        presentation = self.root / "presentation"
        session.mkdir()
        presentation.mkdir()
        common = dict(profile="preview", namespace="tiny", digest="t")
        tag = save(session / "session.json", dict(schema="nova.scene.client.v1", **common))
        libraries = save(presentation / "presentation.json", dict(schema="nova.presentation.v1",
                         sessionPin=tag, runtimePin="r", **common))
        for profile, project, runtime in (("pack", "tiny", "r"), ("preview", "other", "r"),
                                          ("preview", "tiny", "another")):
            with self.subTest(profile=profile, project=project, runtime=runtime):
                with self.assertRaisesRegex(ValueError, "profile mismatch"):
                    content.assemble(self.root, profile, project, tag, libraries, runtime)
                self.assertFalse((self.root / "app").exists())

    def test_preview_keeps_only_the_generated_declaration_difference(self):
        source = self.root / "Application/Project"
        copy = self.root / "app/project"
        for directory in source, copy:
            directory.mkdir(parents=True)
            save(directory / "scene.json", {"flight": 1})
        save(source / "nova.project.json", dict(namespace="tiny"))
        inputs = dict(project=content.inventory(source))
        token = save(copy / "types.json", dict(columns=[]))
        save(copy / "nova.project.json", dict(namespace="tiny",
             declarations=dict(path="types.json", sha256=token, version=1)))
        content.verify_sources(self.root, self.root, inputs, dict(digest=token))
        save(copy / "scene.json", {"flight": 2})
        with self.assertRaisesRegex(ValueError, "inputs changed"):
            content.verify_sources(self.root, self.root, inputs, dict(digest=token))


if __name__ == "__main__":
    unittest.main()
