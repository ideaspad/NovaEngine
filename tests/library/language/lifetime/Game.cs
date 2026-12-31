using System;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using Nova.Language;

namespace Nova.Sample;

public static unsafe class Game
{
    private const uint Stale = (uint)NovaLangStatus.Stale;
    private const uint Reentrant = (uint)NovaLangStatus.Reentrant;
    private const uint Sentinel = 0xa5a5a5a5;
    private const ulong OldValue = 0xabcdef0100000001;

    // The host runs one application at a time on its owner thread. The only
    // persistent strong reference to an active Owner is this explicit handle.
    private static nint image;
    private static GCHandle root;
    private static WeakReference? weakOwner, weakDelegate;
    private static bool ownerBefore, delegateBefore;
    private static int bindings, stopped, observed, errors;
    private static Session original;
    private static NovaLangRequest cancelled;
    private static ulong lastRegistration;
    private static uint lastGeneration;

    private sealed class Owner
    {
        public readonly int Slot;
        public readonly Session Session;
        public readonly Action<ulong> Callback;
        public NovaLangRequest Request;
        public int Roots, Freed, Posted, Delivered, Settled, Cancelled, OldBusiness, Frames;
        public int Cancel = -1, StaleSession = -1;
        public uint Reenter, SettleRepost;
        public ulong Payload => OldValue + (ulong)(Slot - 1);

        public Owner(int slot, NovaLangScope scope)
        {
            Slot = slot;
            Session = new Session(image, scope);
            Callback = Consume;
        }

        public bool Owns(NovaLangScope* scope) =>
            scope != null && scope->id == Session.Scope.id && scope->generation == Session.Scope.generation &&
            scope->registration == Session.Scope.registration;

        public bool Owns(NovaLangRequest* request) =>
            request != null && request->id == Request.id && request->generation == Request.generation &&
            request->registration == Request.registration && request->serial == Request.serial && request->serial != 0;

        private void Consume(ulong value)
        {
            if (value == OldValue) ++OldBusiness;
            Check(Slot != 1 && Delivered == 0 && value == Payload, "unexpected business callback");
            ++Delivered;
        }
    }

    private static Owner? Current => root.IsAllocated ? (Owner?)root.Target : null;

    private static void Check(bool condition, string context)
    {
        if (!condition) throw new InvalidOperationException(context);
    }

    private static void Log(string message)
    {
        Console.WriteLine(message);
        Console.Out.Flush();
    }

    private static uint Failure(string phase, Exception error)
    {
        ++errors;
        try
        {
            var scope = Current?.Session.Scope ?? default;
            Log($"GERROR phase={phase} id={scope.id} generation={scope.generation} registration={scope.registration}" +
                $" build={Native.BuildId} type={error.GetType().Name} context={error.Message.ReplaceLineEndings(" ")}");
        }
        catch (Exception) { /* Never propagate a diagnostic failure through a native callback. */ }
        return (uint)NovaLangStatus.Failed;
    }

    // No owner, callback or GCHandle.Target local may be on this stack while
    // checking liveness. The second check takes place on a later host call.
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static (bool Owner, bool Delegate) Collect()
    {
        GC.Collect();
        GC.WaitForPendingFinalizers();
        GC.Collect();
        return (weakOwner!.IsAlive, weakDelegate!.IsAlive);
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void ObserveRelease()
    {
        Check(stopped == observed + 1 && !root.IsAllocated, "release order");
        var after = Collect();
        Log($"GGC slot={stopped} ownerBefore={(ownerBefore ? 1 : 0)} delegateBefore={(delegateBefore ? 1 : 0)}" +
            $" ownerAlive={(after.Owner ? 1 : 0)} delegateAlive={(after.Delegate ? 1 : 0)}");
        Check(ownerBefore && delegateBefore && !after.Owner && !after.Delegate, "retained callback or owner");
        weakOwner = weakDelegate = null;
        ++observed;
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint Enter(nint bind, NovaLangGame* output)
    {
        if (output == null) return (uint)NovaLangStatus.Invalid;
        *output = default;
        try
        {
            uint status = Native.Bind(bind, out nint api, out uint word);
            if (status != 0)
            {
                Log($"GERROR phase=bind status={status} badWord={word}");
                return status;
            }
            Check(!root.IsAllocated && (image == 0 || image == api), "image changed or active");
            if (bindings == 0)
                Log($"GVM version={Environment.Version} arch={RuntimeInformation.ProcessArchitecture} build={Native.BuildId}");
            else if (bindings == 2)
            {
                // The intervening missing-method lookup never invokes Enter.
                Check(stopped == 4 && errors == 0, "incomplete sessions");
                ObserveRelease();
            }
            else Check(bindings == 1 && stopped == 0, "unexpected load");
            image = api;
            ++bindings;
            *output = new NovaLangGame
            {
                version = Native.Version, bytes = (uint)sizeof(NovaLangGame), api = (NovaLangApi*)api,
                start = &Start, frame = &Frame, stop = &Stop, deliver = &Deliver, settle = &Settle
            };
            return 0;
        }
        catch (Exception error) { return Failure("enter", error); }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Start(NovaLangScope* scope)
    {
        try
        {
            Check(scope != null && scope->id != 0 && scope->generation != 0 && scope->frameId == 0 &&
                  scope->registration != 0 && scope->registration != lastRegistration, "session identity");
            Check(bindings == 2 && stopped < 4 && !root.IsAllocated && errors == 0, "start order");
            Check((scope->generation == lastGeneration) == (stopped == 1), "generation transition");
            if (stopped > 0) ObserveRelease();
            var owner = new Owner(stopped + 1, *scope);
            weakOwner = new WeakReference(owner);
            weakDelegate = new WeakReference(owner.Callback);
            root = GCHandle.Alloc(owner, GCHandleType.Normal);
            ++owner.Roots;
            lastRegistration = scope->registration;
            lastGeneration = scope->generation;
            var session = owner.Session;
            Check(session.BeginRequest(ref owner.Request) == 0, "begin");
            var ticket = owner.Request;
            Check(ticket.id == scope->id && ticket.generation == scope->generation &&
                  ticket.registration == scope->registration && ticket.serial != 0, "request identity");
            if (owner.Slot == 1)
            {
                original = session;
                cancelled = ticket;
            }
            else ProbeLate(owner);
            Check(session.PostCompletion(ticket, owner.Payload) == 0, "post");
            ++owner.Posted;
            Check(owner.Delivered == 0 && owner.Settled == 0, "inline delivery");
            if (owner.Slot == 1)
            {
                owner.Cancel = (int)session.CancelRequest(ticket);
                Check(owner.Cancel == 0 && owner.Settled == 1 && owner.Cancelled == 1 &&
                      owner.Delivered == 0 && errors == 0, "synchronous cancellation");
            }
            return 0;
        }
        catch (Exception error) { return Failure("start", error); }
    }

    private static void ProbeLate(Owner owner)
    {
        var scope = owner.Session.Scope;
        Check(original.Scope.id == scope.id && original.Scope.registration != scope.registration &&
              (original.Scope.generation == scope.generation) == (owner.Slot == 2), "reused runtime slot");
        Check((owner.Request.serial != cancelled.serial) == (owner.Slot == 2), "request serial reuse");
        // Session.Owns must succeed so both old posts actually reach native
        // validation while a new request is live and still unposted.
        uint first = original.PostCompletion(cancelled, OldValue);
        uint second = original.PostCompletion(cancelled, OldValue);
        Span<uint> untouched = stackalloc uint[] { Sentinel, Sentinel };
        var stale = original.Batch([7u, 2u], untouched);
        owner.StaleSession = (int)stale.status;
        Log($"GLATE slot={owner.Slot} source=1 post1={first} post2={second} oldBusiness={owner.OldBusiness}");
        Check(first == Stale && second == Stale && stale.status == Stale && stale.requiredBytes == 0 &&
              stale.writtenCount == 0 && !untouched.ContainsAnyExcept(Sentinel), "late submission");
        // Separate from the two unmodified late arrivals. In slot 2 this
        // differs from the active ticket in registration alone.
        var mixed = cancelled;
        mixed.serial = owner.Request.serial;
        uint mixedPost = original.PostCompletion(mixed, OldValue);
        Log($"GKEY slot={owner.Slot} oldSerial={cancelled.serial} currentSerial={mixed.serial} mixedPost={mixedPost}");
        Check(mixedPost == Stale, "old registration with current serial");
        Check(owner.OldBusiness == 0 && owner.Delivered == 0 && owner.Settled == 0 && errors == 0, "late callback");
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Deliver(NovaLangRequest* request, ulong value)
    {
        try
        {
            // Force collection before obtaining a strong reference from the
            // handle or dispatching any managed business callback.
            var before = Collect();
            Check(before.Owner && before.Delegate, "lost callback before delivery");
            var owner = Current ?? throw new InvalidOperationException("unrooted delivery");
            Check(owner.Owns(request) && owner.Posted == 1 && owner.Settled == 0 && owner.Frames == 0, "delivery order");
            uint cancel = owner.Session.CancelRequest(*request);
            uint post = owner.Session.PostCompletion(*request, value);
            Log($"GDELIVER slot={owner.Slot} cancel={cancel} repost={post}" +
                $" ownerBefore={(before.Owner ? 1 : 0)} delegateBefore={(before.Delegate ? 1 : 0)}");
            Check(cancel == Stale && post == Stale && owner.Settled == 0, "in-flight request replay");
            owner.Callback(value);
            if (owner.Slot == 4)
            {
                uint stop = owner.Session.RequestStop();
                NovaLangRequest next = default;
                uint begin = owner.Session.BeginRequest(ref next);
                Log($"GSTOP slot={owner.Slot} request={stop} begin={begin} serial={next.serial}");
                Check(stop == 0 && begin == (uint)NovaLangStatus.Cancelled && next.id == 0 &&
                      next.generation == 0 && next.registration == 0 && next.serial == 0 &&
                      owner.Settled == 0 && owner.Delivered == 1, "stop during delivery");
            }
            return 0;
        }
        catch (Exception error) { return Failure("deliver", error); }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static void Settle(NovaLangRequest* request, uint status)
    {
        try
        {
            var owner = Current ?? throw new InvalidOperationException("unrooted settlement");
            Check(owner.Owns(request) && owner.Posted == 1 && owner.Settled == 0 && owner.Frames == 0, "settle order");
            ++owner.Settled;
            if (status == (uint)NovaLangStatus.Cancelled) ++owner.Cancelled;
            Check(owner.Slot == 1 ? owner.Cancelled == 1 && owner.Delivered == 0 :
                  status == 0 && owner.Delivered == 1, "settle status");
            owner.Reenter = owner.Session.CancelRequest(*request);
            owner.SettleRepost = owner.Session.PostCompletion(*request, owner.Payload);
            Check(owner.Reenter == Reentrant && owner.SettleRepost == Stale && owner.Settled == 1, "settle reentry");
        }
        catch (Exception error) { Failure("settle", error); }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Frame(NovaLangScope* scope, ulong monotonicNs, ulong elapsedNs)
    {
        try
        {
            var owner = Current ?? throw new InvalidOperationException("unrooted frame");
            Check(owner.Owns(scope) && scope->frameId != 0 && monotonicNs >= elapsedNs, "frame identity");
            Check(owner.Slot is 2 or 3 && owner.Frames == 0 && owner.Settled == 1 && owner.Delivered == 1 &&
                  owner.OldBusiness == 0 && errors == 0, "frame order");
            ++owner.Frames;
            var frame = new Session(image, *scope);
            if (owner.Slot == 2) CheckRecovery(frame);
            else Measure(frame);
            return 0;
        }
        catch (Exception error) { return Failure("frame", error); }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Stop(NovaLangScope* scope)
    {
        try
        {
            Check(root.IsAllocated, "duplicate stop");
            (ownerBefore, delegateBefore) = Collect();
            var owner = Current ?? throw new InvalidOperationException("unrooted stop");
            Check(owner.Owns(scope) && scope->frameId == 0, "stop identity");
            root.Free();
            ++owner.Freed;
            ++stopped;
            Log($"GSESSION slot={owner.Slot} id={scope->id} generation={scope->generation} registration={scope->registration}" +
                $" serial={owner.Request.serial} posted={owner.Posted} cancel={owner.Cancel} delivered={owner.Delivered}" +
                $" settled={owner.Settled} cancelled={owner.Cancelled} reenter={owner.Reenter} roots={owner.Roots}" +
                $" freed={owner.Freed} oldBusiness={owner.OldBusiness} frames={owner.Frames} errors={errors}" +
                $" staleSession={owner.StaleSession} settleRepost={owner.SettleRepost}");
            int deliveries = owner.Slot == 1 ? 0 : 1;
            int frames = owner.Slot is 2 or 3 ? 1 : 0;
            Check(ownerBefore && delegateBefore && !root.IsAllocated && owner.Freed == owner.Roots &&
                  owner.Posted == 1 && owner.Settled == 1 && owner.Cancelled == 1 - deliveries &&
                  owner.Delivered == deliveries && owner.Frames == frames && owner.OldBusiness == 0 &&
                  owner.Reenter == Reentrant && owner.SettleRepost == Stale && errors == 0, "stop counts");
            return 0;
        }
        catch (Exception error) { return Failure("stop", error); }
    }

    private static void CheckRecovery(Session frame)
    {
        Span<uint> pairs = stackalloc uint[] { 7, 2, 9, 3 };
        Span<uint> output = stackalloc uint[6];
        output.Fill(Sentinel);
        var stale = frame.Batch(pairs, output[1..3]);
        Check(stale.status == Stale && stale.requiredBytes == 0 && stale.writtenCount == 0 &&
              !output.ContainsAnyExcept(Sentinel), "stale tail");
        pairs[3] = 4;
        var shortBuffer = frame.Batch(pairs, output[1..3]);
        Check(shortBuffer.status == (uint)NovaLangStatus.Capacity && shortBuffer.requiredBytes == 16 &&
              shortBuffer.writtenCount == 0 && !output.ContainsAnyExcept(Sentinel), "short output");
        var retry = frame.Batch(pairs, output[1..5]);
        ReadOnlySpan<uint> expected = [7u, 2u, 9u, 4u];
        bool intact = output[0] == Sentinel && output[^1] == Sentinel;
        Check(retry.status == 0 && retry.writtenCount == 2 && retry.requiredBytes == 16 && intact &&
              pairs.SequenceEqual(expected) && output[1..5].SequenceEqual(expected), "repaired batch");
        Log($"V04 stale={stale.status} capacity={shortBuffer.status} required={shortBuffer.requiredBytes}" +
            $" written={retry.writtenCount} bytes={retry.requiredBytes} guard={(intact ? 1 : 0)}");
    }

    private const int Warmup = 2000;
    private const int SampleCount = 10000;
    private enum Mode { Clock, Scalar, Batch }

    private struct Sample
    {
        public long Ticks;
        public int Calls, VerifiedBytes;
        public uint Required, Written;

        public void Add(NovaLangResult result, uint expected)
        {
            ++Calls;
            if (result.status != 0 || result.writtenCount != expected || result.requiredBytes != expected * 8)
                throw new InvalidOperationException($"call={Calls} status={result.status} written={result.writtenCount}" +
                                                    $" required={result.requiredBytes} expected={expected}");
            Required += result.requiredBytes;
            Written += result.writtenCount;
        }
    }

    private sealed class Group
    {
        private readonly Mode mode;
        private readonly int pairs;
        private readonly uint[] input, output, expected;
        private readonly Sample[] samples = new Sample[SampleCount];
        private long allocated;
        private int gc0, gc1, gc2;

        public Group(Mode mode, int pairs)
        {
            this.mode = mode;
            this.pairs = pairs;
            // Independent reference with eight guard bytes at each end. Never
            // pass the reference to the borrowed native code.
            expected = new uint[pairs * 2 + 4];
            expected.AsSpan().Fill(Sentinel);
            for (int i = 0; i < pairs; ++i)
            {
                expected[2 + 2 * i] = (i % 2 == 0) ? 7u : 9u;
                expected[3 + 2 * i] = (i % 2 == 0) ? 2u : 4u;
            }
            input = (uint[])expected.Clone();
            output = new uint[expected.Length];
        }

        private Sample Once(Session frame)
        {
            Sample result = default;
            if (mode == Mode.Clock)
            {
                long start = Stopwatch.GetTimestamp();
                result.Ticks = Stopwatch.GetTimestamp() - start;
                return result;
            }

            output.AsSpan().Fill(Sentinel);
            ReadOnlySpan<uint> source = input.AsSpan(2, 2 * pairs);
            Span<uint> destination = output.AsSpan(2, 2 * pairs);
            long before = Stopwatch.GetTimestamp();
            if (mode == Mode.Scalar && pairs > 0)
            {
                for (int offset = 0; offset < source.Length; offset += 2)
                    result.Add(frame.Batch(source.Slice(offset, 2), destination.Slice(offset, 2)), 1);
            }
            else
            {
                // Each zero-length group still crosses the native boundary.
                result.Add(frame.Batch(source, destination), (uint)pairs);
            }
            result.Ticks = Stopwatch.GetTimestamp() - before;

            var reference = MemoryMarshal.AsBytes(expected.AsSpan());
            var actual = MemoryMarshal.AsBytes(output.AsSpan());
            Check(reference.SequenceEqual(MemoryMarshal.AsBytes(input.AsSpan())), "input changed");
            Check(actual.SequenceEqual(reference), "output or guard changed");
            result.VerifiedBytes = actual[8..^8].Length;
            Check(result.Calls == (mode == Mode.Scalar ? Math.Max(pairs, 1) : 1) &&
                  result.Written == pairs && result.Required == result.VerifiedBytes, "sample totals");
            return result;
        }

        public void Run(Session frame)
        {
            for (int i = 0; i < Warmup; ++i) Once(frame);
            int start0 = GC.CollectionCount(0), start1 = GC.CollectionCount(1), start2 = GC.CollectionCount(2);
            long startBytes = GC.GetAllocatedBytesForCurrentThread();
            for (int i = 0; i < samples.Length; ++i) samples[i] = Once(frame);
            allocated = GC.GetAllocatedBytesForCurrentThread() - startBytes;
            gc0 = GC.CollectionCount(0) - start0;
            gc1 = GC.CollectionCount(1) - start1;
            gc2 = GC.CollectionCount(2) - start2;
        }

        public void Write(StreamWriter rows, StreamWriter totals)
        {
            string label = mode.ToString().ToLowerInvariant();
            long calls = 0, records = 0, payload = 0;
            for (int i = 0; i < samples.Length; ++i)
            {
                ref readonly var sample = ref samples[i];
                Check(sample.Ticks >= 0, "negative elapsed time");
                calls += sample.Calls;
                records += sample.Written;
                payload += sample.VerifiedBytes;
                rows.WriteLine(FormattableString.Invariant(
                    $"{label},{pairs},{i},{sample.Ticks},{sample.Calls},{sample.Required},{sample.Written},{sample.VerifiedBytes}"));
            }
            // All measured inputs use the valid, packed Session.Batch path. Each
            // recorded call dispatches exactly once through NovaLangApi.batch.
            long crossings = calls;
            totals.WriteLine(FormattableString.Invariant(
                $"{label},{pairs},{Stopwatch.Frequency},{Warmup},{samples.Length},{calls},{crossings},{records},{payload},{allocated},{gc0},{gc1},{gc2}"));
        }
    }

    private static StreamWriter CreateCsv(string directory, string name) =>
        new(File.Open(Path.Combine(directory, name), FileMode.CreateNew, FileAccess.Write, FileShare.None),
            new UTF8Encoding(false));

    private static void Measure(Session frame)
    {
        string? directory = Environment.GetEnvironmentVariable("NOVA_LIFETIME_DIR");
        if (directory == null || !Path.IsPathFullyQualified(directory) || !Directory.Exists(directory))
            throw new InvalidOperationException("cost directory");
        Check(int.TryParse(Environment.GetEnvironmentVariable("NOVA_LIFETIME_ROUND"), NumberStyles.None,
                           CultureInfo.InvariantCulture, out int round) && round is >= 1 and <= 3, "round");
        var groups = new Group[9];
        groups[0] = new Group(Mode.Clock, 0);
        int index = 1;
        foreach (int pairs in new[] { 0, 1, 2, 256 })
        {
            groups[index++] = new Group(round % 2 == 1 ? Mode.Scalar : Mode.Batch, pairs);
            groups[index++] = new Group(round % 2 == 1 ? Mode.Batch : Mode.Scalar, pairs);
        }
        foreach (var group in groups) group.Run(frame);

        // Serialization has its own lifetime, after every allocation snapshot.
        using var rows = CreateCsv(directory, "samples.csv");
        using var totals = CreateCsv(directory, "groups.csv");
        rows.WriteLine("mode,pairs,index,ticks,calls,required,written,verifiedBytes");
        totals.WriteLine("mode,pairs,frequency,warmup,samples,calls,crossings,records,payloadBytes,allocatedBytes,gc0,gc1,gc2");
        foreach (var group in groups) group.Write(rows, totals);
    }
}
