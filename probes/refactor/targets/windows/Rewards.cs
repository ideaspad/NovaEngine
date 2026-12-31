#if SEARCH_CONTROL
// Same assembly and type as the real dependency, deliberately different behavior.
namespace Business;
public static class Score
{
    public static bool IsEligible(int points) => false;
}
#else
using System.Reflection;
using System.Runtime.Loader;
using System.Security.Cryptography;
using System.Text.Json;

namespace Startup;

// Linked with the RFBOOT verifier and journal. The separate invocation of Main
// only stages packages. Every rule call occurs in the Windows game's Update.
public static class Rewards
{
    private static readonly string Install = Path.GetDirectoryName(typeof(Rewards).Assembly.Location)!;
    private static readonly byte[] Content = File.ReadAllBytes(Path.Combine(Install, "scores.json"));
    private static ActivationStore Store(string state) => new(state, Path.Combine(Install, "baseline"),
        path => VerifiedPackage.ReadCandidate(path, Content), _ => { });

    public static int Main(string[] args)
    {
        try
        {
            Console.WriteLine(Store(args[0]).Stage(args[1]).Manifest);
            return 0;
        }
        catch (Exception error) when (error is IOException or InvalidOperationException or InvalidDataException)
        {
            Console.Error.WriteLine(error.Message);
            return 1;
        }
    }

    private static Guid? LoadSearchControl()
    {
        string? path = Environment.GetEnvironmentVariable("RFPORT_CONTROL");
        if (path is null) return null;
        var loaded = AssemblyLoadContext.Default.LoadFromAssemblyPath(path);
        var found = AssemblyLoadContext.Default.LoadFromAssemblyName(new AssemblyName("Eligibility"));
        var call = found.GetType("Business.Score", true)!.GetMethod("IsEligible")!.CreateDelegate<Func<int, bool>>();
        if (loaded != found || call(12)) throw new InvalidOperationException("invalid search control");
        return found.ManifestModule.ModuleVersionId;
    }

    public static Func<ulong, ulong, bool[]> Open()
    {
        using var document = JsonDocument.Parse(Content);
        var points = document.RootElement.GetProperty("points").Deserialize<int[]>()!;
        foreach (var file in document.RootElement.GetProperty("files").EnumerateObject())
        {
            using var stream = File.OpenRead(Path.Combine(Install, "..", file.Name));
            if (Convert.ToHexStringLower(SHA256.HashData(stream)) != file.Value.GetString())
                throw new InvalidDataException("client mismatch");
        }
        var control = LoadSearchControl();
        string log = Environment.GetEnvironmentVariable("RFPORT_LOG")!;
        var store = Store(Environment.GetEnvironmentVariable("RFPORT_STATE")!);
        var launch = store.Select();
        var rule = launch.Package.Start();
        var assembly = rule.GetType().Assembly;
        var context = AssemblyLoadContext.GetLoadContext(assembly)!;
        if (context == AssemblyLoadContext.Default || assembly.Location != "")
            throw new InvalidDataException("rule outside isolated context");

        ulong first = 0;
        return (frame, timeNs) =>
        {
            // The driver sends refresh only after the first business frame was
            // submitted. A private desktop can lack a presentable surface.
            bool confirmed = false;
            if (launch.Attempt is Guid attempt && first != 0 && frame > first)
            {
                store.Confirm(new Health(attempt, launch.Generation, 1));
                confirmed = true;
            }
            if (first == 0) first = frame;
            var allowed = points.Select(rule.CanClaim).ToArray();
            var helper = context.Assemblies.SingleOrDefault(a => a.GetName().Name == "Eligibility");
            if (helper != null && helper.Location != "") throw new InvalidDataException("non-private dependency");
            File.AppendAllText(log, JsonSerializer.Serialize(new
            {
                pid = Environment.ProcessId, runtime = Environment.Version.ToString(), frame, timeNs,
                version = launch.Package.Version, module = launch.Package.Digest, entry = rule.GetType().FullName,
                ruleId = assembly.ManifestModule.ModuleVersionId, helperId = helper?.ManifestModule.ModuleVersionId,
                control, reason = launch.Reason, attempt = launch.Attempt, generation = launch.Generation,
                points, allowed, confirmed
            }) + "\n");
            return allowed;
        };
    }
}
#endif
