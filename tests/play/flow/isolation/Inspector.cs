// Inspect bytes, never load a game's assemblies or run their module initializers.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Reflection.Metadata;
using System.Reflection.Metadata.Ecma335;
using System.Reflection.PortableExecutable;
using System.Security.Cryptography;
using System.Text.Json;

internal static class Inspector
{
    private static BlobReader At(PEReader pe, int rva) => pe.GetSectionData(rva).GetReader();

    private static string Symbol(PEReader pe, int rva)
    {
        var data = pe.GetSectionData(rva).GetContent(0, Math.Min(1024, pe.GetSectionData(rva).Length));
        int end = data.IndexOf((byte)0);
        if (end < 1) throw new InvalidDataException("Expected a terminated PE name.");
        return System.Text.Encoding.ASCII.GetString(data.AsSpan(0, end));
    }

    // IMAGE_IMPORT_DESCRIPTOR and RVA-format delay imports. The DLL names are
    // the static requirements. Calls through the CLR are recorded separately.
    private static string[] Imports(PEReader pe, DirectoryEntry dir, bool delayed)
    {
        if (dir.Size == 0) return [];
        var reader = At(pe, dir.RelativeVirtualAddress);
        int stride = delayed ? 32 : 20;
        var result = new List<string>();
        for (int offset = 0; offset + stride <= dir.Size; offset += stride)
        {
            reader.Offset = offset + (delayed ? 4 : 12);
            int rva = reader.ReadInt32();
            if (rva == 0) return result.Order(StringComparer.Ordinal).ToArray();
            if (delayed)
            {
                reader.Offset = offset;
                if (reader.ReadInt32() != 1) throw new InvalidDataException("Expected RVA delay names.");
            }
            result.Add(Symbol(pe, rva));
        }
        throw new InvalidDataException("Missing import terminator.");
    }

    private static string[] Exports(PEReader pe, DirectoryEntry dir)
    {
        if (dir.Size == 0) return [];
        var header = At(pe, dir.RelativeVirtualAddress);
        header.Offset = 24;
        uint count = header.ReadUInt32();
        if (count == 0) return [];
        if (count > 65536) throw new InvalidDataException("Unreasonable export count.");
        header.Offset = 32;
        var names = At(pe, header.ReadInt32());
        var symbols = new List<string>();
        for (int i = 0; i < count; ++i) symbols.Add(Symbol(pe, names.ReadInt32()));
        return symbols.Order(StringComparer.Ordinal).ToArray();
    }

    private static Dictionary<string, string> Markers(MetadataReader md)
    {
        var rows = new Dictionary<string, string>();
        foreach (var item in md.GetAssemblyDefinition().GetCustomAttributes())
        {
            var attr = md.GetCustomAttribute(item);
            if (attr.Constructor.Kind != HandleKind.MemberReference) continue;
            var parent = md.GetMemberReference((MemberReferenceHandle)attr.Constructor).Parent;
            if (parent.Kind != HandleKind.TypeReference) continue;
            var type = md.GetTypeReference((TypeReferenceHandle)parent);
            if (md.GetString(type.Name) != nameof(AssemblyMetadataAttribute) ||
                md.GetString(type.Namespace) != "System.Reflection") continue;
            var value = md.GetBlobReader(attr.Value);
            if (value.ReadUInt16() != 1) throw new InvalidDataException("Expected attribute prolog.");
            string key = value.ReadSerializedString() ?? throw new InvalidDataException("Expected metadata key.");
            if (key.StartsWith("Nova.", StringComparison.Ordinal))
                rows.Add(key, value.ReadSerializedString() ?? "");
        }
        return rows;
    }

    // A managed executable may also be shipped under a .dll name. The CLR
    // entry token, not a method named Main or the native PE stub, decides this.
    private static object EntryPoint(PEReader pe, MetadataReader md)
    {
        var header = pe.PEHeaders.CorHeader ?? throw new InvalidDataException("Missing CLR header.");
        int token = header.EntryPointTokenOrRelativeVirtualAddress;
        bool native = (header.Flags & CorFlags.NativeEntryPoint) != 0;
        string? method = null;
        if (!native && token != 0)
        {
            var entry = MetadataTokens.EntityHandle(token);
            if (entry.Kind == HandleKind.MethodDefinition)
            {
                var definition = md.GetMethodDefinition((MethodDefinitionHandle)entry);
                var type = md.GetTypeDefinition(definition.GetDeclaringType());
                method = md.GetString(type.Namespace) + "." + md.GetString(type.Name)
                    + "::" + md.GetString(definition.Name);
            }
        }
        return new { token, native, method };
    }

    private static object Managed(PEReader pe, string path)
    {
        var md = pe.GetMetadataReader();
        var assembly = md.GetAssemblyDefinition();
        var meta = Markers(md);
        var types = new List<string>();
        var methods = new Dictionary<string, string[]>();
        var imports = new List<object>();
        foreach (var h in md.TypeDefinitions)
        {
            var type = md.GetTypeDefinition(h);
            string key = md.GetString(type.Namespace) + "." + md.GetString(type.Name);
            types.Add(key);
            var entries = type.GetMethods().Select(md.GetMethodDefinition);
            if (key is "Nova.Assets.PreviewLoader" or "Nova.Assets.SourceStore" or "Nova.Application.IApplication"
                or "Nova.Application.Surface" or "Project.Game" or "Nova.Authoring.Program"
                or "Nova.Authoring.ProjectScene")
                methods.Add(key, entries.Select(m => md.GetString(m.Name)).Order(StringComparer.Ordinal).ToArray());
            foreach (var method in entries)
            {
                if ((method.Attributes & MethodAttributes.PinvokeImpl) == 0) continue;
                var import = method.GetImport();
                imports.Add(new { owner = key, dll = md.GetString(md.GetModuleReference(import.Module).Name),
                                   name = md.GetString(import.Name) });
            }
        }
        string? signer = null;
        if (meta.Remove("Nova.Trust", out var trust))
        {
            if (md.GetString(assembly.Name) != "Nova.Desktop") throw new InvalidDataException("Unexpected signer.");
            string business = Path.Combine(Path.GetDirectoryName(path)!, "business");
            byte[] data = File.ReadAllBytes(Path.Combine(business, "manifest.json"));
            byte[] sig = File.ReadAllBytes(Path.Combine(business, "manifest.sig"));
            byte[] spki = Convert.FromBase64String(trust);
            using var key = ECDsa.Create();
            key.ImportSubjectPublicKeyInfo(spki, out int used);
            if (used != spki.Length || key.KeySize != 256 || sig.Length != 64 ||
                !key.VerifyData(data, sig, HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation))
                throw new InvalidDataException("Host key does not verify the installed manifest.");
            using var manifest = JsonDocument.Parse(data);
            var baseline = manifest.RootElement.GetProperty("baseline");
            var serialized = System.Text.Encoding.UTF8.GetBytes(baseline.GetRawText());
            if (baseline.GetProperty("trust").GetString() != trust ||
                manifest.RootElement.GetProperty("baselineSha256").GetString() !=
                    Convert.ToHexStringLower(SHA256.HashData(serialized)))
                throw new InvalidDataException("Signed baseline does not bind the host.");
            signer = Convert.ToHexStringLower(SHA256.HashData(spki));
        }
        return new
        {
            name = md.GetString(assembly.Name),
            entryPoint = EntryPoint(pe, md),
            refs = md.AssemblyReferences.Select(h => md.GetString(md.GetAssemblyReference(h).Name))
                .Order(StringComparer.Ordinal).ToArray(),
            optional = md.TypeReferences.Select(md.GetTypeReference)
                .Select(t => md.GetString(t.Namespace) + "." + md.GetString(t.Name))
                .Where(n => n is "Nova.Ui.UiSession" or "Nova.Composition.GlyphRaster").ToArray(),
            meta, signer, types, methods, imports
        };
    }

    private static object Inspect(string path)
    {
        using var bytes = File.OpenRead(path);
        var pin = Convert.ToHexStringLower(SHA256.HashData(bytes));
        bytes.Position = 0;
        using var pe = new PEReader(bytes);
        var header = pe.PEHeaders.PEHeader ?? throw new InvalidDataException("Missing PE header.");
        var debug = new List<string>();
        var documents = new List<string>();
        object? embedded = null;
        foreach (var info in pe.ReadDebugDirectory())
        {
            if (info.Type == DebugDirectoryEntryType.CodeView)
                debug.Add(pe.ReadCodeViewDebugDirectoryData(info).Path);
            if (info.Type == DebugDirectoryEntryType.EmbeddedPortablePdb)
            {
                // Bound the allocation before asking PEReader to decompress the PDB.
                const int limit = 16 * 1024 * 1024;
                if (embedded != null || info.DataPointer < 0 || info.DataSize is <= 8 or > limit ||
                    info.DataPointer > bytes.Length - info.DataSize)
                    throw new InvalidDataException("Invalid embedded PDB extent.");
                var block = pe.GetEntireImage().GetReader(info.DataPointer, 8);
                if (block.ReadUInt32() != 0x4244504d) // MPDB
                    throw new InvalidDataException("Invalid embedded PDB signature.");
                int decoded = block.ReadInt32();
                if (decoded is < 4 or > limit)
                    throw new InvalidDataException("Invalid embedded PDB length.");
                embedded = new { offset = info.DataPointer, size = info.DataSize, decoded };
                using var provider = pe.ReadEmbeddedPortablePdbDebugDirectoryData(info);
                var md = provider.GetMetadataReader();
                foreach (var h in md.Documents) documents.Add(md.GetString(md.GetDocument(h).Name));
            }
        }
        return new
        {
            file = Path.GetFileName(path), pin, machine = pe.PEHeaders.CoffHeader.Machine.ToString(),
            debug, documents, embedded, imports = Imports(pe, header.ImportTableDirectory, false),
            delayed = Imports(pe, header.DelayImportTableDirectory, true),
            exports = Exports(pe, header.ExportTableDirectory), assembly = pe.HasMetadata ? Managed(pe, path) : null
        };
    }

    public static int Main(string[] args)
    {
        try
        {
            Console.WriteLine(JsonSerializer.Serialize(args.Select(Inspect).ToArray()));
            return 0;
        }
        catch (Exception error)
        {
            Console.Error.WriteLine(error.Message);
            return 2;
        }
    }
}
