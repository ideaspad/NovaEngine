"""Pack a reproducible offline iOS source snapshot alongside the frozen v1 handoff.

Give the recipient the archive SHA-256 independently. Run verify from a trusted
copy of this script and check_mac_handoff_bundle.py before running any payload.
"""
from __future__ import annotations

import argparse
from hashlib import sha256
import io
import json
from pathlib import Path
import tempfile
import zipfile

import check_mac_handoff_bundle as v1


# Explicit inputs only. A checkout may also contain private keys, provisioning
# profiles, unrelated developer changes and build outputs. Never walk it.
_EXTRA = {
    "cmake": "NovaMsvcIncludes.cmake",
    "cmake/library": "CMakeLists.txt NovaRuntimeConfig.cmake.in NovaWindowsCompiler.cmake nova_runtime.cmake",
    "docs/architecture/target": "language.md",
    "engine/asset/library": "CMakeLists.txt NovaResourcesConfig.cmake.in",
    "engine/asset/library/public/nova": (
        "resources_change.hpp world_resources_bridge.hpp world_update_bridge.hpp"
    ),
    "engine/asset/library/src": (
        "batches.cpp block.cpp candidate.cpp catalog.hpp catalog_assets.cpp catalog_graph.cpp "
        "catalog_json.cpp change_plan.cpp changes.cpp changes.hpp owner_read.hpp requests.cpp "
        "residency.cpp retired.cpp store.hpp texture_port.cpp texture_port.hpp"
    ),
    "engine/asset/private": "sha256.hpp",
    "engine/bridges/registration": "generate.py",
    "engine/bridges/resources": "resource_service.cpp world_resources.cpp",
    "engine/bridges/scene": "world_draw.cpp world_service.cpp",
    "engine/extension/package": "CMakeLists.txt NovaModulesConfig.cmake.in",
    "engine/extension/public/nova": "modules.hpp services.hpp",
    "engine/extension": "services.cpp",
    "engine/foundation/accounting": (
        "allocation_size_histogram.hpp "
        "domain_bound_allocator.hpp host_memory_trim.hpp host_owned_allocator.hpp "
        "memory_accounting.hpp memory_residency.hpp tracked_memory_session.hpp"
    ),
    "engine/foundation": "foundation.hpp nova_foundation.cpp",
    "engine/foundation/hash": "flat_hash_map.hpp hash.hpp",
    "engine/foundation/math": (
        "color.hpp integer_math.hpp mat4.hpp pcg32.hpp rect2.hpp transform2d.hpp vec2.hpp"
    ),
    "engine/foundation/memory": (
        "allocator.hpp capacity.hpp lease.hpp linear_arena.hpp ownership.hpp paged_pool.hpp "
        "slab_allocator.hpp"
    ),
    "engine/foundation/sequence": (
        "array.hpp callback.hpp error.hpp fixed_array.hpp optional.hpp queue.hpp "
        "small_vector.hpp snapshot.hpp span.hpp"
    ),
    "engine/foundation/text": "string.hpp string_name.hpp string_view.hpp utf8.hpp",
    "engine/foundation/upstream": "LICENSE-Godot.txt",
    "engine/library/public/nova": "frame.hpp runtime.hpp",
    "engine/library/src": "frame_queues.hpp runtime.cpp",
    "engine/reflection/public/nova": "metadata.hpp",
    "engine/rendering/library": "NovaGraphicsConfig.cmake.in",
    "engine/rendering/library/public/nova": "graphics.hpp graphics_test.hpp graphics_trace.hpp",
    "engine/rendering/library/src": (
        "build_shaders.py first_use.cpp graphics_internal.hpp images.cpp packet.cpp render.cpp retire.cpp "
        "upload.cpp vertices.cpp"
    ),
    "engine/rendering/rhi/backends/metal": (
        "metal_compute_contract.hpp metal_compute_draw.hpp metal_compute_draw.inc "
        "metal_contract.hpp metal_device.hpp metal_device.mm metal_enhancement_policy.hpp "
        "metal_epoch.hpp metal_player_contract.hpp"
    ),
    "engine/rendering/rhi/backends/null": "null_device.hpp",
    "engine/rendering/rhi/binding": (
        "binding.cpp binding.hpp pipeline.cpp pipeline.hpp pipeline_cache.cpp "
        "pipeline_cache.hpp"
    ),
    "engine/rendering/rhi/commands": (
        "command_encoder.cpp command_encoder.hpp command_stream.cpp command_stream.hpp"
    ),
    "engine/rendering/rhi/compute": "compute_protocol.hpp compute_reflection.hpp compute_types.hpp",
    "engine/rendering/rhi/device": (
        "backend_index.hpp device.hpp device_base.cpp device_base.hpp device_factory.hpp "
        "frame_preflight.hpp handles.hpp release_owner.cpp release_owner.hpp "
        "resource_table.hpp rhi_types.cpp rhi_types.hpp surface.hpp"
    ),
    "engine/rendering/rhi/resources": (
        "deferred_deletion.cpp deferred_deletion.hpp descriptors.cpp descriptors.hpp "
        "format.cpp format.hpp upload_ring.cpp upload_ring.hpp"
    ),
    "engine/rendering/rhi": "rhi.hpp",
    "engine/rendering/rhi/sync": (
        "barrier_compiler.cpp barrier_compiler.hpp resource_state.hpp tracker.cpp tracker.hpp"
    ),
    "engine/scene/library": "CMakeLists.txt NovaWorldConfig.cmake.in",
    "engine/scene/library/public/nova": (
        "world.hpp world_draw.hpp world_prefab.hpp world_resources.hpp world_update.hpp"
    ),
    "engine/scene/library/src": (
        "world.cpp world_commit.cpp world_internal.hpp world_prefab.cpp world_update.cpp"
    ),
    "engine/scripting/language": "CMakeLists.txt NovaLanguageConfig.cmake.in",
    "engine/scripting/language/public/nova": "language_host.hpp",
    "engine/scripting/language/src": "detail.hpp language.cpp requests.cpp transport.cpp",
    "probes/library_managed/ios": "Info.plist",
    "probes/library_managed/shared": "Transport.cs nova_transport.cpp",
    "scripts/library": "check_lib_stl.py",
    "sdk/csharp": "Nova.Language.cs abi.json generate.py Nova.Game.cpp Nova.Game.cs Nova.UI.cs Nova.Vfx.cs Nova.Spatial.cs",
    "specs/010-library/contracts": "language-sample.md project-sample.md",
    "specs/010-library": "work.md",
    "templates/library/ios": "native_main.mm",
    "templates/library/shared": "world_objects.hpp",
    "tests/authoring/fixture_project/assets_src": "hero.png",
    "tests/library/build": "project_fixture.py",
    "tests/library/embed/contract": "v04.cpp v04.h vectors.h",
    "tests/library/embed": "main.cpp",
    "tests/library/managed/ios/host": "HostProbe.cs HostProbe.csproj",
    "tests/library/managed/ios": "run_host.py",
    "tests/library/metadata": (
        "CMakeLists.txt NovaHaloConfig.cmake.in example.cpp game.cpp halo.json halo_dev.cpp "
        "halo_impl.cpp halo_impl.hpp history.json references.json tool.cpp"
    ),
    "tests/library/platform/ios": (
        "check_mac_handoff_bundle.py check_managed_refs.py handoff_source.py "
        "test_handoff_source.py test_host_compiler.py test_mac_handoff_bundle.py "
        "test_resource_profiles.py check_native_entry.py native_entry_contract.h test_native_entry.py "
        "check_device_matrix.py test_device_matrix.py DEVICE_MATRIX.md test_metal_embed.py "
        "check_host_objcxx.py host_objcxx_contract.h test_host_objcxx.py test_managed_publish.py "
        "test_host_events.py test_managed_scene.py prepare_content.py"
    ),
    "tests/library/platform/project": "Game.cs native.cpp project.cpp project.h",
    "tools/asset_baker/nova_baker": (
        "__init__.py atlas.py library_cache.py library_diagnostics.py library_graph.py "
        "library_groups.py library_impact.py library_provenance.py library_types.py "
        "registry.py source_index.py"
    ),
    "tools/binding_generator": "library_metadata.py",
    "tools/project_builder/nova_builder": "__init__.py",
    "tools/project_builder": "nova_platform.py",
}
_LEGACY = [spec.path for spec in v1.REQUIRED_SPECS + v1.OPTIONAL_SPECS]
_SOURCES = sorted(_LEGACY + [f"{directory}/{name}" for directory, files in _EXTRA.items()
                             for name in files.split()])
_MANIFESTS = ["handoff.json", "sources.json"]
_MAX_BYTES = 32 * 1024 * 1024
_SCHEMA = "nova.platform.ios.handoff_source.v1"


def _fresh(path: Path, root: Path) -> Path:
    v1._check_plain(path, allow_missing=True)
    v1._require(not path.exists(), f"destination exists: {path}")
    v1._require(path.parent.is_dir(), f"missing destination parent: {path.parent}")
    destination = path.resolve()
    for checkout in (root, v1.DEFAULT_REPO_ROOT):
        v1._require(not destination.is_relative_to(checkout.resolve()),
                    f"destination must be outside the checkout: {path}")
    return destination


def _snapshot(root: Path) -> tuple[bytes, dict]:
    """Bind the unchanged v1 manifest and all supplemental sources to one ZIP."""
    legacy = v1.inspect_bundle(root, require_lbport03=True)
    handoff = v1._canonical_bytes(legacy) + b"\n"
    records = {**legacy["files"], **legacy["optionalFiles"]}
    v1._require(len(set(_SOURCES)) == len(_SOURCES), "duplicate source specification")
    manifest = {
        "schema": _SCHEMA,
        "status": v1.STATUS_OFFLINE,
        "handoffStatus": v1.HANDOFF_STATUS,
        "deviceExecution": v1.DEVICE_EXECUTION,
        "macHandoffRequired": v1.MAC_HANDOFF_REQUIRED,
        "manifestPin": sha256(handoff).hexdigest(),
        "sourceFiles": len(_SOURCES),
    }
    extra = {}
    stream = io.BytesIO()
    with zipfile.ZipFile(stream, "w") as archive:
        def add(name: str, data: bytes) -> None:
            info = zipfile.ZipInfo(name)  # fixed timestamp, stored without compression
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            archive.writestr(info, data)

        for name in _SOURCES:
            path = v1._safe_join_file(root, name)
            v1._require(path.is_file() and 0 < path.stat().st_size <= _MAX_BYTES - stream.tell(),
                        f"missing, empty or oversized source: {name}")
            data = path.read_bytes()
            digest = sha256(data).hexdigest()
            if name in records:
                v1._require(records[name]["sha256"] == digest, f"v1 source changed: {name}")
            else:
                extra[name] = {"sha256": digest, "bytes": len(data)}
            add(name, data)
        add("handoff.json", handoff)
        add("sources.json", v1._canonical_bytes({**manifest, "supplement": extra}) + b"\n")
    v1._require(stream.tell() <= _MAX_BYTES, "oversized archive")
    raw = stream.getvalue()
    return raw, {**manifest, "archiveSha256": sha256(raw).hexdigest()}


def pack(root: Path, out: Path) -> dict:
    destination = _fresh(out, root)
    raw, receipt = _snapshot(root)
    with destination.open("xb") as stream:
        stream.write(raw)
    return receipt


def verify(archive: Path, pin: str, extract: Path | None = None) -> dict:
    """Read only fixed source paths into a scratch tree and rebuild both manifests."""
    destination = _fresh(extract, v1.DEFAULT_REPO_ROOT) if extract is not None else None
    v1._check_plain(archive)
    v1._require(archive.is_file() and archive.stat().st_size <= _MAX_BYTES,
                "missing or oversized archive")
    raw = archive.read_bytes()
    v1._require(sha256(raw).hexdigest() == pin, "archive SHA-256 mismatch")
    parent = destination.parent if destination is not None else None
    with tempfile.TemporaryDirectory(dir=parent) as scratch:
        tree = Path(scratch) / "sources"
        with zipfile.ZipFile(io.BytesIO(raw)) as bundle:
            names = _SOURCES + _MANIFESTS
            v1._require([i.orig_filename for i in bundle.infolist()] == names,
                        "source inventory mismatch")
            for name, info in zip(names, bundle.infolist(), strict=True):
                v1._require(info.external_attr == 0o100644 << 16 and info.flag_bits == 0
                            and info.compress_type == zipfile.ZIP_STORED
                            and 0 < info.file_size == info.compress_size <= len(raw),
                            f"invalid source entry: {name}")
                target = tree / name
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(bundle.read(info))
        # Exact reconstruction checks both manifests, content, and ZIP metadata
        # without importing any code from the received tree.
        expected, receipt = _snapshot(tree)
        v1._require(expected == raw, "source or manifest mismatch")
        if destination is not None:
            tree.rename(destination)
        return receipt


def main() -> int:
    cli = argparse.ArgumentParser(description=__doc__)
    commands = cli.add_subparsers(dest="command", required=True)
    build = commands.add_parser("pack")
    build.add_argument("--repo-root", default=v1.DEFAULT_REPO_ROOT, type=Path)
    build.add_argument("--out", type=Path, required=True)
    check = commands.add_parser("verify")
    check.add_argument("--archive", type=Path, required=True)
    check.add_argument("--pin", required=True, help="independently obtained archiveSha256")
    check.add_argument("--extract", type=Path, help="new external directory")
    args = cli.parse_args()
    try:
        if args.command == "pack":
            receipt = pack(args.repo_root, args.out)
        else:
            receipt = verify(args.archive, args.pin, args.extract)
    except (OSError, ValueError, zipfile.BadZipFile) as error:
        cli.error(str(error))
    print(json.dumps(receipt, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
