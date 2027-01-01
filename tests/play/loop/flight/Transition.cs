#nullable enable
using System;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Nova.Gameplay;

namespace Live;

internal sealed class Transition(string target, string fault, bool hold, bool additive,
                                 ulong frame, Scene before, ulong generation)
{
    private readonly CancellationTokenSource stop = new();
    private readonly TaskCompletionSource<SceneDefinition>? deferred = hold ? new() : null;
    private int releases;
    private SceneDefinition? candidate;
    private SceneLoadRequest receipt = null!;
    internal readonly string Target = target, Fault = fault;
    internal readonly bool Additive = additive;
    internal readonly ulong Frame = frame;
    internal int Providers, Followers, FollowersAtStart, Builds, Verifications, Activations, Destroyed;
    internal int ProviderThread;
    internal ulong AppliedFrame;
    internal Mission? Flight;
    internal ulong Id => receipt.Id;
    internal Task<Scene> Completion => receipt.Completion;
    internal Scene? Committed => receipt.CommittedScene;
    internal bool Settled => AppliedFrame != 0;
    internal int Releases => Volatile.Read(ref releases);
    internal bool CanForget => Settled && (Releases > 0 || candidate == null);
    internal string Status => Completion.IsCanceled ? "cancelled"
        : Completion.IsFaulted ? (Committed == null ? "rejected" : "activation_failed")
        : Completion.IsCompletedSuccessfully ? "committed" : "pending";

    internal void Post(SceneManager scenes, SceneDefinition hangar, Action<bool> finished)
    {
        SceneDefinition FlightDefinition() => new("starfall:flight", builder =>
        {
            ++Builds;
            Flight = builder.Create("Flight").AddComponent<Mission>();
            Flight.Load = this;
            Flight.Finished = finished;
        }, () =>
        {
            ++Verifications;
            if (Fault == "verify") throw new InvalidDataException("Flight.Verify");
        });

        Task<SceneDefinition> Provide(CancellationToken token)
        {
            ++Providers;
            ProviderThread = Environment.CurrentManagedThreadId;
            FollowersAtStart = Followers;
            token.ThrowIfCancellationRequested();
            if (Fault == "missing") throw new FileNotFoundException("Missing definition", Target);
            candidate = Target == "Flight" ? FlightDefinition() : hangar;
            // The held provider can deliver late, even after its caller is gone.
            return deferred?.Task ?? Task.FromResult(candidate);
        }

        receipt = scenes.RequestLoadScene(Provide,
            Additive ? LoadSceneMode.Additive : LoadSceneMode.Single, stop.Token,
            _ => Interlocked.Increment(ref releases));
    }

    internal bool Complete() => candidate != null && deferred?.TrySetResult(candidate) == true;
    internal void Cancel() => stop.Cancel();
    internal void ReleaseHandle() => stop.Dispose();

    internal object Report() => new
    {
        id = Id, target = Target, additive = Additive, queued = Frame, settled = AppliedFrame,
        before = before.InstanceId, generation, committed = Committed?.InstanceId,
        status = Status, fault = Fault, causes = Completion.Exception?.Flatten().InnerExceptions
            .Select(error => error.GetType().Name).ToArray(),
        held = hold, providers = Providers, followers = Followers, followersAtStart = FollowersAtStart,
        providerThread = ProviderThread, builds = Builds, verifications = Verifications,
        activations = Activations, destroyed = Destroyed, releases = Releases
    };
}
