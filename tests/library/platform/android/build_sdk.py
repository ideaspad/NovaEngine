"""Cross-compile and install the full Android arm64-v8a Nova library SDK.

Installs Runtime, Modules, Halo (ship), Language, World,
Resources/WorldResources (full development prefix in <sdk>/resources with
NOVA_RESOURCES_SHIPPING_STRIP=OFF and shipping-stripped prefix in
<sdk>/resources/ship with NOVA_RESOURCES_SHIPPING_STRIP=ON), and Graphics
(GLES3 dev/ship + Vulkan 1.1/1.3 dev/ship) into a fresh out-of-repo directory
and writes a pinned sdk.json file inventory plus sdk_meta.json metadata.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[4]


def _sha(path: Path) -> str:
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def _inventory(root: Path) -> dict[str, str]:
    result = {}
    for p in sorted(root.rglob("*")):
        if p.is_file():
            result[p.relative_to(root).as_posix()] = _sha(p)
    return result


def _run(work: Path, label: str, cmd: list[str], env: dict) -> None:
    log = work / f"{label}.log"
    with log.open("xb") as out:
        proc = subprocess.run(cmd, cwd=work, env=env, stdout=out, stderr=subprocess.STDOUT)
    if proc.returncode != 0:
        tail = log.read_text(encoding="utf-8", errors="replace").splitlines()[-40:]
        raise RuntimeError(f"{label} exited {proc.returncode} (see {log}):\n" + "\n".join(tail))


def _cmake_install(work: Path, name: str, source: Path, prefix: Path, toolchain: Path,
                   extra_args: list[str], jobs: int, env: dict) -> None:
    bdir = work / f"build-{name}"
    bdir.mkdir(parents=True)
    _run(work, f"{name}-cfg", [
        "cmake", "-G", "Ninja",
        "-S", str(source),
        "-B", str(bdir),
        f"-DCMAKE_TOOLCHAIN_FILE={toolchain}",
        "-DANDROID_ABI=arm64-v8a",
        "-DANDROID_PLATFORM=android-29",
        "-DCMAKE_BUILD_TYPE=Release",
        f"-DCMAKE_INSTALL_PREFIX={prefix}",
        f"-DPython3_EXECUTABLE={sys.executable}",
        *extra_args,
    ], env)
    _run(work, f"{name}-build", ["cmake", "--build", str(bdir), "--parallel", str(jobs)], env)
    _run(work, f"{name}-install", ["cmake", "--install", str(bdir)], env)


def plan_sdk_steps(*, sdk: Path, vma: Path, glslc: Path, repo_root: Path = ROOT) -> list[dict]:
    """Return the deterministic 11-step Android arm64-v8a SDK CMake install plan."""
    runtime_dir = sdk / "runtime"
    modules_dir = sdk / "modules"
    ship_dir = sdk / "ship"
    language_dir = sdk / "language"
    world_dir = sdk / "world"
    resources_dir = sdk / "resources"
    resources_ship_dir = sdk / "resources/ship"

    steps: list[dict] = [
        {
            "name": "runtime",
            "source": repo_root / "cmake/library",
            "prefix": runtime_dir,
            "extraArgs": [],
        },
        {
            "name": "modules",
            "source": repo_root / "engine/extension/package",
            "prefix": modules_dir,
            "extraArgs": [
                f"-DNovaRuntime_DIR={(runtime_dir / 'lib/cmake/NovaRuntime').as_posix()}",
            ],
        },
        {
            "name": "halo",
            "source": repo_root / "tests/library/metadata",
            "prefix": ship_dir,
            "extraArgs": [
                "-DNOVA_HALO_DEVELOPMENT=OFF",
                f"-DNovaModules_DIR={(modules_dir / 'lib/cmake/NovaModules').as_posix()}",
            ],
        },
        {
            "name": "language",
            "source": repo_root / "engine/scripting/language",
            "prefix": language_dir,
            "extraArgs": [
                f"-DNovaRuntime_DIR={(runtime_dir / 'lib/cmake/NovaRuntime').as_posix()}",
                f"-DNovaHalo_DIR={(ship_dir / 'lib/cmake/NovaHalo').as_posix()}",
            ],
        },
        {
            "name": "world",
            "source": repo_root / "engine/scene/library",
            "prefix": world_dir,
            "extraArgs": [
                f"-DNovaRuntime_DIR={(runtime_dir / 'lib/cmake/NovaRuntime').as_posix()}",
                f"-DNovaModules_DIR={(modules_dir / 'lib/cmake/NovaModules').as_posix()}",
            ],
        },
        {
            "name": "resources",
            "source": repo_root / "engine/asset/library",
            "prefix": resources_dir,
            "extraArgs": [
                "-DNOVA_RESOURCES_WORLD=ON",
                "-DNOVA_RESOURCES_SHIPPING_STRIP=OFF",
                f"-DNovaRuntime_DIR={(runtime_dir / 'lib/cmake/NovaRuntime').as_posix()}",
                f"-DNovaWorld_DIR={(world_dir / 'lib/cmake/NovaWorld').as_posix()}",
            ],
        },
        {
            "name": "resources-ship",
            "source": repo_root / "engine/asset/library",
            "prefix": resources_ship_dir,
            "extraArgs": [
                "-DNOVA_RESOURCES_WORLD=ON",
                "-DNOVA_RESOURCES_SHIPPING_STRIP=ON",
                f"-DNovaRuntime_DIR={(runtime_dir / 'lib/cmake/NovaRuntime').as_posix()}",
                f"-DNovaWorld_DIR={(world_dir / 'lib/cmake/NovaWorld').as_posix()}",
            ],
        },
    ]

    for backend in ("gles3", "vulkan"):
        for profile, shipping, res_prefix in (
            ("dev", "OFF", resources_dir),
            ("ship", "ON", resources_ship_dir),
        ):
            extra = [
                f"-DNovaRuntime_DIR={(runtime_dir / 'lib/cmake/NovaRuntime').as_posix()}",
                f"-DNovaWorld_DIR={(world_dir / 'lib/cmake/NovaWorld').as_posix()}",
                f"-DNovaResources_DIR={(res_prefix / 'lib/cmake/NovaResources').as_posix()}",
                "-DNOVA_GRAPHICS_TESTS=OFF",
                "-DNOVA_GRAPHICS_TRACE=OFF",
                f"-DNOVA_ANDROID_BACKEND={backend}",
                f"-DNOVA_SHIPPING={shipping}",
            ]
            if backend == "vulkan":
                extra += [
                    f"-DNOVA_VMA_INCLUDE={vma.as_posix()}",
                    f"-DNOVA_GLSLC={glslc.as_posix()}",
                ]
            steps.append({
                "name": f"graphics-{backend}-{profile}",
                "source": repo_root / "engine/rendering/library",
                "prefix": sdk / "graphics" / backend / profile,
                "extraArgs": extra,
            })
    return steps


def build_android_sdk(*, out: Path, ndk: Path, vma: Path, jobs: int) -> dict:
    out = out.resolve()
    if out.exists():
        raise ValueError(f"output directory already exists: {out}")
    toolchain = ndk.resolve(strict=True) / "build/cmake/android.toolchain.cmake"
    if not toolchain.is_file():
        raise ValueError(f"missing android.toolchain.cmake at {toolchain}")
    host_tag = "windows-x86_64" if sys.platform == "win32" else "linux-x86_64"
    glslc = ndk.resolve() / "shader-tools" / host_tag / ("glslc.exe" if sys.platform == "win32" else "glslc")
    if not glslc.is_file():
        raise ValueError(f"missing glslc at {glslc}")
    vma = vma.resolve(strict=True)
    if not (vma / "vk_mem_alloc.h").is_file():
        raise ValueError(f"missing vk_mem_alloc.h in {vma}")

    out.mkdir(parents=True)
    work = out / "work"
    sdk = out / "sdk"
    work.mkdir()
    sdk.mkdir()

    env = os.environ.copy()
    for k in ("CMAKE_PREFIX_PATH", "CMAKE_TOOLCHAIN_FILE", "CXXFLAGS", "LDFLAGS"):
        env.pop(k, None)

    for step in plan_sdk_steps(sdk=sdk, vma=vma, glslc=glslc):
        _cmake_install(work, step["name"], step["source"], step["prefix"], toolchain, step["extraArgs"], jobs, env)

    files = _inventory(sdk)
    required_resources = (
        "resources/lib/libnova_resources.a",
        "resources/lib/libnova_world_resources.a",
        "resources/ship/lib/libnova_resources.a",
        "resources/ship/lib/libnova_world_resources.a",
    )
    missing_res = [rel for rel in required_resources if rel not in files]
    if missing_res:
        raise RuntimeError(f"installed Android SDK missing NovaResources archives: {missing_res}")

    # sdk.json MUST remain a flat {rel_path: sha256} inventory matching platform.py::export().
    # Every file under resources/ship/ is recorded directly in sdk.json; structured metadata
    # (including resourcesShip) is written to sibling sdk_meta.json and returned in stdout JSON.
    manifest_bytes = (json.dumps(files, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    manifest_path = out / "sdk.json"
    manifest_path.write_bytes(manifest_bytes)
    pin = hashlib.sha256(manifest_bytes).hexdigest()

    resources_ship = {
        "prefix": "resources/ship",
        "lib": "resources/ship/lib/libnova_resources.a",
        "worldLib": "resources/ship/lib/libnova_world_resources.a",
        "cmakeDir": "resources/ship/lib/cmake/NovaResources",
        "sha256": files["resources/ship/lib/libnova_resources.a"],
        "worldSha256": files["resources/ship/lib/libnova_world_resources.a"],
        "shippingStrip": True,
    }
    meta = {
        "schema": "nova.platform.android.sdk_meta.v1",
        "target": "android",
        "abi": "arm64-v8a",
        "sdkPin": pin,
        "files": len(files),
        "resourcesShip": resources_ship,
    }
    meta_bytes = (json.dumps(meta, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    meta_path = out / "sdk_meta.json"
    meta_path.write_bytes(meta_bytes)
    meta_pin = hashlib.sha256(meta_bytes).hexdigest()

    return {
        "sdk": str(sdk),
        "sdkJson": str(manifest_path),
        "sdkPin": pin,
        "sdkMeta": str(meta_path),
        "sdkMetaPin": meta_pin,
        "files": len(files),
        "resourcesShip": resources_ship,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--ndk", type=Path, required=True)
    parser.add_argument("--vma", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args(argv)
    try:
        res = build_android_sdk(out=args.out, ndk=args.ndk, vma=args.vma, jobs=args.jobs)
    except (OSError, ValueError, RuntimeError) as exc:
        print(f"Android SDK build failed: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(res, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
