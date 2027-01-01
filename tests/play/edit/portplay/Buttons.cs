using System;
using System.Collections.Frozen;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using Nova.Authoring;
using Nova.Gameplay;
using Starport;

namespace Desktop;

internal sealed record Button(int State, float Width, string Placement, string Layer, string File, string Path);

// Take a value snapshot of the generated components. No scene indices or placement
// IDs decide which button to display. Duplicate roles must be resolved at source.
internal sealed record Buttons(string Revision, FrozenDictionary<int, Button> Entries)
{
    internal static string FactoryBuildId()
    {
        using var factory = File.OpenRead(Path.Combine(AppContext.BaseDirectory, "Game.Factory.dll"));
        return Convert.ToHexStringLower(SHA256.HashData(factory));
    }

    public static Buttons Read(string directory, string? pin, string? buildId)
    {
        using var world = new World();
        var scene = ProjectScene.Load(world, directory, "starport:port", pin, buildId);
        world.Advance(0);
        world.EndFrame();
        var entries = new Dictionary<int, Button>();
        foreach (var binding in scene.Bindings.Where(b => b.Source.Current.StableId == "1"))
        {
            var control = binding.Object.GetRequiredComponent<LaunchButton>();
            var field = binding.Source.Current;
            if (!control.IsAlive || binding.Object.Scene != world.Scenes.Main ||
                binding.Object.Source != binding.Source.Source || binding.Source.IsMasked ||
                field.TypeGuid != "f222000000000001" || !Equals(control.Width, field.Runtime) ||
                control.State is not (LaunchButton.Shared or LaunchButton.ChineseGround or LaunchButton.Independent))
                throw new InvalidOperationException("Unexpected or masked LaunchButton binding");
            entries.Add(control.State, new(control.State, control.Width, binding.Source.Source.Placements,
                                          field.Layer, field.File, field.Path));
        }
        if (!entries.ContainsKey(LaunchButton.Shared) || !entries.ContainsKey(LaunchButton.Independent))
            throw new InvalidOperationException("Incomplete LaunchButton bindings");
        return new(scene.Revision, entries.ToFrozenDictionary());
    }

    public Button Resolve(bool independent, bool groundedChinese) =>
        independent ? Entries[LaunchButton.Independent] :
        groundedChinese && Entries.TryGetValue(LaunchButton.ChineseGround, out var local) ?
        local : Entries[LaunchButton.Shared];
}

// Companion of the staged copy of games/Starport/Scripts/Game.cs. Route against
// the last accepted drawing. Produce the next drawing AFTER gameplay has stepped.
internal sealed partial class Port
{
    private Buttons? pending;
    private Button? presented;
    internal bool Independent { get; init; }
    internal Button Drawn { get; private set; } = null!;

    internal void Stage(Buttons candidate) => pending = candidate;

    private UiRect Right(UiRect left, float w, float scale, bool draw = false)
    {
        var next = pending!.Resolve(Independent, chinese && !launched && height == 0);
        if (draw) Drawn = next;
        float width = ((draw ? next : presented) ?? next).Width * scale;
        return left with { X = w * .75f - width * .5f, Width = width };
    }

    internal void Accept(bool rebind)
    {
        if (rebind || presented?.Placement != Drawn.Placement) ui.CancelCaptures();
        presented = Drawn;
    }

    internal uint Click(bool edge) => edge ? ui.ClickedButton(0) : 0;
    internal bool Consumed(bool edge) => edge && ui.Consumed(0);
    internal uint Holding => ui.Held(1) ? 1u : ui.Held(2) ? 2u : 0u;
}
