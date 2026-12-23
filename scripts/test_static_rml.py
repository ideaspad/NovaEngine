"""Conservative registry selection. No upstream installation is required for these tests."""
import importlib.util
from pathlib import Path
import re
import tempfile
import unittest
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("static_rml", ROOT / "cmake/static_rml.py")
profile = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(profile)


def elements(markup, *, declared=(), styles=""):
    return profile.requirements(f"<rml><head/><body>{markup}</body></rml>", styles, "hud.rcss", declared)


class StaticHud(unittest.TestCase):
    def test_closed_app_pin_includes_script_and_build_inputs(self):
        folder = ROOT / "tests/wasm_budget_2d"
        caller = (folder / "HudFactory.cmake").read_text()
        files = [p for p in folder.iterdir() if p.suffix in (".cpp", ".hpp", ".das") or p.name == "CMakeLists.txt"]
        self.assertEqual(profile.closure_digest(files), re.search(r"PIN ([0-9a-f]{64})", caller)[1])
        app = (folder / "budget_app.cpp").read_text()
        markup = profile.literal(app, "kHudRml")
        self.assertIn("负载测量", markup)
        self.assertEqual(markup.count("data-event-click"), 2)
        self.assertEqual(profile.requirements(markup, profile.literal(app, "kHudRcss"), "hud.rcss"), set())

    def test_declared_and_found_requirements_are_additive(self):
        self.assertEqual(elements('<img src="foo.png"/>'), {"img"})
        self.assertEqual(elements("<handle/>", declared=["img"]), {"handle", "img"})
        self.assertEqual(elements("<div>{{ text }}</div>", declared=["handle"]), {"handle"})
        with self.assertRaises(ValueError):
            elements("", declared=["unknown"])

    def test_dynamic_markup_and_uncertain_lexical_forms_require_full_factory(self):
        for snippet in (
            '<div data-rml="markup"/>', '<div data-rml-x="expression"/>', '<div data-for="item : rows"/>',
            '<div data-attr-src="foo"/>', '<div data-class-active="enabled"/>', '<div Data-Rml="html"/>',
            '<script/>', '<template/>', '<div id="{{ target }}"/>', '<link type="text/rcss" href="extra.rcss"/>',
            '<div onclick="createNode()"/>', '<input/>', '<IMG/>', '<unknown/>', '<div>', '<div>{{ foo() }}</div>',
            '<!-- <img/> -->', '<![CDATA[<handle/>]]>', '<?xml x?>', '<div xmlns="other"/>',
        ):
            with self.subTest(snippet=snippet), self.assertRaises((ValueError, ET.ParseError)):
                elements(snippet)
        for css in ('@import "other.rcss";', 'img { decorator: url(test); }', 'body { font-effect: glow; }'):
            with self.subTest(css=css), self.assertRaises(ValueError):
                elements("", styles=css)

    def test_form_bindings_require_full_factory(self):
        for tag, attr in (("button", "data-checked"), ("div", "data-value"),
                          ("button", "data-value"), ("div", "data-checked"),
                          ("input", "value"), ("input", "checked"), ("select", "data-value")):
            with self.subTest(tag=tag, attr=attr), self.assertRaises(ValueError):
                elements(f'<{tag} {attr}="model"/>')
        self.assertEqual(elements('<button data-event-click="go">{{ caption }}</button>'), set())

    def test_form_registry_is_narrow_and_rejects_drift(self):
        untouched = ("data_view_text\nstructural_data_view_for\ndata_view_value_extra\n"
                     "data_controller_event\ndata_view_attribute\ndata_view_visible\n")
        form = ("data_view_value\n" * 2 + "data_view_checked\n" * 2 + "data_controller_value\n" * 3)
        self.assertEqual(profile.without_form_bindings(untouched + form), untouched)
        for malformed in (form.partition("\n")[2], form + "data_view_value\n",
                          form.replace("data_view_checked", "data_view_text")):
            with self.subTest(malformed=malformed), self.assertRaises(ValueError):
                profile.without_form_bindings(untouched + malformed)

    def test_reject_nonliteral_or_ambiguous_sources_and_unknown_factory(self):
        prefix = "inline constexpr char page[] = "
        for initializer in ['R"(<img/>)";', '"<div>" EXTRA;', 'load();', r'"\x20a";',
                            '"a";' + "\n" + prefix + '"b";']:
            with self.subTest(initializer=initializer), self.assertRaises(ValueError):
                profile.literal(prefix + initializer, "page")
        with self.assertRaises(ValueError):
            profile.specialize("future factory", set())

    def test_external_entry_or_script_abi_change_invalidates_unchanged_document(self):
        with tempfile.TemporaryDirectory() as tmp:
            entry = Path(tmp) / "embed.cpp"
            host = Path(tmp) / "bindings.hpp"
            entry.write_bytes(b"fixed\r\n")
            host.write_bytes(b"world")
            pin = profile.closure_digest([entry, host])
            entry.write_bytes(b"fixed\n")
            self.assertEqual(profile.closure_digest([host, entry]), pin)
            host.write_bytes(b"world, inject_markup")
            self.assertNotEqual(profile.closure_digest([entry, host]), pin)
            host.write_bytes(b"world")
            entry.write_bytes(b"fixed\nload_external()")
            self.assertNotEqual(profile.closure_digest([entry, host]), pin)


if __name__ == "__main__":
    unittest.main()
