using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using Nova.Assets;

internal static class Program
{
    private static readonly JsonSerializerOptions Json = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        IncludeFields = true,
        Converters = { new JsonStringEnumConverter() }
    };

    private static Dictionary<string, string> Options(string[] args, params string[] allowed)
    {
        var result = new Dictionary<string, string>(StringComparer.Ordinal);
        for (int i = 1; i < args.Length; i += 2)
        {
            if (i + 1 >= args.Length || !allowed.Contains(args[i]) ||
                string.IsNullOrWhiteSpace(args[i + 1]) || !result.TryAdd(args[i], args[i + 1]))
                throw new ArgumentException($"Invalid or duplicate option {args[i]}.");
        }
        return result;
    }

    private static string Required(Dictionary<string, string> options, string key) =>
        options.TryGetValue(key, out string? value) ? value : throw new ArgumentException($"Missing {key}.");

    private static string OutputPath(string path, params string[] inputs)
    {
        string output = Path.GetFullPath(path);
        if (Path.Exists(output)) throw new IOException($"Expected a new directory at {output}.");
        foreach (string input in inputs)
        {
            string relative = Path.GetRelativePath(input, output);
            if (!Path.IsPathRooted(relative) && relative != ".." &&
                !relative.StartsWith(".." + Path.DirectorySeparatorChar, StringComparison.Ordinal))
                throw new IOException("Capture output must be separate from the input.");
        }
        return output;
    }

    private static string Store(string directory, string file, ReadOnlySpan<byte> bytes)
    {
        using var target = new FileStream(Path.Combine(directory, file), FileMode.CreateNew, FileAccess.Write);
        target.Write(bytes);
        return Convert.ToHexStringLower(SHA256.HashData(bytes));
    }

    private sealed class Recorder(string output, Display display, Panel panel, Shop shop)
    {
        private readonly Guid session = Guid.NewGuid();
        private int sequence;

        internal void Frame(string name, string action, AssetGraph graph, string revision,
                            IReadOnlyDictionary<string, string> hashes, string[] reads, AssetFault? fault)
        {
            Paint paint = panel.Prepare(graph, shop, action == "occlude");
            var quads = paint.Quads;
            var receipt = display.Draw(quads);
            panel.Present(paint, receipt.Presented == 1);
            if (receipt.Status != 0 || receipt.Submitted != 1 || receipt.Presented != 1 ||
                receipt.Readback != 1 || receipt.Records != quads.Length ||
                display.Pixels.Length != Display.Width * Display.Height * 4)
                throw new InvalidOperationException($"Drawing {name} failed. {receipt}");

            string file = name + ".rgba";
            string sha256 = Store(output, file, display.Pixels);
            var frame = new
            {
                schema = 1, mode = Mode, session, pid = Environment.ProcessId, name, action,
                sequence = ++sequence, width = Display.Width, height = Display.Height,
                revision, reads, hashes,
                fault = fault == null ? null : new { fault.Code, fault.File, fault.Path, fault.Offset },
                game = shop.Snapshot(), view = panel.Snapshot(paint), receipt, file, sha256
            };
            string record = name + ".json";
            string pin = Store(output, record, JsonSerializer.SerializeToUtf8Bytes(frame, Json));
            Console.WriteLine(JsonSerializer.Serialize(new { name, file = record, sha256 = pin }, Json));
            Console.Out.Flush();
        }
    }

#if NOVA_PACK_ONLY
    private const string Mode = "pack";

    private static void Capture(string[] args)
    {
        var options = Options(args, "--input", "--out", "--build-id", "--revision",
                              "--content", "--compatibility", "--delivery");
        string input = Required(options, "--input");
        string content = Required(options, "--content");
        string output = OutputPath(Required(options, "--out"), input, content);
        string revision = Required(options, "--revision");
        var reader = PackReader.Open(input, revision, Required(options, "--build-id"));
        reader.CheckGraph(PreviewLoader.Decode(reader.Startup()));
        var files = reader.Complete();
        var graph = PreviewLoader.Decode(files);
        reader.CheckGraph(graph);
        reader.Verify();

        using var shop = new Shop(graph, Cards.Catalog(path => files[path]), reader.Verify);
        Directory.CreateDirectory(output);
        using var display = new Display(false, content,
                                       Required(options, "--compatibility"), Required(options, "--delivery"));
        using var panel = new Panel();
        new Recorder(output, display, panel, shop).Frame("initial", "frame", graph, revision,
                                                        new Dictionary<string, string>(), [], null);
        reader.Verify();
    }
#else
    private const string Mode = "source";

    internal static string StoreEvidence(string directory, string file, ReadOnlySpan<byte> bytes) =>
        Store(directory, file, bytes);

    private static (string Name, string Action) Command(string line, HashSet<string> used)
    {
        using var request = JsonDocument.Parse(line);
        var item = request.RootElement;
        string? name = item.GetProperty("name").GetString();
        string? action = item.GetProperty("action").GetString();
        if (item.EnumerateObject().Count() != 2 || string.IsNullOrEmpty(name) || name.Length > 64 ||
            !name.All(c => char.IsAsciiLetterLower(c) || char.IsAsciiDigit(c) || c == '-') ||
            action is not ("frame" or "reload" or "occlude") ||
            (used.Count == 0 && (name != "initial" || action != "frame")) || !used.Add(name))
            throw new InvalidDataException("Expected a unique frame name and a valid action.");
        return (name, action);
    }

    internal static string? ReadCommand(Display display)
    {
        // The driver can be busy comparing an isolated preview. Keep pumping
        // this window on its owner thread while the input pipe is idle.
        var request = System.Threading.Tasks.Task.Run(Console.ReadLine);
        while (!request.Wait(16))
        {
            display.Next();
            if (display.Closed) throw new IOException("Capture window was closed.");
        }
        return request.GetAwaiter().GetResult();
    }

    private static PngSource Blade(PreviewSnapshot snapshot)
    {
        var image = PngSource.Capture(snapshot, 0xc300000000000012UL, 7);
        // The visual pick uses the quad alpha directly. A translucent texel
        // or a spatially varying slice needs a different contribution rule.
        int alpha = checked((int)((image.Y * image.Width + image.X) * 4 + 3));
        if (image.SliceWidth != 1 || image.SliceHeight != 1 || image.Rgba[alpha] != 255)
            throw new AssetFault("unsupported_pick_slice", image.Path);
        return image;
    }

    private static void Capture(string[] args)
    {
        var options = Options(args, "--input", "--out");
        string input = Required(options, "--input");
        string output = OutputPath(Required(options, "--out"), input);
        var loader = new PreviewLoader(input);
        var names = new HashSet<string>(StringComparer.Ordinal);
        var command = Command(Console.ReadLine() ?? throw new EndOfStreamException("Missing first frame."), names);

        var initial = loader.Prepare();
        var current = initial;
        var image = Blade(initial);
        using var shop = new Shop(initial.Graph, Cards.Catalog(initial.Read), () => loader.Verify(initial));
        Directory.CreateDirectory(output);
        using var display = new Display(false);
        using var panel = new Panel();
        display.Stage(image);
        loader.Verify(initial);
        var recorder = new Recorder(output, display, panel, shop);
        recorder.Frame(command.Name, command.Action, initial.Graph, initial.Digest, initial.Hashes,
                       loader.Reads, null);

        while (ReadCommand(display) is string line)
        {
            var (name, action) = Command(line, names);
            AssetFault? fault = null;
            if (action == "reload")
            {
                bool staged = false;
                try
                {
                    var next = loader.Prepare(current, Cards.SceneRoot);
                    var pending = shop.Prepare(next.Graph, Cards.Catalog(next.Read), () => loader.Verify(next));
                    PngSource nextImage = image;
                    if (next.Hashes[image.Path] != image.Digest ||
                        next.Hashes[image.Path + ".meta"] != image.MetaDigest)
                    {
                        nextImage = Blade(next);
                        display.Stage(nextImage);
                        staged = true;
                    }
                    shop.Publish(pending);
                    current = next;
                    image = nextImage;
                }
                catch (AssetFault error)
                {
                    if (staged) display.Discard();
                    fault = error;
                }
            }

            // Rejected input is diagnosed on a new rendering of the active
            // snapshot, never by reusing the last RGBA file.
            recorder.Frame(name, action, current.Graph, current.Digest, current.Hashes,
                           action == "reload" ? loader.Reads : [], fault);
        }
    }
#endif

    public static int Main(string[] args)
    {
        try
        {
            Console.OutputEncoding = new UTF8Encoding(false);
#if !NOVA_PACK_ONLY
            if (args.Length == 0 || args[0] == "--play")
            {
                var options = Options(args, "--input", "--out");
                string root = options.GetValueOrDefault("--input",
                    Path.Combine(AppContext.BaseDirectory, "..", "project"));
                string? output = options.TryGetValue("--out", out var path) ? OutputPath(path, root) : null;
                Play.Run(Path.GetFullPath(root), output);
                return 0;
            }
            Console.InputEncoding = new UTF8Encoding(false, true);
            if (args.Length > 0 && args[0] is "--exercise" or "--exercise-assets")
            {
                var options = Options(args, "--input", "--out");
                string root = Path.GetFullPath(Required(options, "--input"));
                string output = OutputPath(Required(options, "--out"), root);
                if (args[0] == "--exercise-assets") Play.ExerciseAssets(root, output);
                else Play.Exercise(root, output);
                return 0;
            }
#endif
            if (args.Length == 0 || args[0] != "--capture")
                throw new ArgumentException("Expected --capture and input and output options.");
            Capture(args);
            return 0;
        }
        catch (Exception error)
        {
            Console.Error.WriteLine(error);
            return 1;
        }
    }
}
