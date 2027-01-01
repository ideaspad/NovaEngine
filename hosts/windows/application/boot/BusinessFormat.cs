#nullable enable
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Reflection.Metadata;
using System.Reflection.PortableExecutable;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Threading;

namespace Nova.Application;

internal sealed record HostStamp(string Application, string Profile, string Trust);
internal sealed record BusinessBaseline(string Application, string Profile, string Target, string Runtime,
                                        string Backend, string Sdk, string Trust, Dictionary<string, string> Files);
internal sealed record BusinessManifest(string Schema, string Version, string Entry, string ModuleSha256,
                                        string BaselineSha256, BusinessBaseline Baseline);
internal sealed record BusinessImage(BusinessManifest Manifest, byte[] Module, byte[] Data, byte[] Signature)
{
    internal string Digest => BusinessFormat.Hash(Data);
}

// One wire format for the offline issuer and the fixed host. A manifest names no load paths.
internal static class BusinessFormat
{
    internal const string Module = "Game.Business.dll", Host = "Nova.Desktop.dll", Entry = "Project.Game";
    internal const string Schema = "nova.business.v1";
    internal const int MaxModule = 16 << 20;
    private const int MaxManifest = 2 << 20;
    private static readonly JsonSerializerOptions Json = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        UnmappedMemberHandling = JsonUnmappedMemberHandling.Disallow,
        RespectNullableAnnotations = true,
        RespectRequiredConstructorParameters = true,
        MaxDepth = 8
    };

    internal static void Require([DoesNotReturnIf(false)] bool valid, string code)
    {
        if (!valid) throw new InvalidDataException(code);
    }

    internal static string Hash(byte[] data) => Convert.ToHexStringLower(SHA256.HashData(data));
    internal static byte[] Serialize<T>(T data) => JsonSerializer.SerializeToUtf8Bytes(data, Json);
    internal static bool Digest(string? text) => text is { Length: 64 } && text.All(char.IsAsciiHexDigitLower);

    internal static void Plain(string path)
    {
        Require((File.GetAttributes(path) & FileAttributes.ReparsePoint) == 0, "reparse_point");
    }

    internal static byte[] Read(string path, int limit)
    {
        Plain(path);
        using var file = File.OpenRead(path);
        Require(file.Length > 0 && file.Length <= limit, "file_size:" + Path.GetFileName(path));
        byte[] bytes = new byte[(int)file.Length];
        file.ReadExactly(bytes);
        return bytes;
    }

    internal static void Write(string path, byte[] bytes)
    {
        using var file = new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.None);
        file.Write(bytes);
        file.Flush(flushToDisk: true);
    }

    internal static FileStream Writer(string path)
    {
        if (File.Exists(path)) Plain(path);
        for (int attempt = 0; ; ++attempt)
        {
            try
            {
                return new FileStream(path, FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None);
            }
            catch (IOException error) when ((error.HResult & 0xffff) == 32 && attempt < 100)
            {
                // A second independent window may start while the first writes a receipt.
                Thread.Sleep(10);
            }
        }
    }

    internal static void SeparateSaves(string directory, string saves)
    {
        var relative = Path.GetRelativePath(directory, saves);
        Require(Path.IsPathFullyQualified(relative) || relative == ".." ||
                relative.StartsWith(".." + Path.DirectorySeparatorChar, StringComparison.Ordinal),
                "saves_inside_install");
    }

    private static bool Mutable(string path) =>
        path == "project/assets.ids.json" ||
        (path.StartsWith("project/Assets/", StringComparison.Ordinal) && path.EndsWith(".json", StringComparison.Ordinal)) ||
        (path.StartsWith("art/", StringComparison.Ordinal) && path.LastIndexOf('/') == 3 &&
         path.EndsWith(".png", StringComparison.Ordinal));

    private static void EditReceipts(string folder, string name)
    {
        Require(Digest(name[".nova-edit-".Length..]) && Directory.Exists(folder), "edit_folder");
        foreach (var entry in Directory.EnumerateFileSystemEntries(folder))
        {
            Plain(entry);
            Require(File.Exists(entry), "edit_subdirectory");
            var leaf = Path.GetFileName(entry);
            if (leaf is "intent.json" or "result.json") continue;
            Require(leaf.StartsWith("payload-", StringComparison.Ordinal), "edit_file");
            string number = leaf["payload-".Length..];
            Require(number.Length is > 0 and <= 4 && (number.Length == 1 || number[0] != '0') &&
                    number.All(char.IsAsciiDigit), "edit_file");
        }
    }

    // Enumerate the installation, never paths supplied by the manifest. No follow-on search roots.
    private static IEnumerable<string> Files(string directory, int depth, bool edits)
    {
        Require(depth < 24, "directory_depth");
        Plain(directory);
        foreach (var path in Directory.EnumerateFileSystemEntries(directory))
        {
            Plain(path);
            if (depth == 0 && Path.GetFileName(path) == "business" && Directory.Exists(path)) continue;
            if (depth == 0 && Path.GetFileName(path).StartsWith(".nova-edit-", StringComparison.OrdinalIgnoreCase))
            {
                Require(edits && Path.GetFileName(path).StartsWith(".nova-edit-", StringComparison.Ordinal),
                        "edit_forbidden");
                EditReceipts(path, Path.GetFileName(path));
                continue;
            }
            if (Directory.Exists(path))
            {
                foreach (var nested in Files(path, depth + 1, edits)) yield return nested;
            }
            else yield return path;
        }
    }

    internal static Dictionary<string, string> Inventory(string directory, bool edits = false)
    {
        var files = new Dictionary<string, string>(StringComparer.Ordinal);
        var names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var source in Files(directory, 0, edits).Take(8193).Order(StringComparer.Ordinal))
        {
            string name = Path.GetRelativePath(directory, source).Replace('\\', '/');
            Require(files.Count < 8192 && name.Length <= 512 && names.Add(name), "file_inventory");
            Require(!string.Equals(Path.GetFileName(name), Module, StringComparison.OrdinalIgnoreCase),
                    "extra_business_module");
            using var file = File.OpenRead(source);
            files.Add(name, Convert.ToHexStringLower(SHA256.HashData(file)));
        }
        Require(files.ContainsKey(Host), "host_missing");
        return files;
    }

    private static Dictionary<string, string> Metadata(MetadataReader md)
    {
        var tags = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var h in md.GetAssemblyDefinition().GetCustomAttributes())
        {
            var attr = md.GetCustomAttribute(h);
            if (attr.Constructor.Kind != HandleKind.MemberReference) continue;
            var parent = md.GetMemberReference((MemberReferenceHandle)attr.Constructor).Parent;
            if (parent.Kind != HandleKind.TypeReference) continue;
            var type = md.GetTypeReference((TypeReferenceHandle)parent);
            if (md.GetString(type.Name) != nameof(AssemblyMetadataAttribute) ||
                md.GetString(type.Namespace) != "System.Reflection") continue;
            var reader = md.GetBlobReader(attr.Value);
            Require(reader.ReadUInt16() == 1, "host_metadata");
            string? key = reader.ReadSerializedString();
            string? value = reader.ReadSerializedString();
            if (key is "Nova.Project" or "Nova.Profile" or "Nova.Trust" or "Nova.HostPin")
                Require(value != null && tags.TryAdd(key, value), "host_metadata:" + key);
        }
        return tags;
    }

    // Read the executable's markers as metadata only. The issuer never runs project code.
    internal static HostStamp Identity(string directory)
    {
        string path = Path.Combine(directory, Host);
        Plain(path);
        using var stream = File.OpenRead(path);
        using var pe = new PEReader(stream);
        var md = pe.GetMetadataReader();
        Require(md.IsAssembly && md.GetString(md.GetAssemblyDefinition().Name) == "Nova.Desktop", "host_identity");
        var tags = Metadata(md);
        Require(tags.TryGetValue("Nova.Project", out var app) && app.Length is > 0 and <= 128 &&
                app.All(c => char.IsAsciiLetterLower(c) || char.IsAsciiDigit(c) || c is '.' or '-' or '_'),
                "host_project");
        Require(tags.TryGetValue("Nova.Profile", out var profile) && profile is "preview" or "pack", "host_profile");
        Require(tags.TryGetValue("Nova.Trust", out var trust) && trust.Length is > 0 and <= 512, "host_trust");
        return new HostStamp(app, profile, trust);
    }

    internal static void ValidateModule(byte[] module, BusinessBaseline baseline)
    {
        using var pe = new PEReader(new MemoryStream(module, writable: false));
        var md = pe.GetMetadataReader();
        Require(md.IsAssembly && md.GetString(md.GetAssemblyDefinition().Name) == "Game.Business", "module_identity");
        var tags = Metadata(md);
        Require(tags.GetValueOrDefault("Nova.Project") == baseline.Application, "module_project");
        Require(tags.GetValueOrDefault("Nova.Profile") == baseline.Profile, "module_profile");
        Require(tags.GetValueOrDefault("Nova.HostPin") == baseline.Files.GetValueOrDefault(Host), "module_host");
        bool host = false;
        foreach (var handle in md.AssemblyReferences)
        {
            var name = md.GetString(md.GetAssemblyReference(handle).Name);
            Require(name.Length > 0 && name.IndexOfAny(['/', '\\', ':']) == -1, "reference_name");
            if (name == "Nova.Desktop") host = true;
            if (baseline.Files.ContainsKey(name + ".dll")) continue;
            string shared = $"runtime/shared/Microsoft.NETCore.App/{baseline.Runtime}/{name}.dll";
            Require(baseline.Files.ContainsKey(shared), "dependency:" + name);
        }
        Require(host, "missing_host_reference");
        Require(md.TypeDefinitions.Any(h =>
        {
            var t = md.GetTypeDefinition(h);
            return md.GetString(t.Name) == "Game" && md.GetString(t.Namespace) == "Project" &&
                   (t.Attributes & TypeAttributes.VisibilityMask) == TypeAttributes.Public;
        }), "entry_type");
    }

    internal static void VerifyInstall(BusinessBaseline baseline, string directory, HostStamp host)
    {
        Require(baseline.Application == host.Application, "application_mismatch");
        Require(baseline.Profile == host.Profile, "profile_mismatch");
        Require(baseline.Trust == host.Trust, "issuer_mismatch");
        Require(baseline.Target == "win-x64" && RuntimeInformation.RuntimeIdentifier == baseline.Target &&
                RuntimeInformation.ProcessArchitecture == Architecture.X64 && baseline.Backend == "CoreCLR" &&
                baseline.Runtime == Environment.Version.ToString() && Digest(baseline.Sdk), "runtime_mismatch");
        var actual = Inventory(directory, baseline.Profile == "preview");
        foreach (var (name, expected) in baseline.Files)
        {
            Require(actual.Remove(name, out string? sha), "file_missing:" + name);
            Require(sha == expected || (baseline.Profile == "preview" && Mutable(name) && Digest(expected)),
                    "file_changed:" + name);
        }
        if (actual.Count != 0) throw new InvalidDataException("extra_file:" + actual.Keys.First());
    }

    internal static BusinessImage Load(string folder, string trust, string? expectedBaseline = null)
    {
        Plain(folder);
        byte[] data = Read(Path.Combine(folder, "manifest.json"), MaxManifest);
        byte[] signature = Read(Path.Combine(folder, "manifest.sig"), 64);
        byte[] key = Convert.FromBase64String(trust);
        using var verifier = ECDsa.Create();
        verifier.ImportSubjectPublicKeyInfo(key, out int read);
        Require(read == key.Length && verifier.KeySize == 256 && signature.Length == 64 &&
                verifier.VerifyData(data, signature, HashAlgorithmName.SHA256,
                                    DSASignatureFormat.IeeeP1363FixedFieldConcatenation), "manifest_signature");
        var manifest = JsonSerializer.Deserialize<BusinessManifest>(data, Json);
        Require(manifest != null && manifest.Schema == Schema && manifest.Entry == Entry &&
                manifest.Version is { Length: > 0 and <= 64 } && manifest.Version.All(char.IsAsciiLetterOrDigit),
                "manifest_format");
        Require(Serialize(manifest).AsSpan().SequenceEqual(data), "manifest_encoding");
        Require(manifest.Baseline.Trust == trust && manifest.BaselineSha256 == Hash(Serialize(manifest.Baseline)) &&
                (expectedBaseline == null || expectedBaseline == manifest.BaselineSha256), "baseline_mismatch");
        Require(File.Exists(Path.Combine(folder, Module)), "module_missing");
        byte[] module = Read(Path.Combine(folder, Module), MaxModule);
        Require(Hash(module) == manifest.ModuleSha256, "module_digest");
        ValidateModule(module, manifest.Baseline);
        Require(Directory.EnumerateFileSystemEntries(folder).Take(4).Count() == 3, "extra_business_file");
        return new BusinessImage(manifest, module, data, signature);
    }

    internal static BusinessImage Installed(string directory, string trust)
    {
        Plain(directory);
        var host = Identity(directory);
        Require(host.Trust == trust, "issuer_mismatch");
        var package = Load(Path.Combine(directory, "business"), trust);
        Require(package.Manifest.Version == "A", "baseline_version");
        VerifyInstall(package.Manifest.Baseline, directory, host);
        return package;
    }

    internal static void Publish(string directory, BusinessImage image)
    {
        Require(!Directory.Exists(directory), "slot_exists");
        var parent = Path.GetDirectoryName(directory) ?? throw new InvalidDataException("slot_parent");
        Plain(parent);
        string temp = Directory.CreateDirectory(Path.Combine(parent, ".slot-" + Guid.NewGuid().ToString("N"))).FullName;
        Write(Path.Combine(temp, Module), image.Module);
        Write(Path.Combine(temp, "manifest.json"), image.Data);
        Write(Path.Combine(temp, "manifest.sig"), image.Signature);
        Directory.Move(temp, directory);
    }
}
