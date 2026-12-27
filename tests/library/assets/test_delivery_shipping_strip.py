"""LBAUDIT-01: Verify NOVA_RESOURCES_SHIPPING_STRIP eliminates 'sources.json' and 'sourceMap'
from compiled nova_resources objects/binaries while preserving Shipping loading and failing
closed on Development deliveries with Status::Incompatible / Fault::Version.
"""
from hashlib import sha256
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
for _path in (ROOT / "tests/library/build", ROOT / "tools/asset_baker"):
    _text = str(_path)
    if _text not in sys.path:
        sys.path.insert(0, _text)

from nova_baker.library_catalog import write_catalog
from nova_baker.library_graph import build_import_graph
from nova_baker.library_groups import resolve_groups
from nova_baker.library_types import check_resources
from nova_baker.registry import canonical
from nova_baker.source_index import scan_project
from project_fixture import write_project


_RESOURCE_DESCRIPTIONS = {
    "resourceTypes": {
        "Texture": {"typeGuid": "b500000000000001", "module": "Resources", "fields": {}},
        "Prefab": {
            "typeGuid": "b500000000000002",
            "module": "Scene",
            "fields": {
                "image": {"stableFieldId": "1", "target": "Texture", "requireLocal": True},
                "prefab": {"stableFieldId": "2", "target": "Prefab", "requireLocal": False},
            },
        },
    },
    "types": {},
}
_V05_TOOL_PLAN = {"target": "tool", "types": [], "modules": ["RuntimeCore", "Resources", "Scene", "Renderer2D"]}


# Zero-STL C++20 harness; intentionally avoids the stripped literals in harness code/messages
# so scanning the linked stripped executable proves zero occurrences across all linked objects.
_HARNESS_CPP = r"""
#include "catalog.hpp"
#include "memory/allocator.hpp"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace nova::resources::detail {

namespace {
Result SourceError(Status status, File file, uint64_t offset) noexcept {
    if (status == Status::Unavailable) {
        return Fail(status, Fault::Missing, file, 0, offset);
    }
    if (status == Status::Cancelled) {
        return Fail(status, Fault::Cancelled, file, 0, offset);
    }
    return Fail(status == Status::Pending ? Status::Invalid : status, Fault::Source, file, 0, offset);
}
} // namespace

Result Size(const Source& source, File file, uint64_t& actual) noexcept {
    uint64_t size = 0;
    const Status status = source.size(source.context, file, size);
    if (status != Status::Ok) {
        return SourceError(status, file, 0);
    }
    actual = size;
    return {};
}

Result Fetch(const Source& source, File file, uint64_t job, uint64_t offset, uint8_t* dst, uint32_t count,
             IoStats& stats) noexcept {
    if (!dst || !count || offset > UINT64_MAX - count) {
        return Fail(Status::Invalid, Fault::Argument, file, 0, offset);
    }
    uint32_t actual = 0;
    const Status status = source.read(source.context, file, job, offset, dst, count, actual);
    ++stats.operations;
    if (actual > count) {
        return Fail(Status::Invalid, Fault::Source, file, 0, offset);
    }
    stats.bytes += actual;
    if (status != Status::Ok) {
        return SourceError(status, file, offset + actual);
    }
    if (actual != count) {
        return Fail(Status::Invalid, Fault::Truncated, file, 0, offset + actual, count - actual);
    }
    return {};
}

uint32_t Find(const Directory& directory, uint64_t guid) noexcept {
    uint32_t first = 0;
    uint32_t end = static_cast<uint32_t>(directory.entries.Size());
    while (first < end) {
        const uint32_t mid = first + (end - first) / 2;
        const uint64_t value = directory.entries[mid].guid;
        if (guid == value) {
            return mid;
        }
        if (guid < value) {
            end = mid;
        } else {
            first = mid + 1;
        }
    }
    return kNone;
}

const Slice* FindSlice(const Directory& directory, const Entry& entry, uint64_t localId) noexcept {
    uint32_t first = entry.slices.first;
    uint32_t end = first + entry.slices.count;
    while (first < end) {
        const uint32_t mid = first + (end - first) / 2;
        const Slice& slice = directory.slices[mid];
        if (slice.localId == localId) {
            return &slice;
        }
        if (localId < slice.localId) {
            end = mid;
        } else {
            first = mid + 1;
        }
    }
    return nullptr;
}

} // namespace nova::resources::detail

namespace {

using namespace nova;
using namespace nova::resources;
using namespace nova::resources::detail;

struct OwnedFile {
    uint8_t* data = nullptr;
    uint64_t size = 0;
    ~OwnedFile() { free(data); }
    bool Load(const char* dir, const char* name) {
        char path[1024];
        const int n = snprintf(path, sizeof(path), "%s/%s", dir, name);
        if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) {
            return false;
        }
        FILE* fp = nullptr;
#if defined(_MSC_VER)
        if (fopen_s(&fp, path, "rb") != 0 || !fp) {
            return false;
        }
#else
        fp = fopen(path, "rb");
        if (!fp) {
            return false;
        }
#endif
        if (fseek(fp, 0, SEEK_END) != 0) {
            fclose(fp);
            return false;
        }
        const long len = ftell(fp);
        if (len < 0 || fseek(fp, 0, SEEK_SET) != 0) {
            fclose(fp);
            return false;
        }
        uint8_t* buf = static_cast<uint8_t*>(malloc(static_cast<size_t>(len) + 1));
        if (!buf) {
            fclose(fp);
            return false;
        }
        const size_t got = len ? fread(buf, 1, static_cast<size_t>(len), fp) : 0;
        fclose(fp);
        if (got != static_cast<size_t>(len)) {
            free(buf);
            return false;
        }
        free(data);
        data = buf;
        size = static_cast<uint64_t>(len);
        return true;
    }
};

struct MemorySource {
    OwnedFile files[4];

    static int Slot(File file) noexcept {
        switch (file) {
        case File::Delivery: return 0;
        case File::Catalog: return 1;
        case File::Startup: return 2;
        case File::OnDemand: return 3;
        case File::None:
        default: return -1;
        }
    }
    static Status Retain(void*) noexcept { return Status::Ok; }
    static void Release(void*) noexcept {}
    static Status SizeFn(void* ctx, File file, uint64_t& bytes) noexcept {
        auto* self = static_cast<MemorySource*>(ctx);
        const int idx = Slot(file);
        if (idx < 0 || !self->files[idx].data) {
            return Status::Unavailable;
        }
        bytes = self->files[idx].size;
        return Status::Ok;
    }
    static Status ReadFn(void* ctx, File file, uint64_t, uint64_t offset, uint8_t* dst, uint32_t count,
                         uint32_t& actual) noexcept {
        auto* self = static_cast<MemorySource*>(ctx);
        const int idx = Slot(file);
        if (idx < 0 || !self->files[idx].data) {
            actual = 0;
            return Status::Unavailable;
        }
        const uint64_t sz = self->files[idx].size;
        if (offset >= sz) {
            actual = 0;
            return Status::Ok;
        }
        const uint64_t avail = sz - offset;
        const uint32_t take = avail < count ? static_cast<uint32_t>(avail) : count;
        memcpy(dst, self->files[idx].data + offset, take);
        actual = take;
        return Status::Ok;
    }
    Source Make() noexcept { return {this, &Retain, &Release, &SizeFn, &ReadFn, nullptr}; }
};

bool ParseHex(const char* hex, Digest& out) noexcept {
    if (!hex || strlen(hex) != 64) {
        return false;
    }
    for (int i = 0; i < 32; ++i) {
        uint8_t hi = 0;
        uint8_t lo = 0;
        const char c0 = hex[i * 2];
        const char c1 = hex[i * 2 + 1];
        if (c0 >= '0' && c0 <= '9') hi = static_cast<uint8_t>(c0 - '0');
        else if (c0 >= 'a' && c0 <= 'f') hi = static_cast<uint8_t>(c0 - 'a' + 10);
        else return false;
        if (c1 >= '0' && c1 <= '9') lo = static_cast<uint8_t>(c1 - '0');
        else if (c1 >= 'a' && c1 <= 'f') lo = static_cast<uint8_t>(c1 - 'a' + 10);
        else return false;
        out.bytes[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

Result RunReadPack(const Directory& directory, File file, IoStats& io) noexcept {
    const Package& pack = file == File::Startup ? directory.startup : directory.onDemand;
    Output outputs[8]{};
    uint8_t* bufs[8]{};
    const uint32_t count = pack.order.count;
    if (count > 8) {
        return Fail(Status::Capacity, Fault::Memory, file);
    }
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t entryIdx = directory.packed[pack.order.first + i];
        const Entry& entry = directory.entries[entryIdx];
        bufs[i] = static_cast<uint8_t*>(malloc(entry.bytes));
        if (!bufs[i]) {
            for (uint32_t j = 0; j < i; ++j) free(bufs[j]);
            return Fail(Status::Capacity, Fault::Memory, file);
        }
        outputs[i] = {entryIdx, bufs[i]};
    }
    const Result res = ReadPackage(directory, file, 0, outputs, count, false, io);
    for (uint32_t i = 0; i < count; ++i) {
        free(bufs[i]);
    }
    return res;
}

int CheckBundle(const char* shipDir, const char* shipCompat, const char* shipDeliv,
                const char* devDir, const char* devCompat, const char* devDeliv, const char* devMapHex,
                uint32_t devProfileOffset, const char* leakedShipDir, const char* leakedDeliv,
                Target target, bool stripped) {
    HeapAllocator heap;
    {
        ServiceConfig cfg{};
        IoStats io{};

        // 1. Valid shipping delivery must succeed in BOTH stripped and unstripped builds.
        {
            MemorySource src;
            if (!src.files[0].Load(shipDir, "delivery.json") || !src.files[1].Load(shipDir, "catalog.json") ||
                !src.files[2].Load(shipDir, "startup.pack") || !src.files[3].Load(shipDir, "onDemand.pack")) {
                fprintf(stderr, "load shipping failed\n");
                return 1;
            }
            MountInput in{};
            in.source = src.Make();
            in.target = target;
            in.profile = Profile::Shipping;
            in.abi = 1;
            if (!ParseHex(shipCompat, in.compatibility) || !ParseHex(shipDeliv, in.delivery)) {
                return 2;
            }
            Directory dir(heap.Context());
            dir.source = in.source;
            const Result loaded = LoadDirectory(dir, in, cfg, io);
            if (loaded.status != Status::Ok) {
                fprintf(stderr, "shipping LoadDirectory failed target=%u status=%u fault=%u\n",
                        static_cast<unsigned>(target), static_cast<unsigned>(loaded.status),
                        static_cast<unsigned>(loaded.fault));
                return 3;
            }
            if (!(dir.info.sourceMap == Digest{})) {
                fprintf(stderr, "shipping digest must be zero\n");
                return 4;
            }
            if (RunReadPack(dir, File::Startup, io).status != Status::Ok ||
                RunReadPack(dir, File::OnDemand, io).status != Status::Ok) {
                fprintf(stderr, "shipping pack read failed target=%u\n", static_cast<unsigned>(target));
                return 5;
            }

            // Passing Profile::Development against a shipping manifest must fail closed.
            MountInput wrongProf = in;
            wrongProf.profile = Profile::Development;
            Directory d2(heap.Context());
            d2.source = wrongProf.source;
            const Result badProf = LoadDirectory(d2, wrongProf, cfg, io);
            if (badProf.status != Status::Incompatible || badProf.fault != Fault::Version) {
                fprintf(stderr, "shipping-as-dev expected Incompatible/Version\n");
                return 6;
            }
        }

        // 2. Development delivery: succeeds unstripped (populating digest), fails closed when stripped.
        {
            MemorySource src;
            if (!src.files[0].Load(devDir, "delivery.json") || !src.files[1].Load(devDir, "catalog.json") ||
                !src.files[2].Load(devDir, "startup.pack") || !src.files[3].Load(devDir, "onDemand.pack")) {
                fprintf(stderr, "load dev failed\n");
                return 7;
            }
            MountInput in{};
            in.source = src.Make();
            in.target = target;
            in.profile = Profile::Development;
            in.abi = 1;
            Digest expectedMap{};
            if (!ParseHex(devCompat, in.compatibility) || !ParseHex(devDeliv, in.delivery) ||
                !ParseHex(devMapHex, expectedMap)) {
                return 8;
            }
            Directory dir(heap.Context());
            dir.source = in.source;
            const Result loaded = LoadDirectory(dir, in, cfg, io);
            if (stripped) {
                if (loaded.status != Status::Incompatible || loaded.fault != Fault::Version ||
                    loaded.file != File::Delivery || loaded.offset != devProfileOffset) {
                    fprintf(stderr,
                            "stripped dev expected Incompatible/Version/Delivery@%u got status=%u fault=%u file=%u off=%llu\n",
                            devProfileOffset, static_cast<unsigned>(loaded.status),
                            static_cast<unsigned>(loaded.fault), static_cast<unsigned>(loaded.file),
                            static_cast<unsigned long long>(loaded.offset));
                    return 9;
                }
            } else {
                if (loaded.status != Status::Ok) {
                    fprintf(stderr, "unstripped dev LoadDirectory failed target=%u status=%u fault=%u\n",
                            static_cast<unsigned>(target), static_cast<unsigned>(loaded.status),
                            static_cast<unsigned>(loaded.fault));
                    return 10;
                }
                if (!(dir.info.sourceMap == expectedMap)) {
                    fprintf(stderr, "unstripped dev map digest mismatch\n");
                    return 11;
                }
                if (RunReadPack(dir, File::Startup, io).status != Status::Ok ||
                    RunReadPack(dir, File::OnDemand, io).status != Status::Ok) {
                    fprintf(stderr, "unstripped dev pack read failed\n");
                    return 12;
                }
            }
        }

        // 3. Shipping delivery with injected dev-map field must fail with Invalid/Json in BOTH modes.
        {
            MemorySource src;
            if (!src.files[0].Load(leakedShipDir, "delivery.json") ||
                !src.files[1].Load(leakedShipDir, "catalog.json") ||
                !src.files[2].Load(leakedShipDir, "startup.pack") ||
                !src.files[3].Load(leakedShipDir, "onDemand.pack")) {
                fprintf(stderr, "load leaked shipping failed\n");
                return 13;
            }
            MountInput in{};
            in.source = src.Make();
            in.target = target;
            in.profile = Profile::Shipping;
            in.abi = 1;
            if (!ParseHex(shipCompat, in.compatibility) || !ParseHex(leakedDeliv, in.delivery)) {
                return 14;
            }
            Directory dir(heap.Context());
            dir.source = in.source;
            const Result res = LoadDirectory(dir, in, cfg, io);
            if (res.status != Status::Invalid || res.fault != Fault::Json || res.file != File::Delivery) {
                fprintf(stderr, "leaked shipping expected Invalid/Json/Delivery got status=%u fault=%u\n",
                        static_cast<unsigned>(res.status), static_cast<unsigned>(res.fault));
                return 15;
            }
        }
    }
    if (heap.ActiveBytes() != 0) {
        fprintf(stderr, "leaked %llu bytes\n", static_cast<unsigned long long>(heap.ActiveBytes()));
        return 16;
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2 + 4 * 10) {
        fprintf(stderr, "bad argc=%d\n", argc);
        return 20;
    }
    const bool stripped = strcmp(argv[1], "1") == 0;
    const Target targets[4] = {Target::Windows, Target::Web, Target::Android, Target::Ios};
    for (int i = 0; i < 4; ++i) {
        const int base = 2 + i * 10;
        const uint32_t profOff = static_cast<uint32_t>(strtoul(argv[base + 7], nullptr, 10));
        const int rc = CheckBundle(argv[base + 0], argv[base + 1], argv[base + 2],
                                   argv[base + 3], argv[base + 4], argv[base + 5], argv[base + 6],
                                   profOff, argv[base + 8], argv[base + 9], targets[i], stripped);
        if (rc != 0) {
            return rc;
        }
    }
    printf("SHIPPING_STRIP_CHECK_OK stripped=%d\n", stripped ? 1 : 0);
    return 0;
}
"""


class DeliveryShippingStripTests(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix="nova-delivery-strip-")
        self.addCleanup(scratch.cleanup)
        self.work = Path(scratch.name)
        self.project = write_project(self.work / "project")

    @staticmethod
    def _msvc_env(scratch: Path) -> dict[str, str]:
        if shutil.which("cl"):
            return dict(os.environ)
        locator = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / (
            "Microsoft Visual Studio/Installer/vswhere.exe"
        )
        if not locator.is_file():
            raise RuntimeError(f"vswhere.exe not found at {locator}")
        vs = subprocess.check_output(
            [
                str(locator), "-latest", "-products", "*", "-utf8",
                "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                "-property", "installationPath",
            ],
            cwd=ROOT,
            encoding="utf-8",
        ).strip()
        vcvars = Path(vs) / "VC/Auxiliary/Build/vcvars64.bat"
        if not vs or not vcvars.is_file():
            raise RuntimeError(f"vcvars64.bat unavailable under {vs!r}")
        env = {
            k: os.environ[k]
            for k in (
                "SYSTEMROOT", "COMSPEC", "WINDIR", "PROGRAMDATA", "PROGRAMFILES",
                "PROGRAMFILES(X86)", "PROGRAMW6432", "PATHEXT", "SYSTEMDRIVE",
                "PROCESSOR_ARCHITECTURE",
            )
            if k in os.environ
        }
        system = Path(env["SYSTEMROOT"])
        tmp = scratch / "vc-tmp"
        tmp.mkdir(exist_ok=True)
        env.update(
            PATH=os.pathsep.join(map(str, [system / "System32", system, system / "System32/Wbem"])),
            TEMP=str(tmp),
            TMP=str(tmp),
            VSLANG="1033",
            VSCMD_SKIP_SENDTELEMETRY="1",
            NOVA_VCVARS=str(vcvars),
        )
        setup = subprocess.check_output(
            f'"{env["COMSPEC"]}" /d /u /c call "%NOVA_VCVARS%" >nul && set',
            cwd=ROOT,
            env=env,
            encoding="utf-16-le",
        )
        for line in setup.splitlines():
            name, _, value = line.partition("=")
            if name.upper() in {"PATH", "INCLUDE", "LIB", "LIBPATH", "VCTOOLSVERSION", "WINDOWSSDKVERSION"}:
                env[name.upper()] = value
        if not env.get("INCLUDE") or not env.get("LIB"):
            raise RuntimeError("vcvars64.bat failed to populate INCLUDE/LIB")
        return env

    @staticmethod
    def _cook_delivery(project: Path, stage: Path, *, target: str, profile: str,
                       inject_source_map: bool = False) -> tuple[dict, bytes, str]:
        index = scan_project(project)
        edges = check_resources(index, _V05_TOOL_PLAN, _RESOURCE_DESCRIPTIONS)
        graph = build_import_graph(index, resolve_groups(index), edges)
        compatibility = sha256(f"strip-test:{target}:{profile}:abi1".encode("utf-8")).hexdigest()
        catalog = write_catalog(stage, index, graph, target=target, compatibility=compatibility)
        content_rev = sha256((stage / "catalog.json").read_bytes()).hexdigest()
        build_id = sha256(f"strip-build:{target}:{profile}".encode("utf-8")).hexdigest()
        source_map_hex = sha256(f"strip-sources:{target}".encode("utf-8")).hexdigest()
        delivery = {
            "abi": 1,
            "buildId": build_id,
            "catalog": {"file": "catalog.json", "sha256": content_rev},
            "compatibility": compatibility,
            "contentRevision": content_rev,
            "linked": False,
            "packs": catalog["packs"],
            "profile": profile,
            "schema": "nova.library.delivery.v1",
            "target": target,
        }
        if profile == "development" or inject_source_map:
            delivery["sourceMap"] = {"file": "sources.json", "sha256": source_map_hex}
        delivery_raw = canonical(delivery)
        (stage / "delivery.json").write_bytes(delivery_raw)
        return delivery, delivery_raw, source_map_hex

    def test_cmake_option_defaults_off_and_delivery_guard_is_present(self):
        """CMake option NOVA_RESOURCES_SHIPPING_STRIP defaults OFF, forwards compile def, and exports property."""
        cmake_text = (ROOT / "engine/asset/library/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertRegex(
            cmake_text,
            r'option\(\s*NOVA_RESOURCES_SHIPPING_STRIP\s+"[^"]+"\s+OFF\s*\)',
        )
        self.assertIn(
            "$<$<BOOL:${NOVA_RESOURCES_SHIPPING_STRIP}>:NOVA_RESOURCES_SHIPPING_STRIP=1>",
            cmake_text,
        )
        self.assertRegex(
            cmake_text,
            r"EXPORT_PROPERTIES[^\n]*NOVA_RESOURCES_SHIPPING_STRIP",
        )

        delivery_text = (ROOT / "engine/asset/library/src/delivery.cpp").read_text(encoding="utf-8")
        self.assertIn("#if !defined(NOVA_RESOURCES_SHIPPING_STRIP) || !NOVA_RESOURCES_SHIPPING_STRIP", delivery_text)
        self.assertRegex(
            delivery_text,
            r"#else\s+if\s*\(\s*input\.profile\s*==\s*Profile::Development\s*\)\s*\{\s*"
            r"return\s+Fail\(\s*Status::Incompatible,\s*Fault::Version,\s*kFile,\s*0,\s*profileOffset\s*\);",
        )

    def test_msvc_strip_eliminates_rodata_strings_and_enforces_runtime_contract(self):
        """Compile delivery/resources/pack with and without NOVA_RESOURCES_SHIPPING_STRIP=1 and verify bytes + runtime."""
        bundle_args = []
        for target in ("windows", "web", "android", "ios"):
            ship_dir = self.work / f"ship-{target}"
            ship_d, ship_raw, _ = self._cook_delivery(self.project, ship_dir, target=target, profile="shipping")
            dev_dir = self.work / f"dev-{target}"
            dev_d, dev_raw, dev_map_hex = self._cook_delivery(
                self.project, dev_dir, target=target, profile="development"
            )
            profile_marker = b'"profile":'
            profile_pos = dev_raw.index(profile_marker) + len(profile_marker)
            leaked_dir = self.work / f"leaked-{target}"
            _, leaked_raw, _ = self._cook_delivery(
                self.project, leaked_dir, target=target, profile="shipping", inject_source_map=True
            )
            bundle_args.extend([
                str(ship_dir),
                ship_d["compatibility"],
                sha256(ship_raw).hexdigest(),
                str(dev_dir),
                dev_d["compatibility"],
                sha256(dev_raw).hexdigest(),
                dev_map_hex,
                str(profile_pos),
                str(leaked_dir),
                sha256(leaked_raw).hexdigest(),
            ])

        includes = [
            ROOT / "engine/asset/library/public",
            ROOT / "engine/asset/library/src",
            ROOT / "engine/asset",
            ROOT / "engine/foundation",
            ROOT / "engine/library/public",
        ]
        core_sources = [
            ROOT / "engine/asset/library/src/delivery.cpp",
            ROOT / "engine/asset/library/src/pack.cpp",
            ROOT / "engine/asset/library/src/block.cpp",
            ROOT / "engine/asset/library/src/catalog_json.cpp",
            ROOT / "engine/asset/library/src/catalog_assets.cpp",
            ROOT / "engine/asset/library/src/catalog_graph.cpp",
        ]
        resources_cpp = ROOT / "engine/asset/library/src/resources.cpp"

        env = self._msvc_env(self.work) if os.name == "nt" else dict(os.environ)
        for mode, extra_defs, expect_stripped in (
            ("unstripped_default", [], False),
            ("unstripped_explicit_zero", ["NOVA_RESOURCES_SHIPPING_STRIP=0"], False),
            ("stripped_enabled", ["NOVA_RESOURCES_SHIPPING_STRIP=1"], True),
        ):
            with self.subTest(mode=mode):
                build_dir = self.work / f"build-{mode}"
                build_dir.mkdir()
                harness_cpp = build_dir / "harness.cpp"
                harness_cpp.write_text(_HARNESS_CPP, encoding="utf-8")
                exe = build_dir / ("strip_check.exe" if os.name == "nt" else "strip_check")
                obj_ext = ".obj" if os.name == "nt" else ".o"

                if os.name == "nt":
                    cl = shutil.which("cl", path=env["PATH"]) or "cl"
                    base_flags = [
                        cl, "/nologo", "/std:c++20", "/W4", "/WX", "/permissive-", "/GR-", "/EHs-c-",
                        "/utf-8", "/D_HAS_EXCEPTIONS=0",
                        *[f"/D{d}" for d in extra_defs],
                        *[f"/I{inc}" for inc in includes],
                    ]
                    # Compile resources.cpp, delivery.cpp, and pack.cpp into individual objects to inspect each .obj.
                    for src in (resources_cpp, *core_sources, harness_cpp):
                        obj = build_dir / (src.stem + obj_ext)
                        comp = subprocess.run(
                            [*base_flags, "/c", str(src), f"/Fo{obj}"],
                            cwd=build_dir, env=env, capture_output=True, encoding="utf-8", timeout=120,
                        )
                        self.assertEqual(comp.returncode, 0, f"{src.name}:\n{comp.stdout}{comp.stderr}")

                    link_objs = [str(build_dir / (s.stem + obj_ext)) for s in (*core_sources, harness_cpp)]
                    link = subprocess.run(
                        [cl, "/nologo", *link_objs, f"/Fe{exe}"],
                        cwd=build_dir, env=env, capture_output=True, encoding="utf-8", timeout=120,
                    )
                    self.assertEqual(link.returncode, 0, link.stdout + link.stderr)
                else:
                    cxx = shutil.which("clang++") or shutil.which("g++")
                    if not cxx:
                        self.skipTest("No C++20 compiler available on non-Windows host")
                    base_flags = [
                        cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions",
                        *[f"-D{d}" for d in extra_defs],
                        *[f"-I{inc}" for inc in includes],
                    ]
                    for src in (resources_cpp, *core_sources, harness_cpp):
                        obj = build_dir / (src.stem + obj_ext)
                        comp = subprocess.run(
                            [*base_flags, "-c", str(src), "-o", str(obj)],
                            cwd=build_dir, env=env, capture_output=True, encoding="utf-8", timeout=120,
                        )
                        self.assertEqual(comp.returncode, 0, f"{src.name}:\n{comp.stdout}{comp.stderr}")
                    link_objs = [str(build_dir / (s.stem + obj_ext)) for s in (*core_sources, harness_cpp)]
                    link = subprocess.run(
                        [cxx, *link_objs, "-o", str(exe)],
                        cwd=build_dir, env=env, capture_output=True, encoding="utf-8", timeout=120,
                    )
                    self.assertEqual(link.returncode, 0, link.stdout + link.stderr)

                delivery_obj_bytes = (build_dir / ("delivery" + obj_ext)).read_bytes()
                resources_obj_bytes = (build_dir / ("resources" + obj_ext)).read_bytes()
                pack_obj_bytes = (build_dir / ("pack" + obj_ext)).read_bytes()
                exe_bytes = exe.read_bytes()

                # resources.obj and pack.obj must never carry these literals in any mode.
                for name, blob in (("resources.obj", resources_obj_bytes), ("pack.obj", pack_obj_bytes)):
                    self.assertEqual(blob.lower().count(b"sources.json"), 0, f"{name} leaked sources.json")
                    self.assertEqual(blob.lower().count(b"sourcemap"), 0, f"{name} leaked sourceMap")

                if expect_stripped:
                    for name, blob in (("delivery.obj", delivery_obj_bytes), (exe.name, exe_bytes)):
                        self.assertEqual(blob.count(b"sources.json"), 0, f"{name} still contains sources.json")
                        self.assertEqual(blob.count(b"sourceMap"), 0, f"{name} still contains sourceMap")
                        self.assertEqual(blob.lower().count(b"sources.json"), 0, f"{name} case-variant sources.json")
                        self.assertEqual(blob.lower().count(b"sourcemap"), 0, f"{name} case-variant sourceMap")
                else:
                    # Positive control: unstripped build MUST contain both literals so the scan cannot false-pass.
                    self.assertGreater(delivery_obj_bytes.count(b"sources.json"), 0)
                    self.assertGreater(delivery_obj_bytes.count(b"sourceMap"), 0)
                    self.assertGreater(exe_bytes.count(b"sources.json"), 0)
                    self.assertGreater(exe_bytes.count(b"sourceMap"), 0)

                run = subprocess.run(
                    [str(exe), "1" if expect_stripped else "0", *bundle_args],
                    cwd=build_dir,
                    capture_output=True,
                    encoding="utf-8",
                    timeout=60,
                )
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                self.assertIn(f"SHIPPING_STRIP_CHECK_OK stripped={1 if expect_stripped else 0}", run.stdout)


if __name__ == "__main__":
    unittest.main()
