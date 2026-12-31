using System.Text.Json;
using System.Security.Cryptography;
using Nova.Gameplay;
using Startup;

// A fresh process is the only activation boundary. No hot unload, no in-process retry.
string install = AppContext.BaseDirectory;
byte[] content = File.ReadAllBytes(Path.Combine(install, "scores.json"));
int[] points = JsonSerializer.Deserialize<int[]>(content)!;
VerifiedPackage? selected = null;
string? rejection = null;
if (args.Length == 1)
{
    try { selected = VerifiedPackage.ReadCandidate(args[0], content); }
    catch (InvalidDataException ex) { rejection = ex.Message; }
    catch (JsonException) { rejection = "manifest"; }
    catch (CryptographicException) { rejection = "signature"; }
    catch (BadImageFormatException) { rejection = "image"; }
}
else if (args.Length != 0) return 2;

try
{
    selected ??= VerifiedPackage.ReadCandidate(Path.Combine(install, "baseline"), content);
    var game = selected.Start();
    do
    {
        bool[] allowed = points.Select(p => game.CanClaim(p)).ToArray();
        // Exercise the fixed public SDK without performing a real award.
        bool[] visible = allowed.Select(value => new GameObject2D(1) { Visible = value }.Visible).ToArray();
        Console.WriteLine(JsonSerializer.Serialize(new
        {
            pid = Environment.ProcessId, version = selected.Version, module = selected.Digest,
            entry = game.GetType().FullName, rejection, points, allowed, visible
        }));
    } while (Console.ReadLine() == "evaluate");
    return 0;
}
catch (Exception ex)
{
    Console.Error.WriteLine($"startup_failed: {ex.GetType().Name}: {ex.Message}");
    return 1;
}
