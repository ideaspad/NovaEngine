"""In-memory MSVC link evidence for RFCORE-01. No compiler or display required."""

import unittest

from link_audit import audit


COMMAND = (
    r'C:\Windows\system32\cmd.exe /C "cd . && "C:\Program Files\CMake\bin\cmake.exe" '
    r'-E vs_link_exe -- link.exe CMakeFiles\direct_sprite.dir\main.cpp.obj '
    r'/out:direct_sprite.exe /implib:direct_sprite.lib /map:direct_sprite.map '
    r'host_adapter.lib "D:\SDK 目录\lib\nova_direct.lib" nova_resources.lib nova_runtime.lib '
    r'd3d12.lib dxgi.lib user32.lib uuid.lib && cd ."'
)
MAP = """ direct_sprite
 Address         Publics by Value              Rva+Base               Lib:Object
 0001:00001000   ?Open@graphics@nova@@YA?AUStatus@2@AEAUStore@resources@2@@Z  0000000140002000 f nova_direct:direct.cpp.obj
 0001:00001010   ?Vertices@detail@graphics@nova@@YAXAEBUDrawRecord@world@3@@Z 0000000140002010 f nova_direct:vertices.cpp.obj
 0001:00001020   ?BuildPacket@detail@graphics@nova@@YAXAEBUDrawFrame@world@nova@@@Z 0000000140002020 f nova_direct:packet.cpp.obj
 0001:00001030   ?Pin@resources@nova@@YAXAEAUStore@12@@Z  0000000140002030 f nova_resources:residency.cpp.obj
 0001:00001040   main                            0000000140002040 f   main.cpp.obj
 0001:00001050   ?OpenExtension@@YA?AW4Status@nova@@PEAX@Z 0000000140002050 f host_adapter:store.cpp.obj
"""
IMPORTS = """Dump of file D:\\nova_world\\coreclr_samples\\direct_sprite.exe
  Section contains the following imports:
    KERNEL32.dll
              12A GetLastError
    USER32.dll
              80 GetUserObjectInformationW
    D3D12.dll
    VCRUNTIME140_1.dll
"""


class LinkAudit(unittest.TestCase):
    def test_direct_graphics_and_resource_store(self):
        self.assertEqual(audit(COMMAND, MAP, IMPORTS), [])
        extra = (
            r' /IMPLIB:nova_world.lib /NODEFAULTLIB:nova_ui.lib /LIBPATH:"C:\My Project\vfx"'
            r""" "C:\owner's SDK\nova_world\build\nova_resources.lib" new_world.obj"""
        )
        symbols = """
 0001:00001050   nova::graphics::First(nova::world::ComponentRef, nova::resources::Store&) nova_direct:first_use.cpp.obj
 0001:00001060   ?Render@MyWorld@game@@YAXAEBUDrawRecord@world@nova@@@Z  user_interface.obj
 0001:00000420   ??0DrawRecord@world@nova@@QEAA@XZ 0000000140001420 f i nova_direct:direct.cpp.obj
 0001:0000ed60   ??8Version@world@nova@@QEBA_NAEBU012@@Z 000000014000fd60 f i nova_direct:packet.cpp.obj
"""
        self.assertEqual(audit(COMMAND.replace(" && cd .", extra + " && cd ."), MAP + symbols, IMPORTS), [])

    def test_unused_archive_is_still_a_declared_dependency(self):
        for arg in (
            r'"C:\SDK with spaces\lib\NOVA_WORLD.lib"', "nova_world_resources.lib",
            r'/WHOLEARCHIVE:"C:\SDK dir\nova_world.lib"', "/DEFAULTLIB:nova_language",
            "-defaultlib:Nova_UI.lib", "/delayload:HOSTFXR.DLL", "nova_coreclr.lib", "nova_managed.lib",
            "libnova_das_full.a", "nova_vm.lib", "nova_script_reload.lib", "RmlUi.lib", "nova_vfx_cpu.lib",
            "nova_ui_presentation.lib", "nova_trace.lib", "nova_dev_session.lib", "world_commit.cpp.obj",
        ):
            with self.subTest(arg=arg):
                errors = audit(COMMAND.replace("uuid.lib", arg), MAP, IMPORTS)
                self.assertTrue(any(e.startswith("command: forbidden input") for e in errors), errors)

    def test_indirect_map_archive_or_object(self):
        for member in ("nova_world:generic.obj", "nova_world_resources.lib(hidden.obj)",
                       "bridge:world.cpp.obj", "world_draw.obj", "nova_coreclr:shim.obj",
                       "nova_ui:layout.cpp.obj", "nova_vfx_plan:plan.obj"):
            with self.subTest(member=member):
                errors = audit(COMMAND, MAP + " 0001:00001050 helper 0000000140002050 f " + member, IMPORTS)
                self.assertTrue(any(e.startswith("map: forbidden input") for e in errors), errors)

    def test_symbols_survive_renamed_archives(self):
        for symbol in (
            "?OpenWorld@world@nova@@YA?AUOutcome@12@AEAUStore@12@AEAUWorldRef@12@@Z",
            "?SubmitDraws@world@nova@@YA?AUDrawResult@12@AEAUStore@12@@Z",
            "?WorldService@world@nova@@YA?AUStatus@2@PEAX@Z", "??0Store@world@nova@@QEAA@XZ",
            "?Draw@graphics@nova@@YAXAEAUStore@world@2@@Z", "?Draw@@YAXPEAVStore@world@nova@@@Z",
            "nova::world::Store", "nova::world::WorldService", "nova::world::SubmitDraws", "world::OpenWorld",
            "NovaLangBind", "__imp_NovaLangBind",
            "?Start@coreclr@nova@@YAXXZ", "?Bind@language@nova@@YAXXZ", "nova::vm::Start()",
            "?Layout@ui@nova@@YAXXZ", "nova::vfx::Emit()", "?Run@Context@das@@YAXXZ",
        ):
            with self.subTest(symbol=symbol):
                errors = audit(COMMAND, MAP + f" 0001:00001050 {symbol} 0000000140002050 f helper.obj", IMPORTS)
                self.assertTrue(any(e.startswith("map: forbidden symbol") for e in errors), errors)

    def test_forced_symbol(self):
        command = COMMAND.replace("uuid.lib", "/INCLUDE:?WorldService@world@nova@@YA?AUStatus@2@PEAX@Z")
        self.assertTrue(any(e.startswith("command: forbidden symbol") for e in audit(command, MAP, IMPORTS)))

    def test_imports_include_delayed_dlls_and_named_entry_points(self):
        for entry in ("CoreCLR.DLL", "mscoree.dll", "hostfxr.dll", "nethost.dll", "mono-2.0-sgen.dll",
                      "nova_world.dll", "Nova.UI.dll", "Nova.Vfx.dll", "RmlUiCore.dll", "123 __imp__CorExeMain",
                      "123 hostfxr_initialize_for_runtime_config", "123 CLRCreateInstance", "123 mono_jit_init",
                      r"C:\runtime files\coreclr.dll", "123 __imp_nova_vfx_emit", "123 nova_ui_layout"):
            with self.subTest(entry=entry):
                errors = audit(COMMAND, MAP, IMPORTS + "  Delay load imports:\n    " + entry + "\n")
                self.assertTrue(any(e.startswith("imports: forbidden") for e in errors), errors)

    def test_missing_or_unresolved_inputs_are_not_a_clean_link(self):
        for broken in (("", MAP, IMPORTS), (COMMAND, "MAP missing", IMPORTS), (COMMAND, MAP, "dumpbin failed"),
                       (COMMAND.replace("uuid.lib", '@"C:\\SDK dir\\link.rsp"'), MAP, IMPORTS),
                       ('link.exe main.obj "unclosed', MAP, IMPORTS)):
            with self.subTest(broken=broken):
                self.assertTrue(audit(*broken))


if __name__ == "__main__":
    unittest.main()
