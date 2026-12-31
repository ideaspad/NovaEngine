"""In-memory MSVC evidence for the RFCORE-02 mixed consumer."""

import unittest

from link_audit import audit


GRAPHICS = r'"E:\SDK A\graphics\ship\lib\nova_graphics.lib"'
COMMAND = (
    r'cmd.exe /C "cd . && cmake.exe -E vs_link_exe -- link.exe main.cpp.obj scene.cpp.obj '
    r'/out:mixed.exe /IMPLIB:mixed.lib /MAP:mixed.map ' + GRAPHICS +
    r' nova_world_resources.lib nova_resources.lib nova_world.lib nova_runtime.lib '
    r'd3d12.lib dxgi.lib user32.lib kernel32.lib && cd ."'
)
IMPORTS = "Section contains the following imports:\n    D3D12.dll\n    DXGI.DLL\n    KERNEL32.dll\n"
MEMBER = "nova_graphics:graphics.cpp.obj"
DRAW = "?Draw@graphics@nova@@YA?AW4Status@2@AEAUDisplay@12@AEAUStore@world@2@@Z"
OBSERVED = "?DrawObserved@graphics@nova@@YA?AW4Status@2@AEAUDisplay@12@AEAUStore@world@2@@Z"
REMOVE = "?RemoveLocal@test@graphics@nova@@YA?AW4Status@3@AEAUDisplay@23@@Z"


def function(symbol, address=0x1000, member=MEMBER):
    return f" 0001:{address:08x}    {symbol}   {0x140000000 + address:016x} f   {member}\n"


def unwind(symbol):
    return " 0002:00000030  $unwind$" + symbol + "  0000000140003030   " + MEMBER + "\n"


BASE = (
    function("?SubmitDraws@world@nova@@YA?AUDrawResult@12@AEAUStore@12@@Z", 0x20, "nova_world:world_draw.cpp.obj")
    + function("?IncludeWorlds@resources@nova@@YAXXZ", 0x40, "nova_world_resources:world_resources.cpp.obj")
    + function("?ResourceService@resources@nova@@YAXXZ", 0x60, "nova_resources:resource_service.cpp.obj")
    + function("?CreateRuntime@nova@@YAXXZ", 0x80, "nova_runtime:runtime.obj")
    + function("main", 0x100, "main.cpp.obj")
)
SHIP = BASE + function(DRAW)
FAULT = BASE + function(OBSERVED) + function(REMOVE, 0x1800)
PROFILES = (("ship", SHIP), ("fault", FAULT))


class MixedLinkAudit(unittest.TestCase):
    def test_profiles_and_overloads(self):
        extra = (function("?First@graphics@nova@@YAXI@Z", 0x2000)
                 + function("?First@graphics@nova@@YAX_K@Z", 0x2000) + unwind(DRAW))
        self.assertEqual(audit(COMMAND, SHIP + extra, IMPORTS, "ship"), [])
        self.assertEqual(audit(COMMAND, FAULT + function(DRAW), IMPORTS, "fault"), [])
        self.assertTrue(audit(COMMAND, SHIP, IMPORTS, "unknown"))

    def test_excludes_direct_and_duplicate_graphics_even_if_unused(self):
        for other, expected in ((r'"D:\精简档\nova_direct.lib"', "nova_direct.lib"),
                                (r'"D:\SDK B\graphics\fault\lib\NOVA_GRAPHICS.lib"', "duplicate nova_graphics.lib"),
                                (r'/wholearchive:"D:\SDK B\nova_graphics.lib"', "duplicate nova_graphics.lib")):
            for pair in ((GRAPHICS, other), (other, GRAPHICS)):
                for profile, mapped in PROFILES:
                    with self.subTest(pair=pair, profile=profile):
                        errors = audit(COMMAND.replace(GRAPHICS, " ".join(pair)), mapped, IMPORTS, profile)
                        self.assertIn(expected, "\n".join(errors))
                        self.assertEqual(audit(COMMAND, mapped, IMPORTS, profile), [])

    def test_single_implementation_and_correct_provider(self):
        for member in (MEMBER, "renamed:graphics.cpp.obj", "nova_direct:graphics.cpp.obj"):
            with self.subTest(member=member):
                errors = audit(COMMAND, SHIP + function(DRAW, 0x2800, member), IMPORTS, "ship")
                self.assertIn("duplicate graphics implementation", "\n".join(errors))
        wrong = BASE + function(DRAW, member="renamed:graphics.cpp.obj")
        self.assertIn("expected nova_graphics", "\n".join(audit(COMMAND, wrong, IMPORTS, "ship")))
        self.assertTrue(audit(COMMAND, SHIP + function("?Draw@direct@nova@@YAXXZ"), IMPORTS, "ship"))
        helper = "?BuildPacket@detail@graphics@nova@@YAXXZ"
        duplicate = function(helper) + function(helper, 0x5500, "other:packet.cpp.obj")
        self.assertIn("duplicate graphics implementation", "\n".join(audit(COMMAND, SHIP + duplicate, IMPORTS, "ship")))

    def test_ship_forbids_fault_apis_and_trace(self):
        for witness in (OBSERVED, REMOVE, "?RejectUpload@test@graphics@nova@@YAXXZ",
                        "?Attach@trace@nova@@YAXXZ", "?RemoveLocalDevice@detail@graphics@nova@@YAXXZ"):
            with self.subTest(witness=witness):
                self.assertTrue(audit(COMMAND, SHIP + function(witness), IMPORTS, "ship"))
        trace = function("?Attach@trace@nova@@YAXXZ", member="nova_trace:trace_session.cpp.obj")
        self.assertEqual(audit(COMMAND, FAULT + trace, IMPORTS, "fault"), [])
        self.assertTrue(audit(COMMAND, SHIP + trace, IMPORTS, "ship"))

    def test_unwind_does_not_satisfy_required_symbols(self):
        for profile, mapped, missing in (("ship", BASE, DRAW), ("fault", BASE + function(REMOVE), OBSERVED),
                                         ("fault", BASE + function(OBSERVED), REMOVE)):
            with self.subTest(profile=profile, missing=missing):
                self.assertTrue(audit(COMMAND, mapped + unwind(missing), IMPORTS, profile))

    def test_each_required_input_and_import_has_evidence(self):
        for module in ("nova_graphics", "nova_world_resources", "nova_world", "nova_resources", "nova_runtime"):
            with self.subTest(module=module):
                self.assertTrue(audit(COMMAND.replace(module + ".lib", "other.lib"), SHIP, IMPORTS, "ship"))
                self.assertTrue(audit(COMMAND, SHIP.replace(module + ":", "other:"), IMPORTS, "ship"))
        for module in ("d3d12", "dxgi"):
            with self.subTest(module=module):
                self.assertTrue(audit(COMMAND.replace(module + ".lib", ""), SHIP, IMPORTS, "ship"))
                self.assertTrue(audit(COMMAND, SHIP, IMPORTS.replace(module.upper(), "other"), "ship"))
        self.assertTrue(audit(COMMAND.replace("user32.lib", "@more.rsp"), SHIP, IMPORTS, "ship"))

    def test_neither_profile_permits_vm_ui_or_vfx(self):
        for profile, mapped in PROFILES:
            for extra in ("nova_language.lib", "nova_vm.lib", "nova_ui.lib", "nova_vfx_cpu.lib"):
                with self.subTest(profile=profile, extra=extra):
                    self.assertTrue(audit(COMMAND.replace("user32.lib", extra), mapped, IMPORTS, profile))
            for symbol in ("?Run@coreclr@nova@@YAXXZ", "?Layout@ui@nova@@YAXXZ", "?Emit@vfx@nova@@YAXXZ"):
                with self.subTest(profile=profile, symbol=symbol):
                    self.assertTrue(audit(COMMAND, mapped + function(symbol), IMPORTS, profile))
            for dll in ("coreclr.dll", "RmlUi.dll", "Nova.VFX.dll"):
                with self.subTest(profile=profile, dll=dll):
                    self.assertTrue(audit(COMMAND, mapped, IMPORTS + dll + "\n", profile))


if __name__ == "__main__":
    unittest.main()
