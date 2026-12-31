#if !NOVA_DEV_SESSION || NOVA_SHIPPING
#error Only include this adapter in a managed development host.
#endif
#nullable enable

using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json;
using Nova.Gameplay;

namespace Nova.Development;

internal sealed record ManagedQuery(string[] Fields, Func<Game2D, object?> Read);

// CPU-only host for projects that can update without native Session services.
// Compile alongside the matching installed SDK sources. No native registration,
// runtime token, hit or display receipt is manufactured by this adapter.
internal sealed class ManagedFrame
{
    private readonly Func<Game2D> create;
    private readonly Func<Game2D, object?>? observe;
    private readonly string[] fields;
    private readonly Dictionary<string, uint> keys;
    private readonly uint[] input = new uint[9 + 64 * 4];
    private readonly uint[] commands = new uint[GameFrame.HeaderWords + GameFrame.MaxSprites * GameFrame.SpriteWords];
    private Game2D game;

    internal string Project { get; }
    internal string Start { get; }
    internal ulong Number { get; private set; }
    internal ulong TimeNs { get; private set; }
    internal bool CanObserve => observe != null;
    internal const int MaxElapsedNs = 1_000_000_000;

    internal ManagedFrame(string project, string start, uint width, uint height,
                          IReadOnlyDictionary<string, uint> inputs, Func<Game2D> create,
                          ManagedQuery? query)
    {
        Project = project;
        Start = start;
        this.create = create;
        observe = query?.Read;
        fields = query?.Fields.ToArray() ?? [];
        keys = new(inputs, StringComparer.Ordinal);
        if (string.IsNullOrWhiteSpace(project) || string.IsNullOrWhiteSpace(start) ||
            keys.Count is 0 or > 64 || keys.Any(pair => string.IsNullOrWhiteSpace(pair.Key) || pair.Value >= 64) ||
            (query != null && (fields.Length is 0 or > 96 || fields.Any(string.IsNullOrWhiteSpace) ||
                               fields.Distinct(StringComparer.Ordinal).Count() != fields.Length)))
            throw new ArgumentException("Invalid project capabilities.");
        input[0] = 0x4e470002;
        input[1] = width;
        input[2] = height;
        if (!GameHost.ValidInput(input)) throw new ArgumentException("Incompatible managed frame.");
        game = create();
    }

    internal object Describe(bool control) => new
    {
        path = "managed-game-frame",
        commands = control ? new[] { "query", "reset", "step" } : new[] { "query" },
        starts = new[] { Start },
        inputs = keys.Keys.ToArray(),
        fields,
        maxElapsedNs = MaxElapsedNs,
        business = CanObserve,
        pointer = false,
        graphics = false
    };

    internal JsonElement? Observe()
    {
        if (observe?.Invoke(game) is not { } value) return null;
        JsonElement state = JsonSerializer.SerializeToElement(value);
        if (state.ValueKind != JsonValueKind.Object || state.EnumerateObject().Count() != fields.Length ||
            state.GetRawText().Length > 16384) return null;
        foreach (string name in fields)
            if (!state.TryGetProperty(name, out JsonElement item) || item.ValueKind == JsonValueKind.Null)
                return null;
        return state;
    }

    internal bool Supports(string key) => keys.ContainsKey(key);

    // Recreate the entire project, including its input and presentation state.
    internal void Reset()
    {
        game = create();
        Number = TimeNs = 0;
    }

    internal void Step(string key, int elapsedNs)
    {
        // A complete injected key pair in one opportunity, no held keys.
        input[4] = 2;
        input[9] = (uint)EdgeKind.Press | 512u;
        input[13] = (uint)EdgeKind.Release | 512u;
        input[10] = input[14] = keys[key];
        if (!GameHost.ValidInput(input)) throw new InvalidOperationException("Invalid frame.");
        commands[0] = input[0];
        commands[1] = commands[2] = 0;
        TimeNs = checked(TimeNs + (uint)elapsedNs);
        ++Number;
        var frame = new GameFrame(default, TimeNs, (uint)elapsedNs, input, commands);
        game.Update(ref frame);
    }
}
