"""Assemble the relocatable Windows authoring SDK from one pinned platform export."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.dont_write_bytecode = True
sys.path[:0] = [str(p) for p in (HERE, ROOT / "tools/cli/install", ROOT / "tools/project_builder",
                                 ROOT / "tools/asset_baker")]

from component_files import source_files
from nova import Failure, Once, Parser, _outside_packages
import install_direct
from nova_builder import platform
from nova_builder.library_export import writable_output
from nova_builder.path_safety import is_symlink_or_junction
import sdk_manifest


def _layout():
    """Keep installation paths independent from where the next source refactor lands."""
    files = {p: ROOT / p for p in source_files(ROOT)}
    files.update({
        "nova.py": ROOT / "tools/cli/install/nova.py",
        "README.md": HERE / "GUIDE.md",
        "licenses/THIRD_PARTY_NOTICES.md": ROOT / "THIRD_PARTY_NOTICES.md",
        "licenses/LICENSE-Godot.txt": ROOT / "engine/foundation/upstream/LICENSE-Godot.txt",
        "tools/cli/export/player.py": ROOT / "tools/cli/export/player.py",
    })
    for name in ("sdk_manifest", "workspace", "new_project", "debug_session", "build_game"):
        place = f"tools/cli/install/{name}.py"
        files[place] = ROOT / place
    for name in ("CMakeLists.txt", "README.md", "main.cpp", "content_source.hpp"):
        files[f"native/{name}"] = HERE / "native" / name
    return files


def _fingerprint(path):
    info = path.lstat()
    if (not stat.S_ISREG(info.st_mode) or info.st_size == 0 or info.st_nlink != 1
            or any(is_symlink_or_junction(p) for p in (path, *path.parents))):
        raise ValueError(f"Expected a non-empty independent file: {path}")
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def _check_kit(kit, pin):
    if any(is_symlink_or_junction(p) for p in (kit, *kit.parents)):
        raise ValueError(f"Use a regular SDK export directory: {kit}")
    platform._plain(kit / "kit.json")
    value = platform._read(kit / "kit.json", pin)
    if value.get("schema") != "nova.platform.kit.v1" or value.get("target") != "windows":
        raise ValueError("Expected a Windows platform kit")
    files = value.get("files")
    if not isinstance(files, dict):
        raise ValueError("Missing Windows kit files")
    platform._match(platform._files(kit, exclude="kit.json"), files, kit)
    templates = {name: _fingerprint(source) for name, source in platform._templates("windows")}
    # Never combine the new project tools with a host from a stale export.
    platform._match({k: v for k, v in files.items() if not k.startswith("sdk/")}, templates, "platform export")


def package(*, kit: Path, kit_pin: str, out: Path, jobs: int) -> dict:
    if type(jobs) is not int or not 1 <= jobs <= 16:
        raise ValueError("Choose between 1 and 16 jobs")
    kit = kit.absolute()
    dest = writable_output(out, ROOT)
    _outside_packages(dest)
    if dest.is_relative_to(kit.resolve()) or os.path.lexists(dest):
        raise ValueError(f"Choose a new output directory outside existing installations and projects: {out}")
    _check_kit(kit, kit_pin)
    layout = _layout()
    sources = {name: _fingerprint(origin) for name, origin in layout.items()}
    dest.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=dest.parent, prefix=".nova-sdk-") as temporary:
        stage = Path(temporary) / "image"
        work = Path(temporary) / "direct-work"
        for name, origin in layout.items():
            target = stage / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(origin, target)
        shutil.copytree(kit, stage / "kit", copy_function=shutil.copyfile)
        _check_kit(stage / "kit", kit_pin)
        try:
            native = install_direct.install(kit=stage / "kit", out=stage / "native-sdk", work=work, jobs=jobs)
        except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as exc:
            # Preserve the failing compiler logs outside the disposable staging tree.
            if work.is_dir():
                log_path = dest.parent / (Path(temporary).name + "-logs")
                work.rename(log_path)
                reason = str(exc).replace(str(work), str(log_path))
                raise RuntimeError(f"{reason} (native build logs: {log_path})") from exc
            raise
        subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", str(HERE / "native/prepare.py"),
                        "--sdk", str(stage), "--out", str(stage / "native/content.hpp")],
                       check=True, stdout=sys.stderr)
        _check_kit(kit, kit_pin)
        platform._match({n: _fingerprint(p) for n, p in layout.items()}, sources, ROOT)
        platform._match({n: _fingerprint(stage / n) for n in layout}, sources, stage)
        pin = sdk_manifest.create(stage, kit_pin)
        manifest = sdk_manifest.verify(stage, pin)
        _outside_packages(dest)
        if writable_output(out, ROOT) != dest or os.path.lexists(dest):
            raise ValueError(f"Output changed while packaging: {out}")
        stage.rename(dest)
    return dict(root=str(dest), target="windows", files=len(manifest["files"]),
                nativeFiles=native["files"], installPin=pin, kitPin=kit_pin, sdkPin=manifest["sdkPin"],
                languageBuildId=manifest["languageBuildId"])


def main(argv=None):
    parser = Parser(description=__doc__, allow_abbrev=False, argument_default=argparse.SUPPRESS)
    parser.add_argument("--kit", type=Path, required=True, action=Once, help="Nova Windows platform export")
    parser.add_argument("--kit-pin", required=True, action=Once, help="digest returned by nova_platform.py export")
    parser.add_argument("--out", type=Path, required=True, action=Once, help="new directory outside the repository")
    parser.add_argument("--jobs", type=int, choices=range(1, 17), action=Once)
    try:
        args = vars(parser.parse_args(argv))
        args.setdefault("jobs", 2)
        result = package(**args)
    except (OSError, RuntimeError, ValueError, KeyError, subprocess.SubprocessError) as exc:
        code = exc.code if isinstance(exc, Failure) else "package_failed"
        print(json.dumps(dict(ok=False, stage="package", error=dict(code=code, reason=str(exc)))))
        return 2
    print(json.dumps(dict(ok=True, stage="package", result=result), sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
