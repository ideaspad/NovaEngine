"""Create a standalone managed game using only the installed project tools."""
import json
import os
from pathlib import Path
import secrets
import struct
from tempfile import TemporaryDirectory
import zlib

from nova_builder import managed_game
from nova_builder.library_export import writable_output
from nova_builder.path_safety import is_windows_reserved_name, validate_identifier
from nova_game import _describe


_SDK = Path(__file__).resolve().parents[3]
_SLOTS = ("white", "background", *(f"bar{i:02}" for i in range(1, 15)))
_GAME = """using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Nova.Gameplay;
using Nova.Language;

namespace Desktop;

public static unsafe class Game
{
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint Enter(nint bind, NovaLangGame* output) =>
        GameHost.Bind(bind, output, static () => new Pulse());
}

internal sealed class Pulse : Game2D
{
    public override void Update(ref GameFrame frame)
    {
        // Tap anywhere to swap the palettes in Assets/p and Assets/q.
        for (int i = 0; i < frame.EdgeCount; ++i)
        {
            Edge edge = frame.ReadEdge(i);
            if (edge.Kind == EdgeKind.Capture && edge.HasPosition)
                frame.ContentVersion ^= 1;
        }

        // Texture slots follow nova.project.json. Slot zero is solid white.
        frame.Draw(1, 0, 0, frame.Width, frame.Height, texture: 1);
        float step = MathF.Min(frame.Width / 20f, frame.Height / 12f);
        float phase = (frame.TimeNs % 4_000_000_000UL) * (MathF.Tau / 4_000_000_000f);
        const int count = GameFrame.MaxTextures - 2;
        for (uint i = 0; i < count; ++i)
        {
            float x = frame.Width * 0.5f + (i - count * 0.5f + 0.15f) * step;
            float height = step * (4 + 2.5f * MathF.Sin(i * 0.65f - phase));
            frame.Draw(i + 2, x, (frame.Height - height) * 0.5f, step * 0.7f, height, texture: i + 2);
        }
    }
}
"""


def _csproj():
    links = "\n".join(f'    <Compile Include="$(NovaLanguageDir)/{file}" Link="Nova/{file}" />'
                      for file in managed_game._IDE)
    return f"""<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TargetFramework>net10.0</TargetFramework>
    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>
    <Nullable>enable</Nullable>
    <TreatWarningsAsErrors>true</TreatWarningsAsErrors>
    <EnableDefaultItems>false</EnableDefaultItems>
  </PropertyGroup>
  <ItemGroup>
    <Compile Include="Scripts/**/*.cs" />
{links}
  </ItemGroup>
  <Target Name="RequireNovaLanguage" BeforeTargets="PrepareForBuild">
    <Error Condition="'$(NovaLanguageDir)' == ''" Text="Set NovaLanguageDir to the SDK kit/sdk/language/share/NovaLanguage directory." />
    <Error Condition="!Exists('Scripts/Game.cs')" Text="Missing game entry Scripts/Game.cs." />
    <Error Condition="!Exists('%(Compile.FullPath)')" Text="Missing source %(Compile.FullPath). Check NovaLanguageDir." />
  </Target>
</Project>
"""


def _pixel(rgb):
    """One opaque RGBA texel, with a filter byte before the scanline."""
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    header = struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0)
    row = zlib.compress(b"\0" + bytes(rgb) + b"\xff")
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", row) + chunk(b"IEND", b"")


def _palette(background, start, end):
    yield (255, 255, 255)
    yield background
    steps = len(_SLOTS) - 3
    for i in range(steps + 1):
        yield tuple(a + (b - a) * i // steps for a, b in zip(start, end))


def _write(root, name):
    # The identity is minted once per project. Renames and copies keep it.
    prefix = secrets.token_hex(7)
    project = name + ".csproj"
    manifest = {
        "format": "nova.managed-game.v1",
        "namespace": name.lower().replace(".", "_") + "-" + prefix,
        "application": dict(language="C#", project=project, entry="Scripts/Game.cs",
                            sources="Scripts", orientation="landscape"),
        "assetRoots": ["Assets"],
        "textures": dict(slots=_SLOTS, firstGuid=prefix + "01", previewGuid=prefix + "ff",
                         themes=managed_game.THEMES),
    }
    (root / "Scripts").mkdir(parents=True)
    (root / "Scripts/Game.cs").write_bytes(_GAME.encode("utf-8"))
    (root / project).write_bytes(_csproj().encode("utf-8"))
    (root / "nova.project.json").write_bytes((json.dumps(manifest, indent=2) + "\n").encode("utf-8"))
    palettes = {
        "p": _palette((16, 22, 42), (83, 243, 206), (170, 123, 255)),
        "q": _palette((255, 245, 222), (236, 63, 98), (249, 166, 36)),
    }
    for theme, colors in palettes.items():
        folder = root / "Assets" / theme
        folder.mkdir(parents=True)
        for slot, rgb in zip(_SLOTS, colors, strict=True):
            (folder / (slot + ".png")).write_bytes(_pixel(rgb))


def _destination(out):
    if any(part.endswith((" ", ".")) or ":" in part or is_windows_reserved_name(part)
           for part in out.absolute().parts[1:]):
        raise ValueError(f"Reserved or ambiguous output path: {out}")
    dest = writable_output(out, _SDK)
    if os.path.lexists(dest):
        raise ValueError(f"Expected a new project directory: {dest}")
    for parent in dest.parents:
        if any((parent / marker).is_file() for marker in ("nova.project.json", "sdk.json", "kit.json")):
            raise ValueError(f"Choose a directory outside existing projects and SDKs: {parent}")
    return dest


def create_project(*, out: Path, name: str) -> dict:
    """Publish the validated project as a unit, then use its root with inspect or build."""
    validate_identifier(name, label="project name")
    dest = _destination(out)
    dest.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix=".nova-new-", dir=dest.parent) as temp:
        stage = Path(temp) / "project"
        _write(stage, name)
        result = _describe(managed_game.load_project(stage))
        if _destination(out) != dest:
            raise ValueError(f"Output path changed: {out}")
        stage.rename(dest)
    return dict(result, root=str(dest))
