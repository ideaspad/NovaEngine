#nullable enable
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace Nova.Application;

internal sealed record Config(
    string Project, string Profile, string Title, int Width, int Height,
    string Content, string? ContentPin, string? BuildId,
    string Art, string Compatibility, string ArtPin, string FirstGuid, string[]? Slots,
    string SdkId, string SourceRevision, string? AuthoringPin = null)
{
    internal static readonly JsonSerializerOptions Json = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        RespectNullableAnnotations = true, RespectRequiredConstructorParameters = true,
        UnmappedMemberHandling = JsonUnmappedMemberHandling.Disallow,
        MaxDepth = 32
    };

    internal static readonly string Root = Path.TrimEndingDirectorySeparator(AppContext.BaseDirectory);
    internal ulong TextureId => ulong.Parse(FirstGuid, NumberStyles.AllowHexSpecifier, CultureInfo.InvariantCulture);
    internal string ContentDirectory => Path.Combine(Root, Content);

    internal static string UserDirectory()
    {
        var assembly = typeof(Config).Assembly;
        string Tag(string key) => assembly.GetCustomAttributes<AssemblyMetadataAttribute>()
            .Single(a => a.Key == key).Value ?? throw new InvalidDataException("host_metadata");
        var name = Tag("Nova.Project");
        string profile = Tag("Nova.Profile");
        BusinessFormat.Require(name.Length is > 0 and <= 128 && char.IsAsciiLetterLower(name[0])
            && name.All(c => char.IsAsciiLetterLower(c) || char.IsAsciiDigit(c) || c is '.' or '-' or '_')
            && profile is "preview" or "pack", "host_identity");
        string local = Environment.GetEnvironmentVariable("LOCALAPPDATA") ??
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
        BusinessFormat.Require(Path.IsPathFullyQualified(local), "user_directory");
        return Path.GetFullPath(Path.Combine(local, "Nova", name, profile));
    }

    internal static Config Read(BusinessBoot boot)
    {
        var bytes = BusinessFormat.Read(Path.Combine(Root, "application.json"), 16 * 1024);
        var app = JsonSerializer.Deserialize<Config>(bytes, Json) ?? throw new InvalidDataException("configuration");
        BusinessFormat.Require(app.Project == boot.Application && app.Profile == boot.Profile
            && app.Art == "art" && app.TextureId != 0 && app.FirstGuid.Length == 16
            && BusinessFormat.Digest(app.SdkId) && app.SdkId == boot.SdkId && BusinessFormat.Digest(app.SourceRevision)
            && app.Title.Length is > 0 and <= 160, "application_binding");
        CheckCanvas(app.Width, app.Height);
#if NOVA_PACK_ONLY
        BusinessFormat.Require(app.Profile == "pack" && app.Content == "delivery"
            && BusinessFormat.Digest(app.ContentPin) && BusinessFormat.Digest(app.BuildId)
            && app.Slots == null && app.AuthoringPin == null, "pack_binding");
#else
        BusinessFormat.Require(app.Profile == "preview" && app.Content == "project"
            && app.ContentPin == null && app.BuildId == null && app.Slots is { Length: 16 }
            && BusinessFormat.Digest(app.AuthoringPin), "preview_binding");
#endif
        return app;
    }

    internal static void CheckCanvas(int width, int height) =>
        BusinessFormat.Require(width is > 0 and <= 8192 && height is > 0 and <= 8192
            && (long)width * height <= 1 << 24, "canvas_limit");

#if !NOVA_PACK_ONLY
    // Capture the reader's input names, including the identity ledger. Never infer
    // a source revision from device pixels. The authoring tool compares its own
    // file identities independently when a client supplies discovery information.
    internal string ProjectDigest()
    {
        string root = ContentDirectory;
        var files = new List<string> { "nova.project.json", "types.json", "assets.ids.json" };
        var options = new EnumerationOptions { RecurseSubdirectories = true, IgnoreInaccessible = false,
            AttributesToSkip = FileAttributes.ReparsePoint, MaxRecursionDepth = 32 };
        foreach (string path in Directory.EnumerateFiles(Path.Combine(root, "Assets"), "*.json", options))
            files.Add(Path.GetRelativePath(root, path).Replace('\\', '/'));
        files.Sort(StringComparer.Ordinal);
        using var hash = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        foreach (string file in files)
        {
            string path = Path.Combine(root, file);
            BusinessFormat.Plain(path);
            using var data = File.OpenRead(path);
            hash.AppendData(Encoding.UTF8.GetBytes(file + "\0"));
            hash.AppendData(SHA256.HashData(data));
        }
        return Convert.ToHexStringLower(hash.GetHashAndReset());
    }
#endif
}

#if !NOVA_PACK_ONLY
internal sealed record Discovery(string SdkId, string BuildId, string ContentRevision, string SourceRevision);
internal sealed record CaptureOptions(string Out, int Width = 0, int Height = 0, int Divisor = 0,
    int PhaseX = 0, int PhaseY = 0, bool Passive = false, Discovery? Discovery = null, bool Control = false)
{
    internal static CaptureOptions Read(string path)
    {
        byte[] bytes = BusinessFormat.Read(path, 16 * 1024);
        var value = JsonSerializer.Deserialize<CaptureOptions>(bytes, Config.Json)
            ?? throw new InvalidDataException("missing_session");
        BusinessFormat.Require(Path.IsPathFullyQualified(value.Out), "output_absolute");
        string folder = Path.GetFullPath(value.Out);
        string relative = Path.GetRelativePath(Config.Root, folder);
        BusinessFormat.Require(Path.IsPathFullyQualified(relative) ||
            relative.StartsWith("..\\", StringComparison.Ordinal), "output_inside_install");
        BusinessFormat.Plain(folder);
        BusinessFormat.Require(!Directory.EnumerateFileSystemEntries(folder).Any(), "output_not_empty");
        return value with { Out = folder };
    }
}
#endif
