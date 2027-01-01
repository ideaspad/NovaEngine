#nullable enable
using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using Desktop;
using Nova.Authoring;
using Nova.Gameplay;

namespace Live;

internal sealed partial class FlightLoop : IDisposable
{
    // Persistent objects precede the first scene. The provider can observe the
    // second Update only if launching did not mutate the active traversal.
    private sealed class Director : Behaviour
    {
        internal FlightLoop Game = null!;
        protected override void Update(float dt)
        {
            if (Game.intent != null) Game.issued = Game.Post(Game.intent, false, Game.beforeGeneration);
        }
    }

    private sealed class Observer : Behaviour
    {
        internal FlightLoop Game = null!;
        protected override void Update(float dt)
        {
            if (Game.issued != null) ++Game.issued.Followers;
        }
    }

    private static long nextWorld;
    private readonly PreparedScene prepared;
    private readonly List<Transition> history = [];
    private readonly UiContext navigation = new();
    private readonly Guid session = Guid.NewGuid();
    private readonly long worldId = Interlocked.Increment(ref nextWorld);
    private readonly int thread = Environment.CurrentManagedThreadId;
    private string? intent;
    private Transition? issued;
    private float previewTime;
    private bool disposed;
    private bool exitRequested;
    private ulong frameNumber;
    private ulong beforeGeneration;
    private int outcomes;
    internal World World { get; } = new();
    internal Bays? Hangar { get; private set; }
    internal Mission? Battle { get; private set; }
    internal Scene Main => World.Scenes.Main!;
    internal IReadOnlyList<Transition> Requests => history;
    internal ulong LastId => history.LastOrDefault()?.Id ?? 0;
    internal void RequestExit() => exitRequested = true;
    private void CheckExit()
    {
        if (exitRequested) throw new OperationCanceledException("Flight stopped.");
    }
    internal string ScreenName => Battle == null ? "Hangar" : Battle.Ready ? Battle.State.ToString() : "Recovery";
    internal int Ticks => (int)MathF.Round((Battle?.Sim.Elapsed ?? 0) * 100);
    internal int Lives => Battle?.Sim.Lives ?? 0;
    internal int Gems => Battle?.Sim.Gems ?? 0;
    internal bool HoldNext { get; set; }
    internal string FaultNext { get; set; } = "";
    internal Action<bool>? Outcome { get; set; }
    internal delegate void Paint(ref GameFrame frame);
    internal Paint? Overlay { get; set; }

    internal FlightLoop(string directory, string? pin = null, string? buildId = null)
    {
        try
        {
            prepared = ProjectScene.Prepare(directory, "starfall:hangar", pin, buildId);
            World.Create("Navigation", o => o.AddComponent<Director>().Game = this);
            World.Create("Witness", o => o.AddComponent<Observer>().Game = this);
            Hangar = new(prepared.Load(World));
        }
        catch
        {
            World.Dispose();
            throw;
        }
    }

    internal Bays Resolve(Scene scene) => new(prepared.Resolve(scene));

    private Transition Post(string target, bool additive, ulong generation)
    {
        if (FaultNext is not ("" or "verify" or "missing" or "awake"))
            throw new ArgumentException("Unknown fault.");
        var request = new Transition(target, FaultNext, HoldNext, additive, frameNumber, Main, generation);
        FaultNext = "";
        HoldNext = false;
        request.Post(World.Scenes, prepared.Definition, won =>
        {
            ++outcomes;
            Outcome?.Invoke(won);
            CheckExit();
        });
        lock (history) history.Add(request);
        return request;
    }

    internal ulong AddHangar() => Post("Hangar", true, World.Scenes.MainGeneration).Id;

    internal bool Complete(ulong id)
    {
        // A worker may deliver after cancellation or even after Dispose.
        Transition? request;
        lock (history) request = history.Find(r => r.Id == id);
        return request?.Complete() == true;
    }

    internal void Cancel(ulong id)
    {
        if (!disposed) history.Find(r => r.Id == id)?.Cancel();
    }

    private void TrimHistory()
    {
        // Many cancelled providers can finish together, without another Post.
        // Never evict the newest receipt or a provider that still owes a release.
        int extra = history.Count - 32;
        if (extra <= 0) return;
        var newest = history[^1];
        lock (history)
        {
            history.RemoveAll(request =>
            {
                if (extra == 0 || request == newest || !request.CanForget) return false;
                request.ReleaseHandle();
                --extra;
                return true;
            });
        }
    }

    private void Settle()
    {
        foreach (var request in history)
        {
            if (request.Settled || !request.Completion.IsCompleted) continue;
            request.AppliedFrame = frameNumber;
            _ = request.Completion.Exception;
            if (request.Additive || request.Committed == null) continue;
            if (request.Committed != Main)
                throw new InvalidOperationException("The main scene changed before its handoff.");
            navigation.Reset();
            Battle = request.Flight;
            Hangar = Battle == null ? Resolve(Main) : null;
            previewTime = 0;
            image = null;
            pulse = 0;
        }
        TrimHistory();
    }

    private bool Returning => Battle is { Ready: false } or { State: Screen.Won or Screen.Lost };

    private void Advance(ref GameFrame frame)
    {
        intent = null;
        issued = null;
        bool home = Battle == null;
        UiButton button = new(home ? 1u : 2u, new(360, 454, 240, 72));
        navigation.Update(ref frame, home || Returning ? [button] : []);
        if (navigation.Clicked(button.Id)) intent = home ? "Flight" : "Hangar";

        float dt = (float)(frame.ElapsedNs * 1e-9);
        if (Battle != null)
        {
            dt = Math.Min(0.15f, dt);
            if (intent == null && !Battle.ReadControls(ref frame, dt)) return;
            if (intent != null) dt = 0;
        }
        else
        {
            // Hold the ships at the end of the half-second measuring run.
            // Continue polling navigation even with a zero displacement.
            dt = Math.Min(0.5f - previewTime, dt);
            previewTime += dt;
        }
        ++Advances;
        beforeGeneration = World.Scenes.MainGeneration;
        World.Advance(dt);
    }

    public void Dispose()
    {
        if (disposed) return;
        disposed = true;
        try { World.Dispose(); }
        finally
        {
            foreach (var request in history) request.ReleaseHandle();
            Overlay = null;
            Outcome = null;
        }
    }
}
