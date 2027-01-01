"""Adapt a private *pack-only* SDK copy for the PLTYPE-03 comparison."""
from hashlib import sha256
from pathlib import Path
from shutil import copyfile, copytree


HERE = Path(__file__).resolve().parent
ASSEMBLIES = ("Nova.Language", "Nova.Scene", "Nova.Assets", "Nova.SceneAssets", "Game.Types", "Game.Factory")


def replace_exactly(path, edits):
    text = path.read_text(encoding="utf-8")
    for original, replacement, count in edits:
        if text.count(original) != count:
            raise ValueError(f"Reader source changed at {path.name} / {original!r}")
        text = text.replace(original, replacement)
    path.write_text(text, encoding="utf-8")


def registry_source(generated):
    """Take only the common value types, never project constants, defaults or entries."""
    start = generated.index("[global::System.Flags]")
    end = generated.index("public static class Catalog", start)
    return "#nullable enable\nnamespace Nova.Measurement;\n\n" + generated[start:end] + """
public sealed class Registry
{
    private readonly Field[] entries;
    public string Digest { get; }
    public uint Version { get; }
    public global::System.ReadOnlySpan<Field> Fields => entries;

    public Registry(string digest, uint version, global::System.ReadOnlySpan<Field> fields)
    {
        Digest = digest;
        Version = version;
        entries = fields.ToArray();
    }
}
"""


def inject(directory, generated):
    (directory / "Registry.cs").write_text(registry_source(generated), encoding="utf-8")
    namespace = ("using Nova.Declarations;", "using Nova.Measurement;", 1)
    constructor = "Registry registry)\n    {\n        this.registry = registry;"
    member = "    private readonly Registry registry;\n"
    replace_exactly(directory / "FieldCatalog.cs", [
        namespace,
        ("    public FieldCatalog(", member + "    public FieldCatalog(", 1),
        ("JsonElement declarations)\n    {", "JsonElement declarations, " + constructor, 1),
        ("Catalog.", "registry.", 3),
    ])
    replace_exactly(directory / "PackReader.cs", [
        namespace,
        ("    private PackReader(", member + "    private PackReader(", 1),
        ("string revision)\n    {", "string revision, " + constructor, 1),
        ("string buildId, string target =", "string buildId, Registry registry, string target =", 1),
        ("new PackReader(Path.GetFullPath(path), expectedDigest)",
         "new PackReader(Path.GetFullPath(path), expectedDigest, registry)", 1),
        ("Catalog.", "registry.", 4),
    ])
    loader = directory / "PreviewLoader.cs"
    files = "(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> files"
    # In pack-only builds Decode contains the validation body. Catalog(files)
    # belongs to the preview branch. Keep that private helper untouched.
    replace_exactly(loader, [
        ("Decode" + files + ")", "Decode" + files + ", Nova.Measurement.Registry registry)", 1),
        ("new FieldCatalog(types, decl)", "new FieldCatalog(types, decl, registry)", 1),
    ])


def project(directory, name, references, sources, *, defines="", reader=False):
    refs = "".join(f'<Reference Include="{lib}" HintPath="deps/{lib}.dll"/>\n' for lib in references)
    includes = "".join(f'<Compile Include="{src}"/>\n' for src in sources)
    kind = "Library" if reader else "Exe"
    props = '<Import Project="src/Nova.Assets.props"/>' if reader else ""
    path = directory / (name + ".csproj")
    path.write_text(f"""<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TargetFramework>net10.0</TargetFramework>
    <OutputType>{kind}</OutputType>
    <UseAppHost>false</UseAppHost>
    <EnableDefaultCompileItems>false</EnableDefaultCompileItems>
    <TreatWarningsAsErrors>true</TreatWarningsAsErrors>
    <Nullable>enable</Nullable>
    <NuGetAudit>false</NuGetAudit>
    <DebugType>none</DebugType>
    <DebugSymbols>false</DebugSymbols>
    <Deterministic>true</Deterministic>
    <DefineConstants>$(DefineConstants);{defines}</DefineConstants>
    <NovaPackOnly>true</NovaPackOnly>
  </PropertyGroup>
  <ItemGroup>{refs}{includes}</ItemGroup>
  {props}
</Project>
""", encoding="utf-8")
    return path


def bind_types(directory, build, generic):
    copyfile(build / "bin/Game.Types.dll", directory / "deps/Game.Types.dll")
    metadata = directory / "Reader.g.cs"
    if generic and metadata.exists():
        return
    digest = sha256((build / "types.json").read_bytes()).hexdigest()
    pin = "" if generic else f'[assembly: System.Reflection.AssemblyMetadata("Nova.Catalog", "{digest}")]\n'
    metadata.write_text(pin + '[assembly: System.Reflection.AssemblyMetadata("Nova.Profile", "pack")]\n',
                        encoding="utf-8")


def reader_project(directory, sdk, build, generic):
    (directory / "deps").mkdir(parents=True)
    source = copytree(sdk / "share/NovaAssets", directory / "src")
    bind_types(directory, build, generic)
    if generic:
        inject(source, (build / "generated/Nova.Types.g.cs").read_text(encoding="utf-8"))
    return project(directory, "Nova.Assets", [] if generic else ["Game.Types"],
                   ["Reader.g.cs", "src/Registry.cs"] if generic else ["Reader.g.cs"],
                   defines="NOVA_PACK_ONLY", reader=True)


def probe_project(directory, build, reader, game, generic):
    (directory / "deps").mkdir(parents=True)
    for lib in ASSEMBLIES:
        source = reader if lib == "Nova.Assets" else build / "bin" / (lib + ".dll")
        copyfile(source, directory / "deps" / source.name)
    copyfile(HERE / "Probe.cs", directory / "Probe.cs")
    return project(directory, "Probe", ASSEMBLIES, ["Probe.cs"],
                   defines=game.upper() + (";GENERIC" if generic else ""))
