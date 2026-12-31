#nullable enable

using System;
using System.Threading;
using Nova.Assets;
using Nova.Gameplay;

internal sealed class Shop : IDisposable
{
    // World and request numbers are local to this game process. Scene and
    // object IDs stay scoped to their World; component IDs to their node.
    private static long nextWorld, nextRequest;
    private readonly ulong worldId = checked((ulong)Interlocked.Increment(ref nextWorld));

    public World World { get; } = new();
    public Scene Scene { get; }
    public Card Left { get; }
    public Card Right { get; }
    public int Requests { get; private set; }
    public int Grants { get; private set; }
    public int Bursts { get; private set; }

    public Shop(AssetGraph graph, FieldCatalog catalog, Action verify)
    {
        try { (Scene, Left, Right) = Cards.Load(World, graph, catalog, verify); }
        catch
        {
            World.Dispose();
            throw;
        }
#if !NOVA_PACK_ONLY
        current = graph;
#endif
    }

    private void CheckLive()
    {
        ObjectDisposedException.ThrowIf(!Scene.IsLoaded, this);
        if (!Left.IsAlive || !Right.IsAlive)
            throw new InvalidOperationException("The selected shop no longer has two cards.");
    }

#if !NOVA_PACK_ONLY
    private AssetGraph current;
    private Candidate? pending;
    private bool preparing;

    internal sealed record Candidate(CardView Left, CardView Right, AssetGraph Graph, Action Verify);

    public Candidate Prepare(AssetGraph graph, FieldCatalog catalog, Action verify)
    {
        CheckLive();
        if (preparing) throw new InvalidOperationException("Recursive reload.");
        pending = null;
        preparing = true;
        try
        {
            using var staging = new World();
            var loaded = Cards.Load(staging, graph, catalog, verify);
            Cards.CheckEdit(current, graph);
            CheckLive();
            // The new view's runtime ID belongs to the continuing game, never
            // to the temporary World used for validation.
            var next = loaded.Right.View with { Instance = Right.GameObject.Id };
            return pending = new Candidate(Left.View, next, graph, verify);
        }
        finally { preparing = false; }
    }

    public void Publish(Candidate candidate)
    {
        CheckLive();
        if (preparing || pending == null || !ReferenceEquals(candidate, pending))
            throw new AssetFault("stale_request", current.Identities.Paths[Cards.SceneRoot]);
        pending = null;
        preparing = true;
        try
        {
            candidate.Verify();
            CheckLive();
            Right.View = candidate.Right;
            current = candidate.Graph;
        }
        finally { preparing = false; }
    }
#endif

    private Card Select(uint id)
    {
        CheckLive();
        if (id == Left.View.Id) return Left;
        if (id == Right.View.Id) return Right;
        throw new ArgumentOutOfRangeException(nameof(id));
    }

    public void SetEnabled(uint id, bool enabled) => Select(id).Enabled = enabled;

    public ulong Request(uint id)
    {
        var card = Select(id);
        if (!card.Available) return 0;
        card.RequestId = checked((ulong)Interlocked.Increment(ref nextRequest));
        Requests++;
        return card.RequestId;
    }

    // Only the first successful reply emits a burst intent. Drawing, repeating
    // the reply and capturing a second view do not run the grant operation.
    public bool Resolve(ulong request, bool accepted)
    {
        CheckLive();
        if (request == 0) return false;
        Card? card = Left.RequestId == request ? Left : Right.RequestId == request ? Right : null;
        if (card == null) return false;
        card.RequestId = 0;
        if (!accepted) return false;
        card.Claimed = true;
        Grants++;
        Bursts++;
        return true;
    }

    public void Reset()
    {
        CheckLive();
        Left.RequestId = Right.RequestId = 0;
        Left.Claimed = Right.Claimed = false;
        Left.Enabled = Right.Enabled = true;
        Requests = Grants = Bursts = 0;
    }

    public object Snapshot()
    {
        CheckLive();
        return new
        {
            world = worldId, scene = Scene.InstanceId, left = Left.Snapshot(), right = Right.Snapshot(),
            requests = Requests, grants = Grants, bursts = Bursts
        };
    }

    public void Dispose() => World.Dispose();
}
