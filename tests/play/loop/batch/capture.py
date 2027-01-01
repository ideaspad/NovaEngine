"""Capture real Play game rows into a common, little-endian replay stream."""
from hashlib import file_digest
import json
import math
from pathlib import Path
import shutil
import struct
import sys
from xml.etree import ElementTree as xml


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path[:0] = [str(ROOT / "tools/binding_generator"), str(ROOT / "tools/cli/install")]
import project_build as compiler
import project_sdk
import sdk_manifest


GAMES = {
    "Starfall": (960, 540, [(5, 480, 366), (45, 680, 240), (105, 902, 45), (120, 480, 366), (165, 300, 240)]),
    "Starport": (540, 900, [(5, 405, 765), (68, 135, 765), (140, 405, 765), (190, 135, 765)]),
}
FRAMES = 240
ROW = struct.Struct("<6f4I")


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def sha(path):
    with path.open("rb") as file:
        return file_digest(file, "sha256").hexdigest()


def save(path, value):
    path.write_bytes((json.dumps(value, sort_keys=True, indent=2) + "\n").encode())


def split(data):
    """One count plus ten words per sprite, no native structures or padding."""
    offset = 0
    packets = []
    for frame in range(1, FRAMES + 1):
        require(offset + 4 <= len(data), f"frame {frame}: missing count")
        count, = struct.unpack_from("<I", data, offset)
        end = offset + 4 + count * ROW.size
        require(1 <= count <= 128 and end <= len(data), f"frame {frame}: invalid count or truncated rows")
        packet = data[offset:end]
        ids = set()
        for index, row in enumerate(ROW.iter_unpack(packet[4:])):
            require(all(map(math.isfinite, row[:6])) and row[8] < 16 and row[9] not in ids,
                    f"frame {frame} row {index}: invalid transform, slot or duplicate identity")
            if row[9]:
                ids.add(row[9])
        packets.append(packet)
        offset = end
    require(offset == len(data), "trailing replay data")
    return packets


def project(work, name, sources, references=(), define=None):
    tree = xml.Element("Project", Sdk="Microsoft.NET.Sdk")
    group = xml.SubElement(tree, "PropertyGroup")
    settings = dict(OutputType="Exe", TargetFramework="net10.0", Nullable="enable", EnableDefaultItems="false",
                    AllowUnsafeBlocks="true", TreatWarningsAsErrors="true")
    if define:
        settings["DefineConstants"] = define
    for key, value in settings.items():
        xml.SubElement(group, key).text = value
    items = xml.SubElement(tree, "ItemGroup")
    for source in sources:
        xml.SubElement(items, "Compile", Include=source)
    for ref in references:
        xml.SubElement(items, "Reference", Include=ref, HintPath=ref + ".dll")
    path = work / (name + ".csproj")
    xml.ElementTree(tree).write(path, encoding="utf-8")
    return path


def capture(game, sdk, info, dotnet, out):
    width, height, clicks = GAMES[game]
    root = ROOT / "games" / game
    folder = out / game
    work = out / "work" / game
    work.mkdir(parents=True)
    folder.mkdir()
    source = work / "source"
    source.mkdir()
    shutil.copyfile(HERE / "Capture.cs", source / "Capture.cs")
    sources = ["source/Capture.cs"]
    inputs = {}
    for path in sorted((root / "Scripts").rglob("*.cs")):
        key = path.relative_to(root).as_posix()
        data = source / key
        data.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, data)
        inputs[key] = sha(data)
        sources.append("source/" + key)
    for name in project_sdk.LANGUAGE:
        key = info["components"]["language"] + "/" + name
        shutil.copyfile(sdk / key, source / name)
        require(sha(source / name) == info["files"][key], f"changed during capture: {name}")
        sources.append("source/" + name)
    release = project(work, "Capture", sources, define=game.upper())
    (work / "NuGet.Config").write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    version = compiler._version(work, dotnet, target=True)
    compiler._compile(work, dotnet, release, "capture_build")
    app = work / "bin/Release/net10.0/Capture.dll"
    replay = folder / "input.bin"
    args = [str(x) for item in clicks for x in item]
    for path in (replay, work / "repeat.bin"):
        compiler._run(work, "capture_failed", dotnet, app, path, str(width), str(height), *args)
    require(sha(replay) == sha(work / "repeat.bin"), f"{game}: nondeterministic replay")
    frames = split(replay.read_bytes())
    counts = [(len(packet) - 4) // ROW.size for packet in frames]
    report = dict(game=game, width=width, height=height, frames=FRAMES, elapsedNs=16666667, clicks=clicks,
                  sdkPin=info["installPin"], dotnet=version, captureSha256=sha(app), driverSha256=sha(source / "Capture.cs"),
                  sources=inputs, inputSha256=sha(replay), sprites=counts, totalSprites=sum(counts))
    save(folder / "capture.json", report)
    return report


def prepare(sdk, dotnet, out):
    info = sdk_manifest.verify(sdk)
    return {name: capture(name, sdk, info, dotnet, out) for name in GAMES}
