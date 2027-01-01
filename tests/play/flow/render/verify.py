"""Rebuild and inspect both Windows-x64 surface profiles without a GPU or game process."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import zlib


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
NATIVE = ROOT / "hosts/windows/application/native"


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def pins(root):
    return {path.relative_to(root).as_posix(): digest(path) for path in sorted(root.rglob("*")) if path.is_file()}


def envelope(images):
    return b"".join(struct.pack("<I", len(image)) + image for image in images)


def compare(executable, sdk, env):
    sys.path.insert(0, str(sdk / "tools/asset_baker"))
    from nova_baker import atlas, registry

    require(Path(atlas.__file__).resolve() == sdk / "tools/asset_baker/nova_baker/atlas.py", "wrong pack reader")

    def decode(payload, expected):
        result = subprocess.run([executable, "decode"], input=payload, capture_output=True, env=env, timeout=60)
        require(result.returncode == expected, f"decoder expected {expected}, got {result.returncode}")
        return result.stdout

    summaries = []
    rejects = []
    for name in ("Starfall", "Starport"):
        project = ROOT / "games" / name
        table = json.loads((project / "nova.project.json").read_bytes())["textures"]
        require(table["themes"] == ["p", "q"] and len(set(table["slots"])) == len(table["slots"]) == 16,
                "expected two themes with 16 declared texture slots")
        for theme in table["themes"]:
            files = [project / "Assets" / theme / (slot + ".png") for slot in table["slots"]]
            pngs = [path.read_bytes() for path in files]
            source = envelope(pngs)
            result = decode(source, 0)
            offset = 0
            rows = []
            for index, (file, data) in enumerate(zip(files, pngs, strict=True)):
                guid = int(table["firstGuid"], 16) + index
                expected = atlas.texture(registry.Asset(f"{guid:016x}", file.name, "Texture", data, (), {}))
                require(result[offset:offset + len(expected)] == expected,
                        f"{name}/{theme} slot {index} differs at {file.name}")
                width, height = struct.unpack_from("<HH", expected, 4)
                rows.append(dict(slot=index, name=file.name, png=sha256(data).hexdigest(),
                                 width=width, height=height, rgba=sha256(expected[8:]).hexdigest()))
                offset += len(expected)
            require(len(result) == offset, "unexpected texels after final slot")
            subprocess.run([executable.with_name("transactions.exe")], input=source,
                           check=True, env=env, timeout=60)
            summaries.append(dict(project=name, theme=theme, images=rows, bytes=offset - len(rows) * 8,
                                  packed=sha256(result).hexdigest(), cpuTransaction=True))

            # Late failures exercise unaligned length reads and image 16.
            corrupt = bytearray(pngs[-1])
            corrupt[-1] ^= 1
            huge = bytearray(pngs[-1])
            struct.pack_into(">II", huge, 16, 4096, 2049)
            struct.pack_into(">I", huge, 29, zlib.crc32(huge[12:29]))
            def replace(image):
                return envelope([*pngs[:-1], image])

            for case, payload, code in (
                ("missing", source[:-1], 14),
                ("empty", replace(b""), 14),
                ("extra", source + b"!", 14),
                ("png-crc", replace(corrupt), 24),
                ("missing-iend", replace(pngs[-1][:-12]), 24),
                ("trailing-png-data", replace(pngs[-1] + b"!"), 24),
                ("too-many-texels", replace(huge), 26),
            ):
                decode(payload, code)
                rejects.append(dict(project=name, theme=theme, case=case, exit=code, input=sha256(payload).hexdigest()))
            require(decode(source, 0) == result, "valid retry changed texture bytes")
    return dict(baker=digest(Path(atlas.__file__)), batches=summaries, rejects=rejects)


def inspect(out, profile, dll, dumpbin, env):
    result = subprocess.run([dumpbin, "/dependents", "/exports", dll], capture_output=True, check=True,
                            env=env, timeout=30)
    (out / (profile + ".exports.txt")).write_bytes(result.stdout)
    listing = result.stdout.decode("ascii", "ignore")
    exports = sorted(re.findall(r"(?m)^\s*\d+\s+[\dA-Fa-f]+\s+[\dA-Fa-f]{8}\s+(\w+)\s*$", listing))
    dlls = sorted(set(re.findall(r"(?im)^\s+([\w.-]+\.dll)\s*$", listing.lower())))
    expected = ["LiveOpen", "ViewBlit", "ViewClose", "ViewDraw"]
    preview = profile == "preview"
    require(exports == (expected + ["ViewImages"] if preview else expected), "profile ABI mismatch")
    require(("novadirectpreview.dll" in dlls) == preview and ("ole32.dll" in dlls) == preview, "preview dependency")
    require(("d3d12.dll" in dlls and "dxgi.dll" in dlls) == (not preview), "Direct dependency")
    listing = subprocess.run([dumpbin, "/imports", dll], capture_output=True, check=True, env=env, timeout=30)
    (out / (profile + ".imports.txt")).write_bytes(listing.stdout)
    return dict(exports=exports, dependencies=dlls, dll=digest(dll), size=dll.stat().st_size)


def verify(args):
    out = args.out
    require(not out.exists() and not any(out.is_relative_to(root) for root in (ROOT, args.sdk, args.preview)),
            "choose a fresh external output")
    sdk = args.sdk / "sdk.json"
    require(digest(sdk) == args.sdk_pin and
            pins(args.sdk) == {**json.loads(sdk.read_bytes())["files"], "sdk.json": args.sdk_pin},
            "wrong installed SDK")
    require(digest(args.preview / "bin/NovaDirectPreview.dll") == args.preview_pin, "wrong preview DLL")
    inputs = dict(sdk=args.sdk_pin, sdkNative=pins(args.sdk / "native-sdk"), preview=pins(args.preview),
                  host=pins(NATIVE), tests=pins(HERE))
    out.mkdir(parents=True)
    env = dict(os.environ, TMP=str(out), TEMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")
    report = dict(inputs=inputs, profiles={}, gpu=False)
    for profile in ("preview", "pack"):
        work, install = out / profile, out / "install" / profile
        prefix = "NovaSdkRoot" if profile == "pack" else "NovaDirectPreviewRoot"
        root = args.sdk if profile == "pack" else args.preview
        commands = [
            ["cmake", "-S", HERE, "-B", work, "-G", args.generator, "-A", "x64",
             f"-DNovaSurfaceProfile={profile}", f"-D{prefix}={root}"],
            ["cmake", "--build", work, "--config", "Release", "--parallel", "2"],
            ["ctest", "--test-dir", work, "--build-config", "Release", "--no-tests=error", "-V"],
            ["cmake", "--install", work, "--config", "Release", "--prefix", install],
        ]
        log_path = out / (profile + ".log")
        with log_path.open("xb") as log:
            for command in commands:
                result = subprocess.run(command, cwd=out, stdout=log, stderr=subprocess.STDOUT, env=env, timeout=240)
                require(result.returncode == 0, f"see {log_path}")
        dll = install / "NovaSurface.dll"
        info = inspect(out, profile, dll, args.dumpbin, env)
        files = pins(install)
        expected = {"NovaSurface.dll": info["dll"]}
        if profile == "preview":
            expected["NovaDirectPreview.dll"] = args.preview_pin
            report["images"] = compare(work / "Release/images.exe", args.sdk, env)
        require(files == expected, "wrong installation closure")
        info.update(files=files, commands=[[str(x) for x in cmd] for cmd in commands],
                    linkMap=digest(work / "host/NovaSurface.map"), log=digest(log_path))
        report["profiles"][profile] = info
    require(inputs["host"] == pins(NATIVE) and inputs["tests"] == pins(HERE) and
            inputs["sdkNative"] == pins(args.sdk / "native-sdk") and inputs["preview"] == pins(args.preview),
            "inputs changed during verification")
    report["ok"] = True
    output = out / "surface.json"
    output.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(json.dumps(dict(ok=True, sha256=digest(output), files=pins(out / "install"),
                          decoded=sum(len(x["images"]) for x in report["images"]["batches"]),
                          rejected=len(report["images"]["rejects"]), gpu=False)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("sdk", "preview", "out", "dumpbin"):
        parser.add_argument("--" + key, type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--generator", default="Visual Studio 18 2026")
    parser.add_argument("--sdk-pin", required=True)
    parser.add_argument("--preview-pin", required=True)
    verify(parser.parse_args())
