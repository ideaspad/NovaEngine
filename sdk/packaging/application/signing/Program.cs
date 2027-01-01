using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.Versioning;
using System.Security.Cryptography;
using System.Text.Json;
using Nova.Application;
using static Nova.Application.BusinessFormat;

// This tool is never shipped in an application. Explicit init only, current Windows user.
[SupportedOSPlatform("windows")]
internal static class Program
{
    private static int Main(string[] args)
    {
        try
        {
            Console.WriteLine(JsonSerializer.Serialize(Run(args)));
            return 0;
        }
        catch (Exception e)
        {
            Console.Error.WriteLine(JsonSerializer.Serialize(new { ok = false, error = e.Message }));
            return 2;
        }
    }

    private static object Run(string[] args)
    {
        Require(args.Length >= 3 && args.Length % 2 == 1, "usage:init|public|sign|candidate|verify|stage");
        var values = new Dictionary<string, string>(StringComparer.Ordinal);
        for (int i = 1; i < args.Length; i += 2)
            Require(values.TryAdd(args[i], args[i+1]) && !string.IsNullOrWhiteSpace(args[i+1]), "argument");
        string Take(string name) => values.Remove(name, out var text) ? text :
                                     throw new ArgumentException("missing:" + name);
        string mode = args[0];
        if (mode is "verify" or "stage")
        {
            string directory = Path.TrimEndingDirectorySeparator(Path.GetFullPath(Take("--app")));
            string trusted = Take("--trust");
            string sdkId = Take("--sdk");
            var original = Installed(directory, trusted);
            Require(original.Manifest.Baseline.Sdk == sdkId, "sdk_mismatch");
            if (mode == "stage")
            {
                string saves = Path.TrimEndingDirectorySeparator(Path.GetFullPath(Take("--save")));
                string source = Path.GetFullPath(Take("--candidate"));
                Require(values.Count == 0, "stage_arguments");
                SeparateSaves(directory, saves);
                string ready = new BusinessStore(saves, original).Stage(source);
                return new { ok = true, ready };
            }
            Require(values.Count == 0, "unexpected_argument");
            return Summary(original);
        }
        string key = Path.GetFullPath(Take("--key"));
        if (mode is "init" or "public")
        {
            Require(values.Count == 0, "unexpected_argument");
            using var signer = mode == "init" ? Initialize(key) : PrivateKey(key);
            return new { ok = true, trust = Convert.ToBase64String(signer.ExportSubjectPublicKeyInfo()) };
        }
        Require(mode is "sign" or "candidate", "unknown_command");
        string app = Path.TrimEndingDirectorySeparator(Path.GetFullPath(Take("--app")));
        string path = Path.GetFullPath(Take("--module"));
        string sdk = Take("--sdk");
        string version = mode == "sign" ? "A" : Take("--version");
        string output = mode == "sign" ? Path.Combine(app, "business") : Path.GetFullPath(Take("--out"));
        Require(values.Count == 0 && Digest(sdk), "sdk_or_argument");
        Require(mode == "sign" || version is { Length: > 0 and <= 64 } &&
                version != "A" && Array.TrueForAll(version.ToCharArray(), char.IsAsciiLetterOrDigit), "version");
        string prefix = app + Path.DirectorySeparatorChar;
        Require(!key.StartsWith(prefix, StringComparison.OrdinalIgnoreCase) &&
                !path.StartsWith(prefix, StringComparison.OrdinalIgnoreCase) &&
                (mode == "sign" || !output.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)), "issuer_isolation");
        Plain(app);
        using var issuer = PrivateKey(key);
        string trust = Convert.ToBase64String(issuer.ExportSubjectPublicKeyInfo());
        var host = Identity(app);
        Require(host.Trust == trust, "issuer_mismatch");
        BusinessBaseline baseline;
        if (mode == "sign")
        {
            baseline = new(host.Application, host.Profile, "win-x64", Environment.Version.ToString(),
                           "CoreCLR", sdk, trust, Inventory(app));
        }
        else
        {
            var previous = Load(Path.Combine(app, "business"), trust);
            Require(previous.Manifest.Version == "A" && sdk == previous.Manifest.Baseline.Sdk, "sdk_mismatch");
            baseline = previous.Manifest.Baseline;
        }
        byte[] module = Read(path, MaxModule);
        ValidateModule(module, baseline);
        VerifyInstall(baseline, app, host);
        var manifest = new BusinessManifest(Schema, version, Entry, Hash(module), Hash(Serialize(baseline)), baseline);
        byte[] data = Serialize(manifest);
        byte[] signature = issuer.SignData(data, HashAlgorithmName.SHA256,
                                           DSASignatureFormat.IeeeP1363FixedFieldConcatenation);
        var image = new BusinessImage(manifest, module, data, signature);
        Publish(output, image);
        Require(Load(output, trust).Digest == image.Digest, "published_bytes");
        VerifyInstall(baseline, app, host);
        return Summary(image);
    }

    private static object Summary(BusinessImage image) => new
    {
        ok = true, version = image.Manifest.Version, trust = image.Manifest.Baseline.Trust,
        manifestSha256 = image.Digest, moduleSha256 = image.Manifest.ModuleSha256,
        baselineSha256 = image.Manifest.BaselineSha256
    };

    private static ECDsa Initialize(string path)
    {
        using var signer = ECDsa.Create(ECCurve.NamedCurves.nistP256);
        byte[] raw = signer.ExportPkcs8PrivateKey();
        try { Write(path, ProtectedData.Protect(raw, null, DataProtectionScope.CurrentUser)); }
        finally { CryptographicOperations.ZeroMemory(raw); }
        var restored = PrivateKey(path);
        Require(restored.ExportSubjectPublicKeyInfo().AsSpan().SequenceEqual(signer.ExportSubjectPublicKeyInfo()),
                "issuer_readback");
        return restored;
    }

    private static ECDsa PrivateKey(string path)
    {
        byte[] raw = ProtectedData.Unprotect(Read(path, 4096), null, DataProtectionScope.CurrentUser);
        var issuer = ECDsa.Create();
        try
        {
            issuer.ImportPkcs8PrivateKey(raw, out int read);
            Require(read == raw.Length && issuer.KeySize == 256, "issuer_format");
            return issuer;
        }
        catch { issuer.Dispose(); throw; }
        finally { CryptographicOperations.ZeroMemory(raw); }
    }
}
