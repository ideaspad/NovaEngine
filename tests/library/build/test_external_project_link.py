"""TEST-010-09. Run from a developer shell with NOVA_LIBRARY_SDK (ZIP).
NOVA_LIBRARY_RESOURCES can supply a matching shipping installation. Otherwise
build one against the unpacked SDK before starting the external consumer.
Set NOVA_LIBRARY_WEB_TOOLCHAIN to Emscripten.cmake for Web, with Node and the
isolated Emscripten cache configured.
NOVA_LIBRARY_LINK_OUTPUT may name a new external directory to keep the evidence.
"""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from zipfile import ZipFile


ENTRY = r'''
#include "game/api.hpp"
int main(int argc, char** argv) {
    return argc == 6 && Value() == 73 && Load(argv) ? 0 : 1;
}
'''

# Feed the detached delivery, catalog and pack as hex to the same native and
# Node consumer. No file access shim, engine directory or extra deployment files.
READER = r'''
#include "game/api.hpp"
#include <nova/resources.hpp>
#include <string.h>

namespace {
using namespace nova;
using namespace nova::resources;
struct Game {
    ServiceConfig config{};
    bool owns = false;
    const char* data[5]{};
};
Status Life(void* context, RuntimeToken token, Stage stage) noexcept {
    auto& game = *static_cast<Game*>(context);
    return ResourceService(&game.config, token, stage, game.owns);
}
unsigned Nibble(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }
void Decode(const char* src, uint8_t* dst, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        dst[i] = static_cast<uint8_t>(16 * Nibble(src[2 * i]) + Nibble(src[2 * i + 1]));
    }
}
Status Size(void* ctx, File file, uint64_t& length) noexcept {
    auto* text = static_cast<Game*>(ctx)->data[static_cast<unsigned>(file)];
    if (!text) return Status::Unavailable;
    length = strlen(text) / 2;
    return Status::Ok;
}
Status ReadBytes(void* ctx, File file, uint64_t, uint64_t offset, uint8_t* out,
                 uint32_t count, uint32_t& actual) noexcept {
    uint64_t size = 0;
    if (Size(ctx, file, size) != Status::Ok || offset > size || count > size - offset)
        return Status::Unavailable;
    auto* text = static_cast<Game*>(ctx)->data[static_cast<unsigned>(file)];
    Decode(text + 2 * offset, out, count);
    actual = count;
    return Status::Ok;
}
} // namespace

bool Load(char** args) {
    using namespace nova;
    using namespace nova::resources;
    Game game{};
    RuntimeConfig config{&game, Life};
    RuntimeToken token{};
    if (CreateRuntime(kRuntimeVersion, sizeof(config), &config, token) != Status::Ok ||
        Start(token) != Status::Ok || !game.config.store) return false;
    MountInput input{};
    input.source = {&game, [](void*) noexcept { return Status::Ok; }, [](void*) noexcept {}, Size, ReadBytes};
#if defined(__EMSCRIPTEN__)
    input.target = Target::Web;
#else
    input.target = Target::Windows;
#endif
    input.profile = Profile::Shipping;
    input.abi = 3;
    if (strlen(args[1]) != 64 || strlen(args[2]) != 64) return false;
    Decode(args[1], input.compatibility.bytes, 32);
    Decode(args[2], input.delivery.bytes, 32);
    for (unsigned i = 1; i <= 3; ++i) game.data[i] = args[i + 2];
    MountInfo info{};
    Key key{};
    Store& store = *game.config.store;
    constexpr char name[] = "game:gear/blade";
    const bool loaded = Mount(store, input, info).status == Status::Ok && info.entries == 1 &&
        ResolveKey(store, name, sizeof(name) - 1, Kind::Texture, key).status == Status::Ok &&
        key.guid == 0xc300000000000012ULL;
    return RequestStop(token) == Status::Ok && Pump(token) == Status::Ok && Release(token) == Status::Ok &&
           !game.config.store && loaded;
}
'''


class ExternalProject(unittest.TestCase):
    def install_resources(self, work, runtime, toolchain):
        # Producer and consumer use separate build trees. Only the installed
        # prefix is handed to nova.py, exactly as with an external package.
        source = Path(__file__).resolve().parents[3] / "engine/asset/library"
        build, prefix = work / "resource-build", work / "installed-resources"
        configure = ["cmake", "-S", source, "-B", build, "-G", "Ninja",
                     "-DCMAKE_BUILD_TYPE=Release", "-DNOVA_RESOURCES_SHIPPING_STRIP=ON",
                     "-DNovaRuntime_DIR=" + (runtime / "lib/cmake/NovaRuntime").as_posix()]
        if toolchain:
            configure.append("-DCMAKE_TOOLCHAIN_FILE=" + Path(toolchain).resolve().as_posix())
        for command in (configure, ["cmake", "--build", build, "--parallel", "2"],
                        ["cmake", "--install", build, "--prefix", prefix]):
            proc = subprocess.run(command, cwd=work, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, timeout=300)
            self.assertEqual(proc.returncode, 0, proc.stdout.decode("utf-8", errors="replace"))
        return prefix

    def test_installed_sources_and_texture(self):
        archive = os.getenv("NOVA_LIBRARY_SDK")
        resources = os.getenv("NOVA_LIBRARY_RESOURCES")
        if not archive:
            self.skipTest("set NOVA_LIBRARY_SDK to the installed SDK ZIP")
        toolchain = os.getenv("NOVA_LIBRARY_WEB_TOOLCHAIN")
        target = "web" if toolchain else "windows"
        output = os.getenv("NOVA_LIBRARY_LINK_OUTPUT")
        if output:
            work = Path(output).resolve()
            self.assertTrue(Path(output).is_absolute())
            self.assertFalse(work.is_relative_to(Path(__file__).resolve().parents[3]))
            work.mkdir(parents=True)
        else:
            temp = tempfile.TemporaryDirectory(prefix="nova external ")
            self.addCleanup(temp.cleanup)
            work = Path(temp.name)
        sdk, project, content, app = (work / name for name in ("sdk", "game", "content", "app"))
        with ZipFile(archive) as package:
            package.extractall(sdk)

        def cli(stage, *args, error=None):
            cmd = [sys.executable, "-I", "-S", "-B", sdk / "nova.py", stage, *args]
            proc = subprocess.run(cmd, cwd=work, capture_output=True, timeout=300)
            expected = 2 if error else 0
            if proc.returncode != expected:
                logs = b"\n".join(path.read_bytes() for path in work.glob("*/**/*.log"))
                self.fail((proc.stdout + proc.stderr + logs).decode("utf-8", errors="replace"))
            reply = json.loads(proc.stdout)
            if error:
                self.assertEqual(reply["error"]["code"], error, reply)
                self.assertFalse(app.exists())
                return
            return reply["result"]

        cli("init", project)
        if not resources:
            resources = self.install_resources(work, sdk / "runtime" / target, toolchain)
        path = project / "nova.project.json"
        config = json.loads(path.read_bytes())
        config.update(host="custom", modules=["RuntimeCore", "Resources"], assetRoots=["art"],
                      groups={"startup": ["game:gear/blade"], "onDemand": []})
        (project / "src/game.cpp").write_text(ENTRY, encoding="utf-8")
        files = {"game/api.hpp": "bool Load(char**);\nint Value();\n",
                 "game/level/state.cpp": '#include "game/api.hpp"\nint Value() { return 73; }\n',
                 "game/store/state.cpp": READER}
        config["application"]["sources"] = list(files)
        path.write_text(json.dumps(config), encoding="utf-8")
        for name, data in files.items():
            (project / name).parent.mkdir(parents=True, exist_ok=True)
            (project / name).write_text(data, encoding="utf-8")
        ids = project / "assets.ids.json"
        events = json.loads(ids.read_bytes())["events"]
        ids.write_text(json.dumps({"events": [e for e in events if e["key"] == "game:gear/blade"]}),
                       encoding="utf-8")
        options = [project, "--target", target, "--profile", "shipping"]
        plan = cli("build", *options, "--out", content)
        self.assertEqual(plan["abi"], 3)
        self.assertFalse(plan["linked"])
        header = project / "game/api.hpp"
        header.write_text(files["game/api.hpp"] + "// changed dependency\n", encoding="utf-8")
        edited = cli("build", *options, "--out", work / "edited")
        self.assertNotEqual(edited["buildId"], plan["buildId"])
        self.assertEqual(edited["contentRevision"], plan["contentRevision"])
        header.write_text(files["game/api.hpp"], encoding="utf-8")
        delivery = content / plan["directory"]
        verified = cli("verify", delivery, "--target", target, "--sha256", plan["delivery"]["sha256"])
        self.assertEqual(verified["buildId"], plan["buildId"])
        link = [*options, "--out", app, "--work", work / "build"]
        if toolchain:
            link.extend(["--toolchain", toolchain])
        cli("link", *link, error="unavailable_modules")
        unused = project / "game/store/state.cpp"
        unused.write_text('''#include "game/api.hpp"
#include <nova/resources.hpp>
bool Load(char**) {
    nova::RuntimeConfig config{};
    nova::RuntimeToken token{};
    return nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, token) == nova::Status::Ok;
}
''', encoding="utf-8")
        cli("link", *options, "--out", app, "--work", work / "unused", "--resources", resources,
            *(["--toolchain", toolchain] if toolchain else []), error="host_inputs")
        unused.write_text(READER, encoding="utf-8")
        receipt = cli("link", *link, "--resources", resources)
        self.assertEqual(receipt["planId"], plan["buildId"])
        self.assertEqual(receipt["abi"], 3)
        self.assertEqual(receipt["modules"], config["modules"])
        self.assertEqual(len(receipt["resourcesSha256"]), 64)
        self.assertEqual(cli("inspect-host", app, "--build-id", receipt["buildId"]), receipt)
        cmd = (["node", app / "nova_host.js"] if toolchain else [app / "nova_host.exe"])
        cmd.extend([plan["compatibility"], plan["delivery"]["sha256"]])
        cmd.extend((delivery / name).read_bytes().hex()
                   for name in ("delivery.json", "catalog.json", "startup.pack"))
        subprocess.run(cmd, cwd=app, check=True, timeout=30)
        cmd[-1] = cmd[-1][:-2] + ("ff" if cmd[-1][-2:] != "ff" else "00")
        self.assertEqual(subprocess.run(cmd, cwd=app, timeout=30).returncode, 1)


if __name__ == "__main__":
    unittest.main()
