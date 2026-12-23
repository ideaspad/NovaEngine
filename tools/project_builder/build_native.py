"""Build a signed Runtime2D input set into a developer candidate. No publishing or OS signing."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys

# Keep the CLI's template, Python helpers and engine inputs in the same checkout.
if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parent))

from nova_builder.spine_admission import admitted_checkout, official_spine_required
from nova_builder.manifest import validate_manifest
from nova_builder.path_safety import safe_join
from nova_builder.prewarm_v2 import read_builtin_passes
from nova_builder.toolchain_lock import (
    SPINE_COMMIT, SPINE_CPP_SHA256, SPINE_LICENSE_SHA256, load_inventory, locked_spine_checkout,
    verify_toolchain_lock,
)


ROOT = Path(__file__).resolve().parents[2]
UNITS = frozenset(("native_package.cpp", "nova_project_rules.das.cpp", "nova_project_rules.das.h",
                   "runtime2d_nano_aot_host.cpp", "runtime2d_nano_aot_host.hpp"))
OPTIONAL = frozenset(("nova_project_rules.das.cpp.original", "nova_project_rules.das.h.original"))
PLATFORMS = {
    ("windows", "D3D12"): ("nova_windows_dx12", "nova_windows_dx12.exe"),
    ("android", "GLES3"): ("nova_android_shell", "libnova_android_shell.so"),
    ("android", "Vulkan"): ("nova_android_shell", "libnova_android_shell.so"),
}


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def unique(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate field: {key}")
        result[key] = value
    return result


def verify_generated(gen, manifest):
    index = gen / "native_package.json"
    if index.is_symlink() or digest(index) != manifest.get("nativePackageSha256"):
        raise ValueError("Generated input index does not match signed nativePackageSha256")
    meta = json.loads(index.read_bytes(), object_pairs_hook=unique)
    target = manifest["target"]
    backend = manifest["capabilityTable"]["gpuBackend"]
    if (target, backend) not in PLATFORMS:
        raise ValueError("Unsupported native target/backend")
    libraries = [a for a in manifest["artifacts"] if a["path"].endswith(".nvsh")]
    if len(libraries) != 1:
        raise ValueError("Expected one builtin NVSH")
    warm = manifest["prewarmManifest"]
    # validate_manifest has already matched each count and project material to
    # the actual NVSH/prewarm data. Keep the exact baseline for builtin-only games.
    counts = tuple(warm.get(k) for k in ("totalVariants", "programCount", "pipelineCount"))
    baseline = (4, 2, 10)
    if manifest.get("projectShaderMaterials"):
        if any(type(n) is not int or n < minimum for n, minimum in zip(counts, baseline)) or counts == baseline:
            raise ValueError("Runtime2D requires builtin and project shader coverage")
    elif counts != baseline:
        raise ValueError("Runtime2D requires four stages, two programs and ten pipelines")
    expected = dict(target=target, backend=backend, buildId=manifest["buildId"],
                    program=manifest["staticProgramManifest"]["programHash"],
                    prewarm=warm["sha256"], nvsh=libraries[0]["sha256"])
    for field, value in expected.items():
        if not value or meta.get(field) != value:
            raise ValueError(f"Native package mismatch: {field}")
    files = meta["files"]
    if not UNITS.issubset(files) or set(files) - UNITS - OPTIONAL:
        raise ValueError("Unexpected compilation unit list")
    # Unlisted local headers can shadow vendor or engine headers during compilation.
    if {p.name for p in gen.iterdir()} != set(files) | {index.name}:
        raise ValueError("Unexpected entry in generated source directory")
    for name, sha in files.items():
        path = gen / name
        if path.is_symlink() or not path.is_file() or digest(path) != sha:
            raise ValueError(f"Native unit mismatch: {name}")
    return expected


def verify_spine_vendor(args, identity):
    return admitted_checkout(getattr(args, "spine_vendor_dir", None),
                             required=bool(identity.get("requireOfficialSpineVendor")))


def verify_inputs(package, gen, public_key):
    path = package / "build-manifest.json"
    before = digest(path)
    if not re.fullmatch("[0-9a-fA-F]{64}", public_key):
        raise ValueError("Supply the trusted Ed25519 public key as 64 hex digits")
    result = validate_manifest(path, trusted_public_keys_hex={public_key.lower()})
    if not (result["ok"] and result["signatureVerified"] and result["signingKeyTrusted"]):
        raise ValueError(f"Trusted signed manifest required: {result['errors']}")
    manifest = json.loads(path.read_bytes(), object_pairs_hook=unique)
    identity = verify_generated(gen, manifest)
    identity["requireOfficialSpineVendor"] = official_spine_required(manifest)
    if manifest.get("projectShaderMaterials"):
        # More pipelines are legal only alongside the complete Runtime2D set.
        shaders = safe_join(package, manifest["prewarmManifest"]["path"], label="native prewarm")
        raw = shaders.read_bytes()
        if hashlib.sha256(raw).hexdigest() != identity["prewarm"]:
            raise ValueError("Native prewarm changed during verification")
        verify_builtin_coverage(json.loads(raw, object_pairs_hook=unique))
    if before != digest(path):
        raise ValueError("Manifest changed during verification")
    if "toolchainLockSha256" in manifest:
        identity.update(toolchainLockSha256=manifest["toolchainLockSha256"],
                        toolchainTarget=manifest["toolchainTarget"])
    return dict(identity, manifestSha256=before, nativePackageSha256=manifest["nativePackageSha256"])


def verify_builtin_coverage(prewarm):
    expected = {row["materialId"]: row for row in read_builtin_passes()}
    for source, material, pass_id, scene, tier, slots, _ in prewarm["uses"]:
        if source == "builtin":
            row = expected.pop(material, None)
            if (not row or pass_id != row["passId"] or [tier, scene] not in row["usage"]
                    or slots not in row["slotCounts"]):
                raise ValueError(f"Unexpected Runtime2D builtin: {material}")
    if expected:
        raise ValueError(f"Missing Runtime2D builtins: {sorted(expected)}")


def native_lock(args, identity):
    """Bind compilation to the approved export inventory. Unlocked exports stay separate."""
    supplied = (args.toolchain_lock, args.toolchain_sha256, args.toolchain_inventory)
    if "toolchainLockSha256" not in identity:
        if any(arg is not None for arg in supplied):
            raise ValueError("Cannot attach a lock after an unlocked export. Re-export with the lock.")
        return None
    if not all(supplied) or args.toolchain_sha256 != identity["toolchainLockSha256"]:
        raise ValueError("Locked export requires its original toolchain lock, approval digest and inventory")
    inv = load_inventory(args.toolchain_inventory)
    key = identity["toolchainTarget"]
    verified = verify_toolchain_lock(
        args.toolchain_lock, args.toolchain_sha256, inv, target=identity["target"],
        backend_type=identity["backend"], profile=key["profile"], abi=key["abi"],
        configuration="Release", source_root=ROOT)
    if verified["toolchainTarget"] != key:
        raise ValueError("Native target differs from signed toolchain target")

    def location(group, name):
        if name not in group:
            raise ValueError(f"Missing native compilation input in lock: {name}")
        return Path(group[name]["path"]).resolve(strict=True)

    def match(group, name, supplied_path):
        if location(group, name) != supplied_path.resolve():
            raise ValueError(f"Native {name} path differs from verified inventory")

    tools, deps = inv["tools"], inv["dependencies"]
    match(deps, "dascript", args.dascript)
    match(deps, "rmlui", args.rmlui)
    if identity.get("requireOfficialSpineVendor"):
        if locked_spine_checkout(inv) != args.spine_vendor_dir.resolve(strict=True):
            raise ValueError("Native spine-cpp path differs from verified inventory")
    android = identity["target"] == "android"
    if android:
        if not args.ndk or location(inv["sdk"]["components"], "ndk").parent != args.ndk.resolve(strict=True):
            raise ValueError("Native NDK differs from verified inventory")
        match(inv["sdk"]["components"], "android.toolchain.cmake",
              args.ndk / "build/cmake/android.toolchain.cmake")
        if identity["backend"] == "Vulkan":
            if not args.vma:
                raise ValueError("Vulkan requires --vma")
            match(deps, "vma", args.vma / "vk_mem_alloc.h")
    else:
        # cl/link consume the developer prompt's search paths. Checking a copy
        # in the inventory alone cannot establish which SDK will be used.
        if os.environ.get("WindowsSDKVersion", "").rstrip("\\/") != inv["sdk"]["build"]:
            raise ValueError("WindowsSDKVersion differs from verified inventory")
        for variable, names in (("INCLUDE", ("d3d12.h", "dxgi1_6.h")), ("LIB", ("d3d12.lib", "dxgi.lib"))):
            roots = [Path(part.strip('"')) for part in os.environ.get(variable, "").split(os.pathsep) if part]
            for name in names:
                selected = next((base / name for base in roots if (base / name).is_file()), None)
                if selected is None:
                    raise ValueError(f"Missing {name} from {variable} search path")
                match(inv["sdk"]["components"], name, selected)
    for key in ("CC", "CXX", "CFLAGS", "CXXFLAGS", "LDFLAGS", "CL", "_CL_", "LINK", "_LINK_",
                "CMAKE_TOOLCHAIN_FILE", "CMAKE_PROJECT_INCLUDE", "CMAKE_PROJECT_INCLUDE_BEFORE",
                "CMAKE_C_COMPILER_LAUNCHER", "CMAKE_CXX_COMPILER_LAUNCHER"):
        if os.environ.get(key):
            raise ValueError(f"{key}: untracked native toolchain override")

    paths = {
        "CMAKE_MAKE_PROGRAM": location(tools, "ninja"),
        "CMAKE_C_COMPILER": location(tools, "clang" if android else "cl"),
        "CMAKE_CXX_COMPILER": location(tools, "clangxx" if android else "cl"),
        "CMAKE_LINKER": location(tools, "ld.lld" if android else "link"),
    }
    if android and any(not path.is_relative_to(args.ndk.resolve()) for k, path in paths.items()
                       if k != "CMAKE_MAKE_PROGRAM"):
        raise ValueError("Android compiler and linker must come from the selected NDK")
    # Retain clang++ spelling even where the driver is a symlink to clang.
    if android:
        paths["CMAKE_CXX_COMPILER"] = Path(tools["clangxx"]["path"])
    join = subprocess.list2cmdline if os.name == "nt" else shlex.join
    flags = inv["options"]
    code = join(flags["compile"] + flags["optimization"] + flags["debug"])
    link = join(flags["link"])
    return dict(cmake=location(tools, "cmake"), paths=paths, sourceSha256=inv["sourceSha256"],
                flags={"CMAKE_CXX_FLAGS": code, "CMAKE_EXE_LINKER_FLAGS": link,
                       "CMAKE_SHARED_LINKER_FLAGS": link})


def verify_configured_tools(out, lock):
    cache = (out / "CMakeCache.txt").read_text(encoding="utf-8")
    entries = unique(re.findall(r"^([A-Z_]+):[A-Z]+=(.*)$", cache, re.M))
    for key, path in lock["paths"].items():
        if key not in entries or Path(entries[key]).resolve(strict=True) != path.resolve(strict=True):
            raise ValueError(f"Configured {key} differs from native lock")
    for key, flags in lock["flags"].items():
        if entries.get(key) != flags:
            raise ValueError(f"Configured {key} differs from native lock")


def verify_binary(path, target):
    with path.open("rb") as stream:
        head = stream.read(64)
        if target == "windows" and len(head) == 64 and head[:2] == b"MZ":
            stream.seek(int.from_bytes(head[60:64], "little"))
            pe = stream.read(26)
            if (len(pe) == 26 and pe[:6] == b"PE\0\0\x64\x86" and pe[24:] == b"\x0b\x02"
                    and not int.from_bytes(pe[22:24], "little") & 0x2000):
                return
        if (target == "android" and len(head) == 64 and head[:6] == b"\x7fELF\x02\x01"
                and head[16:20] == b"\x03\0\xb7\0"):
            return
    raise ValueError(f"Wrong binary format or architecture: {path.name}")


def build(args):
    gen, package, out = (p.resolve(strict=True) for p in (args.native_package_dir, args.package, args.output.parent))
    out = (out / args.output.name).resolve()
    for directory in (ROOT, gen, package):
        if out.is_relative_to(directory) or directory.is_relative_to(out):
            raise ValueError("Choose a separate out-of-tree build directory")
    identity = verify_inputs(package, gen, args.trusted_public_key)
    vendor = verify_spine_vendor(args, identity)
    lock = native_lock(args, identity)
    target, backend = identity["target"], identity["backend"]
    unit, filename = PLATFORMS[target, backend]
    opts = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_TESTING=OFF",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", f"-DNOVA_TARGET={target}", f"-DNOVA_BACKEND={backend}",
            f"-DNOVA_NATIVE_PACKAGE_DIR={gen.as_posix()}", f"-DDASCRIPT_DIR={args.dascript.resolve(strict=True).as_posix()}",
            f"-DRMLUI_SOURCE_DIR={args.rmlui.resolve(strict=True).as_posix()}"]
    opts.append("-DNOVA_ENABLE_SPINE:BOOL=" + ("ON" if vendor else "OFF"))
    if vendor:
        opts.append(f"-DNOVA_SPINE_VENDOR_DIR:PATH={vendor.as_posix()}")
    if target == "android":
        if not args.ndk or (backend == "Vulkan" and not args.vma):
            raise ValueError("Android requires --ndk, Vulkan additionally requires --vma")
        toolchain = (args.ndk / "build/cmake/android.toolchain.cmake").resolve(strict=True)
        opts.extend([f"-DCMAKE_TOOLCHAIN_FILE={toolchain.as_posix()}", "-DANDROID_ABI=arm64-v8a",
                     "-DANDROID_PLATFORM=android-29", "-DANDROID_STL=c++_static"])
        if backend == "Vulkan":
            opts.append(f"-DNOVA_VMA_INCLUDE={args.vma.resolve(strict=True).as_posix()}")
    if args.jobs < 1:
        raise ValueError("--jobs must be positive")
    cmake = "cmake"
    if lock:
        cmake = str(lock["cmake"])
        opts.extend(f"-D{k}:FILEPATH={path.as_posix()}" for k, path in lock["paths"].items())
        opts.extend(f"-D{k}:STRING={value}" for k, value in lock["flags"].items())
    if args.check_only:
        print(json.dumps(identity, sort_keys=True))
        return
    out.mkdir()
    commands = [[cmake, "-S", str(ROOT), "-B", str(out), *opts],
                [cmake, "--build", str(out), "--target", unit, "--parallel", str(args.jobs)]]
    with (out / "build.log").open("xb") as log:
        for command in commands:
            subprocess.run(command, cwd=out, stdout=log, stderr=subprocess.STDOUT, check=True)
            if vendor:
                verify_configured_tools(out, {"paths": {"NOVA_SPINE_VENDOR_DIR": vendor},
                                              "flags": {"NOVA_ENABLE_SPINE": "ON"}})
                if verify_spine_vendor(args, identity) != vendor:
                    raise ValueError("Spine checkout changed during build")
            if lock:
                verify_configured_tools(out, lock)
                if native_lock(args, identity) != lock:
                    raise ValueError("Native compilation inputs changed during build")
    binaries = list(out.rglob(filename))
    if len(binaries) != 1:
        raise ValueError(f"Expected exactly one {filename}")
    binary = binaries[0]
    verify_binary(binary, target)
    if identity != verify_inputs(package, gen, args.trusted_public_key):
        raise ValueError("Input changed during build")
    report = dict(identity, binary=binary.relative_to(out).as_posix(), binarySha256=digest(binary),
                  binaryBytes=binary.stat().st_size, commands=commands, releaseApproved=False,
                  status="developer_candidate", nativeInputsVerified=bool(lock))
    if lock:
        report.update(sourceSha256=lock["sourceSha256"], cmakeCacheSha256=digest(out / "CMakeCache.txt"),
                      compileCommandsSha256=digest(out / "compile_commands.json"))
    if vendor:
        report.update(spineVendorCommit=SPINE_COMMIT, spineCppSha256=SPINE_CPP_SHA256,
                      spineLicenseSha256=SPINE_LICENSE_SHA256)
    (out / "native_build.json").write_text(json.dumps(report, indent=2), "utf-8")
    print(out / "native_build.json")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("package", "native-package-dir", "output", "dascript", "rmlui"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--trusted-public-key", required=True)
    parser.add_argument("--toolchain-lock", type=Path)
    parser.add_argument("--toolchain-inventory", type=Path)
    parser.add_argument("--toolchain-sha256")
    parser.add_argument("--ndk", type=Path)
    parser.add_argument("--vma", type=Path)
    parser.add_argument("--spine-vendor-dir", type=Path, help="Admitted official spine-runtimes 4.2 checkout root")
    parser.add_argument("--jobs", type=int, default=3)
    parser.add_argument("--check-only", action="store_true")
    try:
        build(parser.parse_args())
    except (OSError, ValueError, KeyError, TypeError, subprocess.CalledProcessError) as exc:
        print(f"Native candidate rejected: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
