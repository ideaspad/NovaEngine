using System.Reflection;
using System.Reflection.Metadata;
using System.Reflection.PortableExecutable;
using System.Runtime.InteropServices;
using System.Runtime.Loader;
using System.Security.Cryptography;
using System.Text.Json;

namespace Startup;

// A bounded probe format. The only optional private assembly is Eligibility.
// Neither manifest keys nor assembly names are used to construct file paths.
internal sealed class VerifiedPackage
{
    internal string Version { get; }
    internal string Digest { get; }
    private readonly byte[] rule;
    private readonly byte[]? dependency;

    private VerifiedPackage(string version, string digest, byte[] rule, byte[]? dependency)
        => (Version, Digest, this.rule, this.dependency) = (version, digest, rule, dependency);

    private static void Require(bool ok, string issue)
    {
        if (!ok) throw new InvalidDataException(issue);
    }

    internal static string ExecutionTarget => ResolveExecutionTarget(
        RuntimeInformation.RuntimeIdentifier, OperatingSystem.IsAndroid(),
        RuntimeInformation.IsOSPlatform(OSPlatform.Create("ANDROID")), OperatingSystem.IsLinux(),
        RuntimeInformation.OSArchitecture, RuntimeInformation.ProcessArchitecture);

    private static string ResolveExecutionTarget(string rid, bool android, bool androidPlatform, bool linux,
                                                 Architecture os, Architecture process)
    {
        if (!android && !androidPlatform)
        {
            Require(rid is not ("unknown" or "android-arm64"), "target");
            return rid;
        }

        // Android CoreCLR 10.0.16 on the API 34 probe reports "unknown".
        // The signed manifest must still name the exact execution target.
        Require(android && androidPlatform && !linux && os == Architecture.Arm64 &&
                process == Architecture.Arm64 && (rid is "unknown" or "android-arm64"), "target");
        return "android-arm64";
    }

    private static string Hash(byte[] bytes) => Convert.ToHexStringLower(SHA256.HashData(bytes));

    private static byte[] Read(string root, string name, int maxBytes, string issue)
    {
        try
        {
            using var file = File.OpenRead(Path.Combine(root, name));
            Require(file.Length > 0 && file.Length <= maxBytes, issue);
            var bytes = new byte[(int)file.Length];
            file.ReadExactly(bytes);
            return bytes;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            throw new InvalidDataException(issue, ex);
        }
    }

    private static bool ReferencesPrivateAssembly(byte[] image, string expectedName)
    {
        using var pe = new PEReader(new MemoryStream(image, writable: false));
        var metadata = pe.GetMetadataReader();
        Require(metadata.IsAssembly && metadata.GetString(metadata.GetAssemblyDefinition().Name) == expectedName,
                "assembly_identity");
        bool usesPrivate = false;
        foreach (var handle in metadata.AssemblyReferences)
        {
            string name = metadata.GetString(metadata.GetAssemblyReference(handle).Name);
            switch (name)
            {
                case "System.Runtime":
                case "Binding":
                    break;
                case "Eligibility" when expectedName == "Rule":
                    usesPrivate = true;
                    break;
                default:
                    throw new InvalidDataException("undeclared_reference");
            }
        }
        return usesPrivate;
    }

    internal static VerifiedPackage ReadCandidate(string root, byte[] content)
    {
        byte[] manifest = Read(root, "manifest.json", 16384, "manifest");
        byte[] signature = Read(root, "manifest.sig", 128, "signature");
        var host = typeof(VerifiedPackage).Assembly;
        using var key = host.GetManifestResourceStream("publisher.spki")!;
        var publicKey = new byte[(int)key.Length];
        key.ReadExactly(publicKey);
        using var issuer = ECDsa.Create();
        issuer.ImportSubjectPublicKeyInfo(publicKey, out int used);
        Require(used == publicKey.Length && issuer.VerifyData(manifest, signature, HashAlgorithmName.SHA256),
                "signature");

        // Validate the signed bytes themselves. Reject duplicate or unknown fields.
        var fields = new Dictionary<string, string>(StringComparer.Ordinal);
        using var json = JsonDocument.Parse(manifest);
        Require(json.RootElement.ValueKind == JsonValueKind.Object, "manifest");
        foreach (var field in json.RootElement.EnumerateObject())
        {
            Require(field.Value.ValueKind == JsonValueKind.String &&
                    fields.TryAdd(field.Name, field.Value.GetString()!), "manifest");
        }
        string Take(string name)
        {
            if (!fields.Remove(name, out string? value)) throw new InvalidDataException(name);
            return value;
        }
        void Match(string name, string expected) => Require(Take(name) == expected, name);

        Match("format", "nova-reward/1");
        Match("app", "reward");
        Match("target", ExecutionTarget);
        Match("runtime", Environment.Version.ToString());
        Match("host", Hash(File.ReadAllBytes(host.Location)));
        Match("binding", Hash(File.ReadAllBytes(typeof(IRule).Assembly.Location)));
        Match("content", Hash(content));
        Match("entry", "Business.Reward");
        Match("requiredFields", "points:int32");
        string version = Take("version");
        Require(version.Length is > 0 and <= 64 && version.All(char.IsAsciiLetterOrDigit), "version");

        byte[] rule = Read(root, "Rule.dll", 4 << 20, "module");
        string digest = Hash(rule);
        Match("module", digest);
        string depends = Take("eligibility");
        Require(fields.Count == 0, "manifest");
        Require(ReferencesPrivateAssembly(rule, "Rule") == (depends != ""), "dependency_declaration");
        byte[]? dependency = null;
        if (depends != "")
        {
            dependency = Read(root, "Eligibility.dll", 4 << 20, "missing_dependency");
            Require(Hash(dependency) == depends, "dependency_digest");
            ReferencesPrivateAssembly(dependency, "Eligibility");
        }
        return new VerifiedPackage(version, digest, rule, dependency);
    }

    // Only verified images can supply the private module and its dependency.
    // The execution context deliberately shares exactly one SDK with the host.
    private sealed class RuleContext(byte[]? helper) : AssemblyLoadContext
    {
        protected override Assembly Load(AssemblyName name) => name.Name switch
        {
            "Binding" => typeof(IRule).Assembly,
            "System.Runtime" => Default.LoadFromAssemblyName(name),
            "Eligibility" when helper != null => LoadFromStream(new MemoryStream(helper, writable: false)),
            _ => throw new FileNotFoundException(name.Name)
        };
    }

    internal IRule Start()
    {
        var context = new RuleContext(dependency);
        var assembly = context.LoadFromStream(new MemoryStream(rule, writable: false));
        Type entry = assembly.GetType("Business.Reward", throwOnError: true)!;
        if (!typeof(IRule).IsAssignableFrom(entry)) throw new InvalidDataException("entry_contract");
        return (IRule)Activator.CreateInstance(entry)!;
    }
}
