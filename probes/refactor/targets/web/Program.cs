using System.Reflection;
using System.Reflection.Metadata;
using System.Reflection.PortableExecutable;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.JavaScript;
using System.Runtime.Loader;
using System.Runtime.Versioning;
using System.Security.Cryptography;
using System.Text.Json;
using Nova.Gameplay;
using Startup;

[assembly: SupportedOSPlatform("browser")]
namespace WebProbe;

// The page verifies the issuer and package before handing the exact images to
// this instance. A new document is the only way to launch a different rule.
public static partial class App
{
    private static readonly Guid Instance = Guid.NewGuid();
    private static IRule? rule;
    private static string? module;
    private static string? dependency;
    private static int frames;

    public static int Main() => OperatingSystem.IsBrowser() && IntPtr.Size == 4 ? 0 : 1;

    [JSExport]
    public static string Runtime() => Environment.Version.ToString();

    private static string Hash(byte[] bytes) => Convert.ToHexStringLower(SHA256.HashData(bytes));

    private static bool ReferencesHelper(byte[] bytes, string expected)
    {
        using var pe = new PEReader(new MemoryStream(bytes, writable: false));
        var metadata = pe.GetMetadataReader();
        string name = metadata.GetString(metadata.GetAssemblyDefinition().Name);
        if (name != expected) throw new InvalidDataException("assembly_identity");
        bool needsHelper = false;
        foreach (var handle in metadata.AssemblyReferences)
        {
            string reference = metadata.GetString(metadata.GetAssemblyReference(handle).Name);
            if (reference == "Eligibility" && expected == "Rule") needsHelper = true;
            else if (reference is not ("Binding" or "System.Runtime"))
                throw new InvalidDataException("undeclared_reference");
        }
        return needsHelper;
    }

    [JSExport]
    public static void Inspect(string image, string helper)
    {
        if (ReferencesHelper(Convert.FromBase64String(image), "Rule") != (helper.Length > 0))
            throw new InvalidDataException("dependency_declaration");
        if (helper.Length > 0) ReferencesHelper(Convert.FromBase64String(helper), "Eligibility");
    }

    [JSExport]
    public static void Start(string image, string helper)
    {
        if (module != null) throw new InvalidOperationException("already_started");
        Inspect(image, helper);
        var bytes = Convert.FromBase64String(image);
        var extra = Convert.FromBase64String(helper);
        module = Hash(bytes);
        dependency = extra.Length == 0 ? "" : Hash(extra);
        Assembly Load(byte[] verified) => AssemblyLoadContext.Default.LoadFromStream(
            new MemoryStream(verified, writable: false));
        if (extra.Length > 0) Load(extra);
        var entry = Load(bytes).GetType("Business.Reward", throwOnError: true)!;
        rule = (IRule)Activator.CreateInstance(entry)!;
    }

    [JSExport]
    public static string Frame(string content)
    {
        if (rule == null) throw new InvalidOperationException("not_started");
        int[] points = JsonSerializer.Deserialize<int[]>(content)!;
        var allowed = points.Select(rule.CanClaim).ToArray();
        var visible = allowed.Select(value => new GameObject2D(1) { Visible = value }.Visible).ToArray();
        if (allowed.Length != 4 || allowed[0] || !visible[^1])
            throw new InvalidOperationException("invalid_frame");
        return JsonSerializer.Serialize(new {
            instance = Instance, frame = ++frames, entry = rule.GetType().FullName, module, dependency,
            points, allowed, visible, target = RuntimeInformation.RuntimeIdentifier,
            runtime = Runtime(), binding = typeof(IRule).Assembly.ManifestModule.ModuleVersionId
        });
    }
}
