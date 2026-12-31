// Standalone test body. The runner retains the actual CounterInput and Receipt
// declarations and replaces only the display in its private copy of the game.
// Errors are always scripted. In graphics mode the actual hidden host handles
// every message and every successful draw, including the first after a wait.
internal sealed class Display : IDisposable
{
    internal static string? Output;
    private readonly WindowDisplay? native = Output == null ? null : new WindowDisplay(false);
    private readonly System.Collections.Generic.List<CounterInput> inputs = new();
    private readonly System.Collections.Generic.List<Receipt> frames = new();
    private string? evidence;

    internal const int Width = 960, Height = 540;
    internal bool Closed { get; private set; }
    internal byte[] Pixels => throw new InvalidOperationException("unexpected pixels");
    internal int Stages, Discards, Retries, Extra;
    internal ulong Frame;
    internal Action<char>? Edit;
    private readonly System.Collections.Generic.Queue<(int Result, string Keys)> plan = new();
    private readonly System.Collections.Generic.Queue<char> keys = new();
    private byte[]? pending;
    private ulong serial;
    private long started;
    private static long Now => System.Diagnostics.Stopwatch.GetTimestamp();

    internal Display(bool visible, string? content = null, string? compatibility = null, string? delivery = null) { }

    internal void Script(string name, (int, string)[] script)
    {
        if (Output != null) evidence = Path.Combine(Output, name);
        foreach (var step in script) plan.Enqueue(step);
        started = Now;
    }

    internal void CheckDone()
    {
        if (plan.Count != 0 || keys.Count != 0)
            throw new InvalidDataException($"unconsumed draws {plan.Count} or input {keys.Count}");
        if (evidence != null)
        {
            using var log = new FileStream(evidence + ".json", FileMode.CreateNew);
            System.Text.Json.JsonSerializer.Serialize(log, new { inputs, frames });
        }
    }

    internal void Stage(PngSource source)
    {
        ++Stages;
        native?.Stage(source);
    }

    internal void Discard()
    {
        ++Discards;
        native?.Discard();
        pending = null;
    }

    internal CounterInput Next()
    {
        if (System.Diagnostics.Stopwatch.GetElapsedTime(started).TotalSeconds > 8)
            throw new TimeoutException("waiting for unexpected input");
        while (keys.TryDequeue(out char key))
        {
            if (key == '|') return default; // empty queue observed, new messages can now arrive
            if (key is '*' or '!') { Edit!(key); continue; }
            if (key == 'C') Closed = true;
            CounterInput input = key switch
            {
                'L' or 'R' => new(513, key == 'L' ? 224 : 704, 262, 0, ++serial, 0),
                'l' or 'r' => new(514, key == 'l' ? 224 : 704, 262, 0, ++serial, 0),
                'F' => new(256, 0, 0, 117, ++serial, 0),
                'P' => new(256, 0, 0, 116, ++serial, 0),
                'T' => new(256, 0, 0, 82, ++serial, 0),
                'E' => new(256, 0, 0, 27, ++serial, 0),
                'C' => new(16, 0, 0, 0, ++serial, 0),
                _ => throw new InvalidDataException("unknown input")
            };
            if (native == null) return input;
            var delivered = native.Send(input.Message, input.Message == 256 ? (int)input.Key : input.X, input.Y);
            if (delivered != (input with { Injected = 1 }))
                throw new InvalidDataException($"unexpected window message {delivered}");
            inputs.Add(delivered);
            return delivered;
        }
        return default;
    }

    internal Receipt Draw(ReadOnlySpan<PaintQuad> commands, bool capture = true, bool shortReadback = false)
    {
        if (shortReadback || commands.Length == 0)
            throw new InvalidDataException($"invalid draw after frame {Frame}");
        if (!plan.TryDequeue(out var step))
        {
            // Complete any queued click before reporting its effects. Even a
            // single extra draw fails the case independently of the grant count.
            if (keys.Count == 0) throw new InvalidDataException($"extra draw after frame {Frame}");
            ++Extra;
            step = (0, "");
        }
        else if (keys.Count != 0) throw new InvalidDataException("previous input reached another draw");
        foreach (char key in step.Keys) keys.Enqueue(key);
        var bytes = MemoryMarshal.AsBytes(commands);
        if (pending != null)
        {
            ++Retries;
            if (!bytes.SequenceEqual(pending)) throw new InvalidDataException("submission changed");
        }
        pending = step.Result is 5 or 6 ? bytes.ToArray() : null;
        if (step.Result == 6) return default(Receipt) with { Status = 6, BeginQpc = 8, EndQpc = 9 };
        ++Frame;
        if (step.Result == 0 && native != null)
        {
            var actual = native.Draw(commands, capture: true);
            if (actual is not { Status: 0, Submitted: 1, Readback: 1, Presented: 1 } ||
                actual.Records != commands.Length || actual.Frame != (ulong)frames.Count + 1)
                throw new InvalidDataException($"failed native submission {actual}");
            using var output = new FileStream($"{evidence}-{actual.Frame}.rgba", FileMode.CreateNew);
            output.Write(native.Pixels);
            frames.Add(actual);
            return actual;
        }
        var receipt = new Receipt(Frame, 1, 1, Frame, 0, 1, 1, 1, (uint)commands.Length,
            1, 1, capture ? 1u : 0u, step.Result == 0 ? 1u : 0u, (uint)step.Result, 8, 9);
        return step.Result switch
        {
            51 => receipt with { Status = 5, Submitted = 0 },
            52 => receipt with { Status = 5, Records = 0 },
            53 => receipt with { Status = 5, Readback = 1 },
            61 => receipt with { Status = 6 },
            _ => receipt
        };
    }

    internal Receipt Redraw(bool capture = true) => throw new InvalidOperationException("stale frame");
    internal CounterInput Send(uint message, int x, int y) => throw new InvalidOperationException("injected");
    public void Dispose()
    {
        native?.Dispose();
        Closed = true;
    }
}

internal static partial class Play
{
    internal sealed partial class Session
    {
        internal static void TestWindow(string project)
        {
            string scene = Path.Combine(project, "assets", "scene.json");
            var original = File.ReadAllBytes(scene);

            void Run(string name, (int, string)[] steps, int retries = 0, int grants = 0,
                     bool changed = false, bool refused = false, bool rejected = false,
                     bool hidden = false, bool reopen = false)
            {
                using var display = new Display(!hidden);
                var loader = new Nova.Assets.PreviewLoader(project);
                using var preview = new Preview(project, display, loader, loader.Prepare());
                var first = preview.Active;
                display.Script(name, steps);
                display.Edit = key => File.WriteAllBytes(scene, key == '*' ? [.. original, 10] : [123]);
                bool failed = false;
                try
                {
                    if (!hidden) preview.Interact();
                    else if (reopen) preview.Reopen(new CounterInput(256, 0, 0, 117, 1, 1), true);
                    else first.Draw(preview.Panel, 0, false);
                }
                catch (InvalidOperationException e) when (e.Message.StartsWith("Unexpected play receipt ") ||
                                                          e.Message.StartsWith("Unexpected reopen receipt "))
                {
                    failed = true;
                }
                finally
                {
                    if (!File.ReadAllBytes(scene).AsSpan().SequenceEqual(original)) File.WriteAllBytes(scene, original);
                }
                display.CheckDone();
                var current = preview.Active;
                var shop = current.shop;
                if (failed != rejected || display.Retries != retries || display.Extra != 0 ||
                    shop.Requests != grants || shop.Grants != grants || shop.Bursts != grants ||
                    shop.Left.Claimed != (grants == 1) || shop.Right.Claimed || current.pressed != 0 ||
                    changed == ReferenceEquals(first, current) || changed == first.shop.Scene.IsLoaded ||
                    !shop.Scene.IsLoaded || (grants != 0 && current.live != 12) ||
                    display.Stages != (changed || refused || reopen ? 2 : 1) ||
                    (display.Discards > 0) != (refused || (reopen && rejected) || name == "failed-f5") ||
                    (preview.Error?.Code == "source_changed") != (name == "stale-candidate") ||
                    (current.reloadFault != null) != (name == "failed-f5"))
                    throw new InvalidDataException($"wrong state in {name}, grants {shop.Grants}, live {current.live}, extra {display.Extra}");
                Console.WriteLine($"{name} submitted={display.Frame} retries={retries} grants={grants}");
            }

            Run("startup", [(5, "LlF"), (6, "RrT"), (0, "|E")], retries: 2);
            Run("escape", [(5, "FE")]);
            Run("close", [(6, "C")]);
            Run("leave-on-retry", [(6, ""), (5, "E")], retries: 1);
            Run("non-retryable", [(4, "")], rejected: true);
            Run("device-error", [(5, ""), (2, "")], retries: 1, rejected: true);
            Run("wrong-submit", [(51, "")], rejected: true);
            Run("wrong-count", [(52, "")], rejected: true);
            Run("wrong-readback", [(53, "")], rejected: true);
            Run("wrong-minimized", [(61, "")], rejected: true);
            Run("strict-hidden", [(5, "")], rejected: true, hidden: true);
            Run("strict-hidden-f6", [(5, "")], rejected: true, hidden: true, reopen: true);
            Run("cancel-press", [(0, "L"), (5, "lF"), (0, ""), (0, "|l"), (0, "E")], retries: 1);
            Run("single-grant", [(0, "L"), (0, "l"), (5, "RrTF"), (6, "Ll"),
                (0, "|E")], retries: 2, grants: 1);
            Run("restart", [(0, "L"), (0, "l"), (0, "F"), (5, "Rr"), (0, "|E")],
                retries: 1, changed: true);
            Run("stale-candidate", [(0, "L"), (0, "l"), (0, "F"), (5, "*"), (0, "|E")],
                grants: 1, refused: true);
            Run("failed-f5", [(0, "L"), (0, "l"), (0, "!P"), (5, ""), (0, "|E")],
                retries: 1, grants: 1);
            // An entire click arrives inside the final successful submission,
            // after the preceding pause has already drained the queue.
            Run("late-f6", [(0, "F"), (5, ""), (0, "Rr|E")], retries: 1, changed: true);
            Run("late-open", [(6, ""), (0, "Ll|E")], retries: 1);
            Run("late-click", [(0, "L"), (0, "l"), (5, ""), (0, "Rr|E")], retries: 1, grants: 1);
            Run("fresh-click", [(5, ""), (0, "Rr|L"), (0, "l"), (0, "E")], retries: 1, grants: 1);
            Run("cancel-f6", [(0, "F"), (5, "E")], reopen: true);
            Run("closing-after-publish", [(0, "F"), (5, ""), (0, "C")], retries: 1, changed: true);
            Run("fatal-f6", [(0, "F"), (5, ""), (4, "")], retries: 1, rejected: true, reopen: true);
        }
    }
}

internal static class Recovery
{
    public static void Main(string[] args)
    {
        Display.Output = args.Length == 2 ? args[1] : null;
        try { Play.Session.TestWindow(args[0]); }
        catch (Exception error)
        {
            Console.Error.WriteLine(error);
            Environment.ExitCode = 1;
        }
    }
}
