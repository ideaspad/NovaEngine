#nullable enable
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text.Json;
using Desktop;
using Nova.Gameplay;
using Nova.Language;

namespace StarportLoop;

internal sealed record Event(string Name, string Action, uint Id, uint Generation, ulong Registration,
    ulong Frame, ulong Now, ulong Elapsed, uint Width, uint Height, string Gesture, int X, int Y, bool Present);

internal static unsafe class Driver
{
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private static readonly nint MainImage = NativeLibrary.GetMainProgramHandle();
    private static readonly delegate* unmanaged[Cdecl]<nint, NovaLangScope*, ulong, ulong, uint*, uint*, uint*, uint>
        Frame = (delegate* unmanaged[Cdecl]<nint, NovaLangScope*, ulong, ulong, uint*, uint*, uint*, uint>)
        NativeLibrary.GetExport(MainImage, "PortFrame");
    private static readonly HashSet<(uint, uint, ulong)> Suspended = [];
#if PLAY_VIEW
    private static readonly Dictionary<(uint, uint, ulong), Port> Owned = [];
    private static readonly Dictionary<uint, Nova.Ui.UiDisplay> Retired = [];
    private static NovaLangScope target;
    private static Port? creating;

    private static Game2D Create()
    {
        var game = new Port { WorldId = target.registration, Target = target.id };
#if NOVA_PACK_ONLY
        using var session = JsonDocument.Parse(File.ReadAllBytes("session.json"));
        string? pin = session.RootElement.GetProperty("contentRevision").GetString();
        string? buildId = session.RootElement.GetProperty("buildId").GetString();
        if (Buttons.FactoryBuildId() != buildId) throw new InvalidDataException("factory_build_mismatch");
        game.Stage(Buttons.Read(Path.Combine(Environment.CurrentDirectory, "delivery"), pin, buildId));
#else
        game.Stage(Buttons.Read(Path.Combine(Environment.CurrentDirectory, "project"), null, null));
#endif
        creating = game;
        return game;
    }
#endif

    private static NovaLangGame Bind()
    {
        nint bind = NativeLibrary.GetExport(MainImage, "PortBind");
        var check = (delegate* unmanaged[Cdecl]<uint*, uint, NovaLangApi**, uint*, uint>)bind;
        var layout = Native.Layout();
        layout[0] ^= 1;
        NovaLangApi* table = null;
        uint bad = uint.MaxValue;
        fixed (uint* words = layout)
        {
            if (check(words, Native.WordCount, &table, &bad) != (uint)NovaLangStatus.Incompatible ||
                bad != 0 || table != null) throw new InvalidDataException("invalid ABI accepted");
        }
        NovaLangGame game = default;
#if PLAY_VIEW
        uint status = GameHost.Bind(bind, &game, Create, failure => Console.Error.WriteLine(failure));
#else
        delegate* unmanaged[Cdecl]<nint, NovaLangGame*, uint> enter = &Game.Enter;
        uint status = enter(bind, &game);
#endif
        if (status != 0 || game.version != Native.Version || game.bytes != sizeof(NovaLangGame))
            throw new InvalidOperationException($"Starport entry failed with {status}");
        return game;
    }

    private static void Input(Event step, Span<uint> row)
    {
        row.Clear();
        row[0] = 0x4e470002;
        row[1] = step.Width;
        row[2] = step.Height;
        if (step.Gesture is "down" or "held") row[7] = 2;
        if (step.Gesture is "idle" or "held") return;
        if (step.Gesture is not ("down" or "up" or "tap")) throw new InvalidDataException("edge kind");
        row[4] = step.Gesture == "tap" ? 2u : 1u;
        for (int i = 0; i < row[4]; ++i)
        {
            int offset = 9 + i * 4;
            row[offset] = 256u | (uint)(step.Gesture == "up" || i == 1 ? EdgeKind.Uncapture : EdgeKind.Capture);
            row[offset + 1] = 1;
            row[offset + 2] = unchecked((uint)step.X);
            row[offset + 3] = unchecked((uint)step.Y);
        }
    }

    private static object Run(NovaLangGame game, Event step)
    {
        NovaLangScope scope = new() { id = step.Id, generation = step.Generation, registration = step.Registration,
                                      frameId = step.Frame };
        var key = (scope.id, scope.generation, scope.registration);
        uint status = 0;
        uint* calls = stackalloc uint[2] { 0, 0 };
        uint[] rows = [];
        object? observed = null;
        string? ticket = null;
        string? receipt = null;
        ulong elapsed = step.Elapsed;
        switch (step.Action)
        {
            case "start":
#if PLAY_VIEW
                target = scope;
#endif
                status = game.start(&scope);
#if PLAY_VIEW
                if (status == 0) Owned.Add(key, creating ?? throw new InvalidDataException("no game"));
                creating = null;
#endif
                break;
            case "suspend":
                if (!Suspended.Add(key)) throw new InvalidDataException("double suspend");
#if PLAY_VIEW
                Owned[key].Suspend();
#endif
                break;
            case "resume":
                if (!Suspended.Remove(key)) throw new InvalidDataException("resume without suspend");
#if PLAY_VIEW
                Owned[key].Resume();
#endif
                break;
            case "wait":
                if (!Suspended.Contains(key)) throw new InvalidDataException("not suspended");
                break;
            case "deliver":
                NovaLangRequest request = new() { id = scope.id, generation = scope.generation, serial = 1,
                                                  registration = scope.registration };
                status = game.deliver(&request, 42);
                game.settle(&request, status);
                break;
            case "stop":
#if PLAY_VIEW
                var display = Owned.GetValueOrDefault(key)?.Shown;
#endif
                status = game.stop(&scope);
                if (status == 0)
                {
                    Suspended.Remove(key);
#if PLAY_VIEW
                    if (display != null) Retired[scope.id] = display;
                    Owned.Remove(key);
#endif
                }
                break;
            case "blur":
            case "redraw":
            case "frame":
                if (Suspended.Contains(key)) throw new InvalidDataException("simulation while suspended");
#if PLAY_VIEW
                if (step.Action == "blur") Owned[key].CancelCaptures();
#else
                // The S1 application gets only active time from the host. In S3 we
                // deliberately pass the wall gap through to the resume guard.
                if (step.Action == "redraw") elapsed = 0;
#endif
                uint* input = stackalloc uint[9 + 64 * 4];
                uint* output = stackalloc uint[3 + GameFrame.MaxSprites * 10];
                Input(step, new Span<uint>(input, 9 + 64 * 4));
                status = Frame((nint)game.frame, &scope, step.Now, elapsed, input, output, calls);
                if (status == 0)
                {
                    if (calls[0] != 1 || calls[1] != 1 || output[1] != 0 || output[2] > GameFrame.MaxSprites)
                        throw new InvalidDataException("incomplete transfer");
                    rows = new ReadOnlySpan<uint>(output + 3, checked((int)output[2] * 10)).ToArray();
#if PLAY_VIEW
                    var live = Owned[key];
                    if (Retired.Remove(scope.id, out var old))
                        ticket = live.Present(old, 1, true).ToString();
                    receipt = live.Present(true, step.Present).ToString();
#endif
                }
                break;
            default:
                throw new InvalidDataException("unrecognized step");
        }
#if PLAY_VIEW
        if (Owned.TryGetValue(key, out var port))
        {
            observed = new { port.Chinese, port.Launched, port.Height, port.Time, port.Holding, port.Clicked,
                             port.WorldId, port.Target, port.TargetGeneration, port.InstanceId,
                             port.InputVersion, port.PresentedVersion, port.ActiveRevision, port.Plume };
        }
#endif
        return new { step, status = ((NovaLangStatus)status).ToString(), elapsed, ticket, receipt,
                     inputCalls = calls[0], drawCalls = calls[1], rows, observed };
    }

    public static int Main()
    {
        try
        {
            NovaLangGame game = Bind();
            var steps = JsonSerializer.Deserialize<Event[]>(Console.OpenStandardInput(), Json)
                ?? throw new InvalidDataException("events");
            foreach (var step in steps) Console.WriteLine(JsonSerializer.Serialize(Run(game, step), Json));
            if (Suspended.Count != 0) throw new InvalidDataException("unclosed suspension");
#if PLAY_VIEW
            if (Owned.Count != 0) throw new InvalidDataException("unclosed registration");
#endif
            return 0;
        }
        catch (Exception error)
        {
            Console.Error.WriteLine(error);
            return 1;
        }
    }
}
