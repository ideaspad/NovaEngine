#nullable enable
using System;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using Desktop;
using Nova.Application;
using Nova.Authoring;
using Nova.Gameplay;

namespace Project;

/// <summary>Owns one Starfall session. The platform supplies time, pointer edges and presentation receipts.</summary>
public sealed partial class Game : IApplication
{
    private sealed class Navigation : Behaviour
    {
        internal Action? Change;
        protected override void Update(float dt)
        {
            var change = Change;
            Change = null;
            change?.Invoke();
        }
    }

    private readonly int owner = Environment.CurrentManagedThreadId;
    private World world = new();
    private readonly UiContext navigation = new();
    private readonly Func<CancellationToken, Task<SceneDefinition>> loadFlight;
    private Navigation director = null!;
    private PreparedScene prepared = null!;
    private StartInfo info = null!;
    private BadgePanel badge = null!;
    private Hangar? hangar;
    private Mission? mission;
    private SceneLoadRequest? change;
    private bool launching, changing, disposed, awaitingPresentation, interactive;
    private ulong submission;

    private static readonly UiRect Dock = new(360, 454, 240, 72);
    private bool Returning => hangar == null && (mission == null || mission.Screen is Screen.Won or Screen.Lost);
    private bool Victory => mission?.Screen == Screen.Won;

    public Game() : this(null) { }

    // A scene provider may complete in this traversal or a later frame.
    internal Game(Func<CancellationToken, Task<SceneDefinition>>? provider) => loadFlight = provider ?? Flight;

    public void Start(StartInfo info)
    {
        RequireOwner();
        ObjectDisposedException.ThrowIf(disposed, this);
        ArgumentNullException.ThrowIfNull(info);
        if (this.info != null) throw new InvalidOperationException("Starfall has already started.");
        this.info = info;
        try
        {
            prepared = ReadHangar();
            world.Create("Navigation", obj => director = obj.AddComponent<Navigation>());
            hangar = new(prepared.Load(world));
            // Only zero-argument play has the host's presentation clock.
            // Controlled sessions resolve each gesture in its input step.
            badge = new(info.SaveRoot, info.SincePresentationNs, realtime: info.SincePresentationNs != null);
        }
        catch
        {
            Dispose();
            throw;
        }
    }

    private PreparedScene ReadHangar() =>
        ProjectScene.Prepare(info.Content, "starfall:hangar", info.ContentPin, info.BuildId);

    private Task<SceneDefinition> Flight(CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        return Task.FromResult(new SceneDefinition("starfall:flight",
            builder => builder.Create("Flight").AddComponent<Mission>(), () =>
            {
                // The player launches the version they saw. If a source disappeared
                // or changed since that view, keep the hangar until an explicit reload.
                if (ReadHangar().Revision != prepared.Revision)
                    throw new InvalidDataException("Hangar changed since it was displayed.");
            }));
    }

    private void Navigate()
    {
        launching = hangar != null;
        BeginRequest();
        director.Change = () =>
        {
            change = world.Scenes.RequestLoadScene(launching ? loadFlight : _ => Task.FromResult(prepared.Definition));
            changing = true;
        };
        world.Advance(0);
    }

    private void Handoff()
    {
        if (!changing || change == null || !change.Completion.IsCompleted) return;
        changing = false;
        FinishRequest();
        _ = change.Completion.Exception;
        if (change.CommittedScene == null) return;
        if (world.Scenes.Main != change.CommittedScene)
            throw new InvalidOperationException("Scene ownership changed during a handoff.");

        // An activation failure still retired the old scene. Offer an explicit
        // trip back to the hangar instead of retrying an action on the old objects.
        hangar = null;
        mission = null;
        badge.Reset();
        if (!change.Completion.IsCompletedSuccessfully) return;
        if (launching)
            mission = change.CommittedScene.Roots[0].GetRequiredComponent<Mission>();
        else
            hangar = new(prepared.Resolve(change.CommittedScene));
    }

    private void Advance(ref GameFrame frame)
    {
        if (changing) return;
        if (interactive && (hangar != null || Returning))
        {
            var dock = new UiButton(hangar != null ? 1u : 2u, Dock);
            navigation.Update(ref frame, [dock]);
            if (navigation.Clicked(dock.Id))
            {
                Navigate();
                return;
            }
        }
        if (hangar != null)
        {
            world.Advance(hangar.AdvanceBy(frame.ElapsedNs));
            return;
        }
        if (mission == null) return;

        float dt = (float)(Math.Min(frame.ElapsedNs, 150_000_000UL) * 1e-9);
        if (interactive && mission.ReadControls(ref frame, dt))
            world.Advance(dt);
    }

    public void Update(ref GameFrame frame)
    {
        RequireStarted();
        if (frame.Width != 960 || frame.Height != 540 || frame.SpriteCount != 0)
            throw new ArgumentException("Starfall requires an empty 960 x 540 canvas.");
        if (awaitingPresentation)
            throw new InvalidOperationException("Present the outstanding frame before advancing.");
        BeginFrame();
        var previous = mission?.Screen;
        var origin = world.Scenes.Main;
        try { Advance(ref frame); }
        finally { world.EndFrame(); }
        Handoff();
        if (origin != world.Scenes.Main || previous != mission?.Screen)
        {
            CancelInput();
            LayoutChanged();
            if (previous is Screen.Won or Screen.Lost && mission?.Screen == Screen.Playing)
                badge.Reset();
        }

        if (hangar != null) hangar.Draw(ref frame);
        else if (mission != null) mission.Draw(ref frame);
        else DrawRecovery(ref frame);
        DrawNavigation(ref frame);
        // No more crystals can be collected after the final crossing. Recheck
        // the actual count at CLAIM even if this flight prepared private files.
        if (!changing && mission is { Screen: Screen.Playing } flight && flight.Sim.SafeLane < 0)
            badge.Prime(flight.Sim.Gems);
        if (Victory && !changing) badge.Update(ref frame, true, mission!.Sim.Gems);
        awaitingPresentation = true;
        interactive = false;
    }

    public void Presented(ulong submission)
    {
        RequireStarted();
        if (!awaitingPresentation || submission <= this.submission)
            throw new InvalidOperationException("Unexpected Starfall presentation.");
        this.submission = submission;
        awaitingPresentation = false;
        interactive = !changing;
        if (Victory && interactive) badge.Presented(submission);
    }

    public void CancelInput()
    {
        RequireStarted();
        navigation.Reset();
        mission?.CancelInput();
        badge.CancelInput();
    }

    private static void DrawRecovery(ref GameFrame frame)
    {
        frame.Draw(1, 0, 0, frame.Width, frame.Height, texture: 6);
        frame.Draw(3200, 380, 124, 200, 200, 0xff7f8fff, 1);
        frame.Draw(3201, 460, 320, 40, 40, 0xffbd77ff, 5);
    }

    private void DrawNavigation(ref GameFrame frame)
    {
        if (hangar != null)
        {
            frame.Draw(3100, Dock.X, Dock.Y + 6, Dock.Width, Dock.Height, 0x020722b0, 8);
            frame.Draw(3101, Dock.X, Dock.Y + (navigation.Held(1) ? 3 : 0), Dock.Width, Dock.Height, texture: 8);
        }
        else if (Returning)
        {
            uint accent = navigation.Held(2) ? 0xffd16bff : 0x62fff0ff;
            float y = navigation.Held(2) ? 493 : 490;
            frame.Draw(3110, Dock.X, y - 36, Dock.Width, Dock.Height, 0x07153068);
            frame.Draw(3111, Dock.X, y - 36, Dock.Width, 2, accent);
            frame.Draw(3112, Dock.X, y + 34, Dock.Width, 2, accent);
            frame.Draw(3113, 384, y - 3, 44, 6, accent);
            frame.Transform(3114, 18, 10, 378, -18, 0, y, accent);
            frame.Transform(3115, 18, 10, 378, 18, 0, y, accent);
            for (uint i = 0; i < 3; ++i)
                frame.Draw(3116 + i, 534, y - 16 + 14 * i, 42, 5, accent);
        }
    }

    private void RequireOwner()
    {
        if (Environment.CurrentManagedThreadId != owner)
            throw new InvalidOperationException("Starfall must run on its World thread.");
    }

    private void RequireStarted()
    {
        RequireOwner();
        ObjectDisposedException.ThrowIf(disposed, this);
        if (info == null) throw new InvalidOperationException("Start Starfall first.");
    }

    public void Dispose()
    {
        if (disposed) return;
        RequireOwner();
        disposed = true;
        try { world.Dispose(); }
        finally { badge?.Dispose(); }
    }

    partial void BeginFrame();
    partial void BeginRequest();
    partial void FinishRequest();
    partial void LayoutChanged();
}
