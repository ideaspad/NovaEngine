"""Build a signed Runtime2D input set into a developer candidate. No publishing or OS signing."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys

from nova_builder.manifest import validate_manifest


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
    if (warm.get("totalVariants"), warm.get("programCount"), warm.get("pipelineCount")) != (4, 2, 10):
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
    if before != digest(path):
        raise ValueError("Manifest changed during verification")
    return dict(identity, manifestSha256=before, nativePackageSha256=manifest["nativePackageSha256"])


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
    target, backend = identity["target"], identity["backend"]
    unit, filename = PLATFORMS[target, backend]
    opts = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_TESTING=OFF",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", f"-DNOVA_TARGET={target}", f"-DNOVA_BACKEND={backend}",
            f"-DNOVA_NATIVE_PACKAGE_DIR={gen.as_posix()}", f"-DDASCRIPT_DIR={args.dascript.resolve(strict=True).as_posix()}",
            f"-DRMLUI_SOURCE_DIR={args.rmlui.resolve(strict=True).as_posix()}"]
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
    if args.check_only:
        print(json.dumps(identity, sort_keys=True))
        return
    out.mkdir()
    commands = [["cmake", "-S", str(ROOT), "-B", str(out), *opts],
                ["cmake", "--build", str(out), "--target", unit, "--parallel", str(args.jobs)]]
    with (out / "build.log").open("xb") as log:
        for command in commands:
            subprocess.run(command, cwd=out, stdout=log, stderr=subprocess.STDOUT, check=True)
    binaries = list(out.rglob(filename))
    if len(binaries) != 1:
        raise ValueError(f"Expected exactly one {filename}")
    binary = binaries[0]
    verify_binary(binary, target)
    if identity != verify_inputs(package, gen, args.trusted_public_key):
        raise ValueError("Input changed during build")
    report = dict(identity, binary=binary.relative_to(out).as_posix(), binarySha256=digest(binary),
                  binaryBytes=binary.stat().st_size, commands=commands, releaseApproved=False,
                  status="developer_candidate")
    (out / "native_build.json").write_text(json.dumps(report, indent=2), "utf-8")
    print(out / "native_build.json")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("package", "native-package-dir", "output", "dascript", "rmlui"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--trusted-public-key", required=True)
    parser.add_argument("--ndk", type=Path)
    parser.add_argument("--vma", type=Path)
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
