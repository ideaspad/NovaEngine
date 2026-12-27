"""Assemble the installed Windows x64 and wasm32 runtimes and the matching offline tools."""
import argparse
from io import BytesIO
import json
from pathlib import Path
import stat
import sys
from tempfile import TemporaryDirectory
from uuid import uuid4
from zipfile import ZipFile, ZipInfo


sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from nova_builder import library_distribution as sdk
from nova_builder.library_sample import sample_files


_ROOT = Path(__file__).resolve().parents[2]


def _input(root, name, relative):
    """Require the selected spelling even when the producer filesystem folds case."""
    path = root
    try:
        for part in name.split("/"):
            info = path.lstat()
            if (not stat.S_ISDIR(info.st_mode)
                    or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
                raise sdk.DistributionError("sdk_invalid", relative)
            if not any(p.name == part for p in path.iterdir()):
                raise sdk.DistributionError("sdk_missing", relative)
            path /= part
        data = sdk.read_file(path, relative)
        sdk.check_paths(data, relative)
        return data
    except FileNotFoundError as exc:
        raise sdk.DistributionError("sdk_missing", relative) from exc
    except OSError as exc:
        raise sdk.DistributionError("sdk_invalid", relative) from exc


def _collect(windows, web, tools):
    content = {}
    for target, prefix in (("windows", windows), ("web", web)):
        for name in sdk.runtime_files(target):
            relative = f"runtime/{target}/{name}"
            data = _input(prefix, name, relative)
            if name in sdk.HEADERS:
                public = name.replace("include/", "engine/library/public/")
                if data != _input(_ROOT, public, relative):
                    raise sdk.DistributionError("sdk_input_mismatch", relative)
            content[relative] = data
        sdk.validate_runtime(content, target)

    generators = ("tools/binding_generator/library_metadata.py", "engine/bridges/registration/generate.py")
    for name, source in zip(sdk.GENERATORS, generators, strict=True):
        relative = "tools/" + name
        data = _input(tools, name, relative)
        if data != _input(_ROOT, source, relative):
            raise sdk.DistributionError("sdk_input_mismatch", relative)
        content[relative] = data

    for name in (*sdk.SCRIPTS, sdk.HOST):
        content[name] = _input(_ROOT, name, name)
    notices = ("THIRD_PARTY_NOTICES.md", "engine/foundation/upstream/LICENSE-Godot.txt")
    for name, source in zip(sdk.LICENSES, notices, strict=True):
        content[name] = _input(_ROOT, source, name)

    try:
        sample = sample_files(_ROOT)
    except ValueError as exc:
        detail = str(exc)
        entry = next((name for name in sdk.SAMPLE if name in detail), "nova.project.json")
        if "hero.png" in detail:
            entry = "art/blade.png"
        elif "main.cpp" in detail:
            entry = "src/game.cpp"
        raise sdk.DistributionError("sdk_invalid", sdk.TEMPLATE + entry) from exc
    for name, data in sample.items():
        if name not in sdk.SAMPLE or not data:
            raise sdk.DistributionError("sdk_invalid", sdk.TEMPLATE + name)
        content[sdk.TEMPLATE + name] = data

    sdk.assemble(content)
    for name, data in content.items():
        if name.endswith(".py"):
            try:
                compile(data, name, "exec")
            except (SyntaxError, ValueError) as exc:
                raise sdk.DistributionError("sdk_invalid", name) from exc
    return content


def _archive(content):
    # Explicit file metadata and stored bytes make this independent of input mtimes and zlib.
    data = BytesIO()
    with ZipFile(data, "w") as archive:
        for name in sorted(content):
            entry = ZipInfo(name, (1980, 1, 1, 0, 0, 0))
            entry.create_system = 3
            entry.external_attr = (stat.S_IFREG | 0o644) << 16
            archive.writestr(entry, content[name])
    with ZipFile(data) as archive, TemporaryDirectory(prefix="nova-sdk-") as folder:
        if archive.namelist() != sorted(content):
            raise sdk.DistributionError("sdk_invalid", sdk.MANIFEST)
        archive.extractall(folder)
        sdk.verify_sdk(Path(folder))
        for name, raw in content.items():
            if sdk.read_file(Path(folder) / name, name) != raw:
                raise sdk.DistributionError("sdk_hash_mismatch", name)
    return data.getvalue()


def package(windows: Path, web: Path, tools: Path, out: Path) -> dict:
    content = _collect(windows, web, tools)
    packed = _archive(content)
    out.parent.mkdir(parents=True, exist_ok=True)
    try:
        stream = out.open("xb")
    except FileExistsError as exc:
        raise sdk.DistributionError("sdk_output_exists", out.name) from exc
    try:
        with stream:
            stream.write(packed)
    except OSError:
        out.unlink(missing_ok=True)
        raise
    return {"files": len(content), "size": len(packed), "sha256": sdk.sha256(packed),
            "sdkSha256": sdk.sha256(content[sdk.MANIFEST])}


class _Parser(argparse.ArgumentParser):
    def error(self, message):
        raise argparse.ArgumentError(None, message)


def main():
    parser = _Parser(description=__doc__, allow_abbrev=False)
    for key in ("windows", "web", "tools", "out"):
        parser.add_argument("--" + key, type=Path, required=True)
    reply = {"requestId": uuid4().hex, "stage": "package-sdk", "target": None}
    try:
        args = parser.parse_args()
        result = package(args.windows, args.web, args.tools, args.out)
        reply.update(ok=True, result=result)
    except argparse.ArgumentError as exc:
        reply.update(ok=False, error={"code": "invalid_arguments", "path": "nova_library_sdk.py",
                                      "reason": str(exc)})
    except sdk.DistributionError as exc:
        reply.update(ok=False, error=exc.diagnostic)
    except OSError as exc:
        reply.update(ok=False, error={"code": "sdk_io", "path": args.out.name, "errno": exc.errno})
    print(json.dumps(reply, ensure_ascii=True, sort_keys=True))
    return 0 if reply["ok"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
