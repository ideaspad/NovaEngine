#nullable enable
using System;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Security.Cryptography;
using Nova.Gameplay;
using Nova.Language;

namespace Live;

internal sealed partial class FlightLoop
{
    internal readonly record struct Stamp(Guid Session, long World, ulong Instance,
                                          ulong Generation, uint Player, ulong Frame, string Screen);

    private const int Words = 3 + GameFrame.MaxSprites * 10;
    private readonly uint[] commands = new uint[Words];
    private Stamp? offered;
    private object? state;
    private string? image;
    private uint pulse;
    private int droppedInput, droppedDeliveries;
    internal Stamp? Accepted { get; private set; }
    internal int Advances { get; private set; }
    internal ulong Ended { get; private set; }

    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    internal static extern GameFrame Borrow(Session session, ulong now, ulong dt,
                                           ReadOnlySpan<uint> input, Span<uint> words);

    private Stamp CurrentStamp() => new(session, worldId, Main.InstanceId, World.Scenes.MainGeneration,
                                        Battle?.Sim.PlayerId ?? 0, frameNumber, ScreenName);

    internal void FrameAccepted()
    {
        ObjectDisposedException.ThrowIf(disposed, this);
        Accepted = offered ?? throw new InvalidOperationException("No completed frame to accept.");
    }

    private bool Current(Stamp stamp)
    {
        if (disposed || stamp.Session != session || stamp.World != worldId ||
            stamp.Instance != Main.InstanceId || stamp.Generation != World.Scenes.MainGeneration ||
            stamp.Player != (Battle?.Sim.PlayerId ?? 0))
            return false;
        return true;
    }

    // Delivery callbacks run on the game thread. Do not apply an old result to
    // the next instance merely because it has the same content or scene name.
    internal bool DeliverImage(Stamp owner, byte[] png)
    {
        if (!Current(owner)) { ++droppedDeliveries; return false; }
        image = Convert.ToHexStringLower(SHA256.HashData(png));
        return true;
    }

    internal Action<uint> Subscribe(Stamp owner) => value =>
    {
        if (!Current(owner)) { ++droppedDeliveries; return; }
        pulse = value;
    };

    internal object Step(ref GameFrame frame) => Step(ref frame, Accepted);
    internal object Step(ref GameFrame frame, Stamp? inputOwner)
    {
        RequireTarget(ref frame);
        offered = null;
        state = null;
        ++frameNumber;
        ulong before = Main.InstanceId, generation = World.Scenes.MainGeneration;
        int advances = Advances;
        Array.Clear(commands, 0, 3);
        commands[0] = 0x4e470002;
        commands[1] = frame.ActiveContentVersion;
        bool fresh = inputOwner is { } stamp && stamp == Accepted && Current(stamp) &&
            stamp.Screen == ScreenName;
        Span<uint> silent = stackalloc uint[9];
        silent.Clear();
        silent[0] = commands[0];
        silent[1] = frame.Width;
        silent[2] = frame.Height;
        silent[3] = frame.ActiveContentVersion;
        var buffer = Borrow(frame.Session, frame.TimeNs, frame.ElapsedNs, silent, commands);
        try
        {
            CheckExit();
            if (fresh) Advance(ref frame);
            else
            {
                droppedInput += frame.EdgeCount;
                Advance(ref buffer);
            }
        }
        catch (LifecycleException error) when (exitRequested && error.Failures.All(
                   e => e.Error is OperationCanceledException))
        {
            throw new OperationCanceledException("Flight stopped during Update.", error);
        }
        finally
        {
            if (exitRequested)
                foreach (var request in history)
                    if (!request.Settled) request.Cancel();
            ++Ended;
            World.EndFrame();
            Settle();
        }

        // Only complete command lists escape to the host. Redraw copies the
        // final affine rows, including the first viewport's VFX snapshot.
        object[] items = Hangar?.Draw(ref buffer) ?? [];
        Battle?.Draw(ref buffer);
        DrawNavigation(ref buffer);
        Overlay?.Invoke(ref buffer);
        CheckExit();
        var sim = Battle?.Sim;
        state = new
        {
            session, world = worldId, thread, frame = frameNumber, revision = prepared.Revision,
            scene = Battle == null ? "Hangar" : "Flight", screen = ScreenName, before, beforeGeneration = generation,
            instance = Main.InstanceId, generation = World.Scenes.MainGeneration, content = frame.ActiveContentVersion,
            input = frame.EdgeCount, droppedInput, ended = Ended, advanced = Advances != advances, advances = Advances,
            deliveries = new { image, pulse, rejected = droppedDeliveries },
            callbacks = new { outcomes, updates = Battle?.Updates ?? 0 },
            request = history.LastOrDefault()?.Report(), items, ticks = Ticks, gems = Gems, lives = Lives,
            shield = sim?.Shield ?? false, score = sim?.Score ?? 0, x = sim?.PlayerX, lane = sim?.Lane,
            player = sim?.PlayerId, commands = buffer.SpriteCount
        };
        Copy(ref frame);
        offered = CurrentStamp();
        return state;
    }

    private void RequireTarget(ref GameFrame frame)
    {
        ObjectDisposedException.ThrowIf(disposed, this);
        if (thread != Environment.CurrentManagedThreadId)
            throw new InvalidOperationException("A World belongs to its opening thread.");
        if (frame.Width != 960 || frame.Height != 540 || frame.SpriteCount != 0)
            throw new ArgumentException("Expected an empty 960 x 540 target.");
    }

    internal object Redraw(ref GameFrame frame)
    {
        RequireTarget(ref frame);
        if (state == null || offered == null) throw new InvalidOperationException("No complete draw to replay.");
        Copy(ref frame);
        return state;
    }

    private void Copy(ref GameFrame frame)
    {
        frame.ContentVersion = commands[1];
        for (int i = 0; i < commands[2]; ++i)
        {
            var row = commands.AsSpan(3 + 10 * i, 10);
            var m = System.Runtime.InteropServices.MemoryMarshal.Cast<uint, float>(row[..6]);
            frame.Transform(row[7], m[0], m[1], m[2], m[3], m[4], m[5], row[6], row[8], row[9]);
        }
    }

    private void DrawNavigation(ref GameFrame frame)
    {
        if (Battle == null)
        {
            frame.Draw(3100, 360, 460, 240, 72, 0x020722b0, 8);
            frame.Draw(3101, 360, navigation.Held(1) ? 457 : 454, 240, 72, texture: 8);
        }
        else if (Returning)
        {
            // Berth marks and a return arrow frame the game's hovering ship.
            uint accent = navigation.Held(2) ? 0xffd16bff : 0x62fff0ff;
            float y = navigation.Held(2) ? 493 : 490;
            frame.Draw(3110, 360, y - 36, 240, 72, 0x07153068);
            frame.Draw(3111, 360, y - 36, 240, 2, accent);
            frame.Draw(3112, 360, y + 34, 240, 2, accent);
            frame.Draw(3113, 384, y - 3, 44, 6, accent);
            frame.Transform(3114, 18, 10, 378, -18, 0, y, accent);
            frame.Transform(3115, 18, 10, 378, 18, 0, y, accent);
            for (uint i = 0; i < 3; ++i)
                frame.Draw(3116 + i, 534, y - 16 + 14 * i, 42, 5, accent);
        }
    }
}
