#if !NOVA_DEV_WINDOW || NOVA_SHIPPING
#error This project is a development-only reward observation.
#endif
#nullable enable

using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text.Json;
using Nova.Gameplay;
using Nova.Language;

namespace Desktop;

public static unsafe class Game
{
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint Enter(nint bind, NovaLangGame* output) =>
        GameHost.Bind(bind, output, static () => new RewardBoard());
}

// The project maps the development host's service events to its own fixture.
// RewardCards handles idempotency, UI capture and the effect lifetime.
internal sealed class RewardBoard : Game2D
{
    private readonly RewardCards cards = new(Environment.GetEnvironmentVariable("NOVA_REWARD_DISABLED") != "1");

    public override void Update(ref GameFrame frame)
    {
        cards.Tap(ref frame);
        for (int index = 0; index < frame.EdgeCount; ++index)
        {
            Edge edge = frame.ReadEdge(index);
            if (!edge.Injected || edge.Kind != EdgeKind.Press) continue;
            if (edge.Code == 2) cards.Advance(.501f);
            if (edge.Code > 1) continue;
            string? pending = JsonSerializer.SerializeToElement(cards.State()).GetProperty("request").GetString();
            if (pending != null) cards.Receive(pending, edge.Code == 0,
                edge.Code == 0 ? null : "quota-exhausted");
        }
        cards.Draw(ref frame);
        var scope = frame.Session.Scope;
        Console.WriteLine("RF_GAME " + JsonSerializer.Serialize(new
        {
            scope.id, runtimeGeneration = scope.generation, frame = scope.frameId, state = cards.State()
        }));
    }
}
