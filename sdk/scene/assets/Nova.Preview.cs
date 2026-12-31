#nullable enable
#if !NOVA_PACK_ONLY

using System;
using Nova.Assets;

namespace Nova.Gameplay;

/// <summary>A single-use request tied to one preview, its source snapshot and its original main scene.</summary>
public sealed class PreviewCandidate
{
    internal SceneDefinition Definition { get; }
    internal Action Verify { get; }
    internal ulong Generation { get; }
    public string Revision { get; }
    public ulong Sequence { get; }
    public Scene? Original { get; }

    internal PreviewCandidate(SceneDefinition definition, Action verify, string revision,
                              ulong sequence, Scene? original, ulong generation)
    {
        Definition = definition;
        Verify = verify;
        Revision = revision;
        Sequence = sequence;
        Original = original;
        Generation = generation;
    }
}

/// <summary>Construct and use on the preview world's owner thread. Publishing changes the definition
/// for future loads. Only an explicit rebuild replaces this world's selected main scene.</summary>
public sealed class ScenePreview
{
    private sealed record Selection(SceneDefinition Definition, string Revision, Scene? Target,
                                    ulong Generation, string? Applied);

    private readonly World world;
    private readonly string guid;
    private readonly Action<SceneNode> configure;
    private readonly Action<SceneNode> bind;
    private ulong sequence;
    private PreviewCandidate? latest;
    private Selection? published;
    private Selection? replacing;
    private bool verifying;

    public ScenePreview(World world, string guid, Action<SceneNode> configure, Action<SceneNode> bind)
    {
        this.world = world ?? throw new ArgumentNullException(nameof(world));
        ArgumentException.ThrowIfNullOrWhiteSpace(guid);
        this.guid = guid;
        this.configure = configure ?? throw new ArgumentNullException(nameof(configure));
        this.bind = bind ?? throw new ArgumentNullException(nameof(bind));
        CheckAccess();
        SelectTarget();
    }

    // Main becomes visible before activation callbacks run. Those callbacks and callers
    // observing a post-publication exception must both see the committed definition.
    private bool Installed => replacing != null && world.Scenes.Main is { IsLoaded: true } main &&
                              main != replacing.Target;
    private Selection? Visible => Installed ? replacing : published;
    public SceneDefinition? Definition => Visible?.Definition;
    public string? Revision => Visible?.Revision;
    public Scene? Instance => world.Scenes.Main is { IsLoaded: true } main &&
                             (Installed || published is { Applied: not null } prior && prior.Target == main)
                             ? main : null;
    public string? AppliedRevision => Instance == null ? null : Visible?.Applied;

    private Scene? SelectTarget()
    {
        var main = world.Scenes.Main;
        if (main != null && main.Guid != guid)
            throw new InvalidOperationException("The selected main scene belongs to a different definition.");
        return main;
    }

    private ulong CheckAccess()
    {
        if (replacing != null || verifying)
            throw new InvalidOperationException("Cannot reenter a preview change.");
        return world.Scenes.MainGeneration;
    }

    private void CheckTarget(Scene? original, ulong generation)
    {
        if (world.Scenes.MainGeneration != generation || world.Scenes.Main != original)
            throw new InvalidOperationException("The selected main scene changed. Prepare a new request.");
    }

    /// <summary>Use the snapshot digest as revision and a verifier for that same snapshot.
    /// Each request supersedes the prior candidate, even if the source contents repeat.</summary>
    public PreviewCandidate Prepare(AssetGraph graph, string revision, Action verify)
    {
        var generation = CheckAccess();
        latest = null;
        ArgumentException.ThrowIfNullOrWhiteSpace(revision);
        ArgumentNullException.ThrowIfNull(verify);
        var original = SelectTarget();
        var definition = SceneAssets.Scene(graph, guid, configure, bind, verify);
        latest = new(definition, verify, revision, checked(++sequence), original, generation);
        return latest;
    }

    private void Consume(PreviewCandidate candidate)
    {
        CheckAccess();
        ArgumentNullException.ThrowIfNull(candidate);
        if (latest != candidate) throw new InvalidOperationException("Unknown or expired preview request.");
        latest = null;
        CheckTarget(candidate.Original, candidate.Generation);
    }

    /// <summary>Verify and publish the blueprint without creating objects or changing existing instances.</summary>
    public void Publish(PreviewCandidate candidate)
    {
        Consume(candidate);
        verifying = true;
        try
        {
            candidate.Verify();
            CheckTarget(candidate.Original, candidate.Generation);
            published = new(candidate.Definition, candidate.Revision, candidate.Original,
                            candidate.Generation, AppliedRevision);
        }
        finally { verifying = false; }
    }

    /// <summary>Replace this preview and publish the new blueprint in the same scene transaction.</summary>
    public Scene Rebuild(PreviewCandidate candidate)
    {
        Consume(candidate);
        return Install(candidate.Definition, candidate.Revision, candidate.Original);
    }

    /// <summary>Rebuild from the published blueprint. Its original source verifier runs before activation.</summary>
    public Scene Rebuild()
    {
        CheckAccess();
        var current = published ?? throw new InvalidOperationException("No preview definition has been published.");
        latest = null;
        CheckTarget(current.Target, current.Generation);
        return Install(current.Definition, current.Revision, current.Target);
    }

    private Scene Install(SceneDefinition definition, string revision, Scene? original)
    {
        replacing = new(definition, revision, original, 0, revision);
        try { return world.Scenes.LoadScene(definition); }
        finally
        {
            // Construction and verification failures leave Main untouched. An Awake/OnEnable
            // error occurs after publication and must not roll the blueprint back.
            if (Installed && world.Scenes.Main is Scene main)
                published = replacing with { Target = main, Generation = main.InstanceId };
            replacing = null;
        }
    }
}

#endif
