"""Fast contract checks. The actual .NET reader matrix is separate in prove.py."""
from __future__ import annotations

import importlib.util
import os
from pathlib import Path
import tempfile
import unittest
from xml.etree import ElementTree as xml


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

    def test_player_project_reuses_reader_references_without_the_cli(self):
        template = TOOL.parents[2] / "authoring/SceneClient/SceneClient.csproj"
        raw = template.read_bytes()
        player = xml.fromstring(content.player_template(raw))
        self.assertEqual(player.findtext("PropertyGroup/OutputType"), "Library")
        self.assertEqual(player.findtext("PropertyGroup/Profile"), "pack")
        self.assertEqual([row.attrib for row in player.iter("Compile")], [{"Include": "ProjectScene.cs"}])
        self.assertEqual(xml.tostring(player.find("ItemGroup/Reference")),
                         xml.tostring(xml.fromstring(raw).find("ItemGroup/Reference")))
        self.assertNotIn(b"Program.cs", xml.tostring(player))
        self.assertEqual(template.read_bytes(), raw)

    def test_player_template_fails_closed_on_ambiguous_inputs(self):
        template = TOOL.parents[2] / "authoring/SceneClient/SceneClient.csproj"
        raw = template.read_bytes()
        for bad in (b"<bad", raw.replace(b"Program.cs", b"Other.cs"),
                    raw.replace(b"Program.cs", b"Program.cs;More.cs"),
                    raw.replace(b"<Compile ", b'<Compile Include="Other.cs" /><Compile '),
                    raw.replace(b"== 'pack'", b"== 'preview'"),
                    raw.replace(b">Exe<", b">Library<"),
                    raw.replace(b"<OutputType>", b"<Profile>preview</Profile><OutputType>")):
            with self.subTest(raw=bad[:80]), self.assertRaisesRegex(ValueError, "scene reader project"):
                content.player_template(bad)

    def player_session(self):
        session = self.root / "session"
        shown = self.root / "presentation"
        for folder in (session / "client", session / "delivery", shown):
            folder.mkdir(parents=True)
        for key in ("Game.Types", "Game.Factory", "SceneClient", "Nova.Language", "Nova.Scene",
                    "Nova.Assets", "Nova.SceneAssets"):
            (session / "client" / (key + ".dll")).write_text(key)
        for key in ("Nova.Ui", "Nova.Effects", "Nova.Composition"):
            (shown / (key + ".dll")).write_text(key)
        for suffix in ("deps", "runtimeconfig"):
            save(session / "client" / f"SceneClient.{suffix}.json", {})
        libs = content.inventory(session / "client")
        common = dict(profile="pack", namespace="fixture", digest="schema")
        build = libs["Game.Factory.dll"]
        revision = save(session / "delivery/catalog.json", dict(profile="shipping", namespace="fixture",
                        target="windows", declarations=dict(sha256="schema"), buildId=build))
        live = save(session / "session.json", dict(schema="nova.scene.client.v1", **common,
                    files=dict(client=libs, delivery=content.inventory(session / "delivery")),
                    contentRevision=revision, buildId=build))
        pub = save(shown / "presentation.json", dict(schema="nova.presentation.v1", **common, runtimePin="sdk",
                   sessionPin=live, assetsPin=libs["Nova.Assets.dll"], scenePin=libs["Nova.Scene.dll"],
                   files=content.inventory(shown)))
        return (self.root, "pack", "fixture", live, pub, "sdk"), common, libs

    def test_only_pack_client_differs_from_the_original_session(self):
        args, common, libs = self.player_session()
        original = content.inventory(self.root / "session")
        result = content.assemble(*args, pack_reader=lambda checked: b"reader" if checked == libs else None)
        self.assertEqual(content.inventory(self.root / "session"), original)
        self.assertEqual(result["client"], content.inventory(self.root / "client"))
        self.assertEqual(len(result["client"]), 10)
        self.assertEqual((self.root / "client/SceneClient.dll").read_bytes(), b"reader")
        metadata = {**common, **result}
        self.assertTrue(proof.separate_reader(self.root, metadata, required=True))
        metadata["client"]["SceneClient.dll"] = libs["SceneClient.dll"]
        self.assertFalse(proof.separate_reader(self.root, metadata))
        with self.assertRaisesRegex(ValueError, "authoring CLI"):
            proof.separate_reader(self.root, metadata, required=True)
        metadata["client"]["Game.Factory.dll"] = "wrong"
        with self.assertRaisesRegex(ValueError, "scene dependencies"):
            proof.separate_reader(self.root, metadata)

    def test_pack_never_falls_back_to_the_cli(self):
        args, _, _ = self.player_session()
        with self.assertRaisesRegex(ValueError, "separate library"):
            content.assemble(*args, pack_reader=lambda checked: b"SceneClient")
        self.assertFalse((self.root / "client/SceneClient.dll").exists())

    def test_changed_session_rejected_before_player_compilation(self):
        args, _, _ = self.player_session()
        (self.root / "session/client/Game.Types.dll").write_bytes(b"another game")
        with self.assertRaisesRegex(ValueError, "scene reader mismatch"):
            content.assemble(*args, pack_reader=lambda checked: self.fail("compiled an unverified session"))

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
