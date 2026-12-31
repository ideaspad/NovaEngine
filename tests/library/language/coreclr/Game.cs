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
    private enum Mode { Normal, BadTable, ThrowStart, ThrowFrame }
    private const ulong Payload = 0xfedcba9876543210;
    private const uint Sentinel = 0xa5a5a5a5;

    // The sample host serializes callbacks for one active application. Only the
    // immutable image table survives Stop. No borrowed frame or request address does.
    private static nint image;
    private static Application? active;

    private sealed class Application(NovaLangScope scope)
    {
        public readonly NovaLangScope Owner = scope;
        public NovaLangHaloToken Halo;
        public NovaLangRequest Request;
        public bool Delivered, Settled, Cancelled, SettlementFailed, EnteredFrame;

        public bool Owns(NovaLangScope* other) =>
            other != null && other->id == Owner.id && other->generation == Owner.generation &&
            other->registration == Owner.registration;

        public bool Owns(NovaLangRequest* other) =>
            other != null && other->id == Owner.id && other->generation == Owner.generation &&
            other->registration == Owner.registration && other->serial != 0 && other->serial == Request.serial;
    }

    // A trimmed Web build need not preserve reflection metadata or source symbols.
    private static InvalidOperationException ErrorAt(string context, [CallerLineNumber] int line = 0)
    {
        var error = new InvalidOperationException(context);
        error.Data[typeof(Game)] = line;
        return error;
    }

    private static void Check(bool condition, string context, [CallerLineNumber] int line = 0)
    {
        if (!condition) throw ErrorAt(context, line);
    }

    private static uint Failure(string phase, Exception error, NovaLangScope scope = default)
    {
        try
        {
            int line = error.Data[typeof(Game)] is int known ? known :
                new StackTrace(error, true).GetFrame(0)?.GetFileLineNumber() ?? 0;
            Console.WriteLine($"GAME exception={phase} type={error.GetType().Name} context={error.Message.ReplaceLineEndings(" ")}" +
                              $" build={Native.BuildId} id={scope.id} generation={scope.generation}" +
                              $" registration={scope.registration} frameId={scope.frameId} line={line}");
        }
        catch (Exception) { /* A failed diagnostic sink must not let an exception escape to native code. */ }
        return (uint)NovaLangStatus.Failed;
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint Enter(nint bind, NovaLangGame* output) => Bind(bind, output, Mode.Normal);

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint BadTable(nint bind, NovaLangGame* output) => Bind(bind, output, Mode.BadTable);

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint ThrowStart(nint bind, NovaLangGame* output) => Bind(bind, output, Mode.ThrowStart);

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint ThrowFrame(nint bind, NovaLangGame* output) => Bind(bind, output, Mode.ThrowFrame);

    private static uint Bind(nint bind, NovaLangGame* output, Mode mode)
    {
        if (output == null) return (uint)NovaLangStatus.Invalid;
        *output = default;
        try
        {
            uint status = Native.Bind(bind, out nint api, out uint badWord);
            if (status != 0)
            {
                Console.WriteLine($"GAME bind={status} badWord={badWord}");
                return status;
            }
            if (image != 0 && image != api) return (uint)NovaLangStatus.Incompatible;
            Console.WriteLine($"GAME runtime={Environment.Version} arch={RuntimeInformation.ProcessArchitecture}");
            var table = new NovaLangGame
            {
                version = Native.Version, bytes = (uint)sizeof(NovaLangGame), api = (NovaLangApi*)api,
                start = &Start, frame = &Frame, stop = &Stop, deliver = &Deliver, settle = &Settle
            };
            if (mode == Mode.BadTable) --table.bytes;
            else
            {
                if (mode == Mode.ThrowStart) table.start = &FailingStart;
                if (mode == Mode.ThrowFrame) table.frame = &FailingFrame;
                image = api;
            }
            *output = table;
            return 0;
        }
        catch (Exception error) { return Failure("bind", error); }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Start(NovaLangScope* scope) => StartCore(scope, false);

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint FailingStart(NovaLangScope* scope) => StartCore(scope, true);

    private static uint StartCore(NovaLangScope* scope, bool inject)
    {
        if (scope == null || scope->frameId != 0 || scope->registration == 0) return (uint)NovaLangStatus.Invalid;
        if (active != null) return (uint)NovaLangStatus.Conflict;
        try
        {
            var app = new Application(*scope);
            active = app;
            var session = new Session(image, app.Owner);
            Check(session.HaloCreate(ulong.MaxValue, ulong.MaxValue, 1.5f, ref app.Halo).status ==
                  (uint)NovaLangStatus.Invalid && app.Halo.owner == 0 && app.Halo.slot == 0 &&
                  app.Halo.generation == 0, "invalid-create");
            Check(session.HaloCreate(ulong.MaxValue, ulong.MaxValue, 1f, ref app.Halo).status == 0, "create");
            var halo = app.Halo;
            Check(session.HaloCreate(ulong.MaxValue, ulong.MaxValue, 1.5f, ref app.Halo).status ==
                  (uint)NovaLangStatus.Conflict, "occupied-invalid-create");
            Check(session.HaloCreate(ulong.MaxValue, ulong.MaxValue, 1f, ref app.Halo).status ==
                  (uint)NovaLangStatus.Conflict && app.Halo.owner == halo.owner && app.Halo.slot == halo.slot &&
                  app.Halo.generation == halo.generation, "preserve-halo");
            Check(session.BeginRequest(ref app.Request) == 0, "begin");
            var ticket = app.Request;
            Check(session.BeginRequest(ref app.Request) == (uint)NovaLangStatus.Conflict &&
                  app.Request.id == ticket.id && app.Request.generation == ticket.generation &&
                  app.Request.registration == ticket.registration && app.Request.serial == ticket.serial,
                  "preserve-request");
            Check(session.PostCompletion(app.Request, Payload) == 0, "post");
            Check(!app.Delivered && !app.Settled, "inline-delivery");
            if (inject) throw ErrorAt("injected");
            return 0;
        }
        catch (Exception error) { return Failure("start", error, *scope); }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Deliver(NovaLangRequest* request, ulong value)
    {
        var app = active;
        if (app == null || !app.Owns(request) || app.Settled || app.Delivered) return (uint)NovaLangStatus.Stale;
        try
        {
            Check(value == Payload, "payload");
            app.Delivered = true;
            return 0;
        }
        catch (Exception error) { return Failure("deliver", error, app.Owner); }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static void Settle(NovaLangRequest* request, uint status)
    {
        var app = active;
        if (app == null || !app.Owns(request)) return;
        try
        {
            Check(!app.Settled, "duplicate-settle");
            app.Cancelled = status == (uint)NovaLangStatus.Cancelled;
            Check(app.Delivered ? status == 0 : app.Cancelled, "settle-status");
            app.Settled = true;
        }
        catch (Exception error)
        {
            app.SettlementFailed = true;
            Failure("settle", error, app.Owner);
        }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Frame(NovaLangScope* scope, ulong monotonicNs, ulong elapsedNs) =>
        FrameCore(scope, monotonicNs, elapsedNs, false);

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint FailingFrame(NovaLangScope* scope, ulong monotonicNs, ulong elapsedNs) =>
        FrameCore(scope, monotonicNs, elapsedNs, true);

    private static uint FrameCore(NovaLangScope* scope, ulong monotonicNs, ulong elapsedNs, bool inject)
    {
        var app = active;
        if (app == null || !app.Owns(scope) || scope->frameId == 0 || app.EnteredFrame)
            return (uint)NovaLangStatus.Stale;
        app.EnteredFrame = true;
        try
        {
            Check(monotonicNs >= elapsedNs, "frame-time");
            Check(app.Delivered && app.Settled && !app.Cancelled && !app.SettlementFailed, "dispatch");
            var frame = new Session(image, *scope);
            Check(frame.HaloSetOpacity(app.Halo, 0.25f).status == 0, "stage");
            var rejected = frame.HaloSetOpacity(app.Halo, 1.5f);
            Check(rejected.status == (uint)NovaLangStatus.Invalid && rejected.field == 2, "field");
            Check(frame.HaloRead(app.Halo, out var before).status == 0 && before.opacity == 1f, "before");
            if (inject) throw ErrorAt("injected");
            int vectors = CheckVectors(frame.Scope);
            CheckBatch(frame);
            uint bytes = CheckText(frame);
            Check(frame.HaloCommit(app.Halo).status == 0, "commit");
            Check(frame.HaloRead(app.Halo, out var after).status == 0 && after.opacity == 0.25f &&
                  after.textureGuid == ulong.MaxValue && after.hasLocalId == 1 && after.localId == ulong.MaxValue, "after");
            Console.WriteLine(FormattableString.Invariant(
                $"GAME frame=1 vectors={vectors} utf8={bytes} opacity={after.opacity}"));
            return 0;
        }
        catch (Exception error) { return Failure("frame", error, *scope); }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Stop(NovaLangScope* scope)
    {
        var app = active;
        if (app == null || !app.Owns(scope) || scope->frameId != 0) return (uint)NovaLangStatus.Stale;
        try
        {
            // Quiesce must already have settled the request, even if start threw.
            if (app.Halo.owner != 0)
                Check(new Session(image, *scope).HaloDestroy(app.Halo).status == 0, "destroy");
            active = null;
            Check(!app.SettlementFailed && (app.Request.serial == 0 || app.Settled), "pending");
            Console.WriteLine($"GAME delivered={(app.Delivered ? 1 : 0)} settled={(app.Settled ? 1 : 0)}" +
                              $" cancelled={(app.Cancelled ? 1 : 0)}");
            Console.WriteLine("GAME stop=1");
            return 0;
        }
        catch (Exception error) { return Failure("stop", error, *scope); }
    }

    private static uint CheckText(Session frame)
    {
        const string text = "A\0中\U0001f600";
        ReadOnlySpan<byte> expected = [0x41, 0, 0xe4, 0xb8, 0xad, 0xf0, 0x9f, 0x98, 0x80];
        Span<byte> output = stackalloc byte[10];
        output.Fill(0xa5);
        var result = frame.CopyUtf8("\ud800", output);
        Check(result.status == (uint)NovaLangStatus.InvalidUtf8 && result.requiredBytes == 0 &&
              result.writtenBytes == 0 && !output.ContainsAnyExcept((byte)0xa5), "surrogate");
        result = frame.CopyUtf8(text, output[..8]);
        Check(result.status == (uint)NovaLangStatus.Capacity && result.requiredBytes == 9 &&
              result.writtenBytes == 0 && !output.ContainsAnyExcept((byte)0xa5), "text-capacity");
        result = frame.CopyUtf8(text, output[..9]);
        Check(result.status == 0 && result.requiredBytes == 9 && result.writtenBytes == 9 &&
              output[..9].SequenceEqual(expected) && output[9] == 0xa5, "text-retry");
        return result.writtenBytes;
    }

    private static void CheckBatch(Session frame)
    {
        Span<uint> pairs = stackalloc uint[] { 7, 2, 9, 3 };
        Span<uint> output = stackalloc uint[4];
        output.Fill(Sentinel);
        var result = frame.Batch(pairs, output[..2]);
        Check(result.status == (uint)NovaLangStatus.Stale && result.requiredBytes == 0 &&
              result.writtenCount == 0 && !output.ContainsAnyExcept(Sentinel), "batch-last");
        pairs[3] = 4;
        result = frame.Batch(pairs, output[..2]);
        Check(result.status == (uint)NovaLangStatus.Capacity && result.requiredBytes == 16 &&
              result.writtenCount == 0 && !output.ContainsAnyExcept(Sentinel), "batch-capacity");
        result = frame.Batch(pairs, output);
        Check(result.status == 0 && result.requiredBytes == 16 && result.writtenCount == 2 &&
              output.SequenceEqual(pairs), "batch-retry");
    }

    private static int CheckVectors(NovaLangScope scope)
    {
        string? path = Environment.GetEnvironmentVariable("NOVA_TEST_VECTORS");
        if (path == null || !Path.IsPathFullyQualified(path)) throw ErrorAt("vectors-path");
        string[] lines = new UTF8Encoding(false, true).GetString(File.ReadAllBytes(path)).Split('\n');
        Check(lines.Length == 23 && lines[^1].Length == 0, "vector-count");
        Span<uint> words = stackalloc uint[13];
        for (int i = 0; i < lines.Length - 1; ++i)
        {
            string context = $"vector-{i + 1}";
            string[] fields = lines[i].Split(' ');
            Check(fields.Length == words.Length, context);
            for (int j = 0; j < fields.Length; ++j)
                Check(uint.TryParse(fields[j], NumberStyles.None, CultureInfo.InvariantCulture, out words[j]), context);
            CheckVector(scope, words, context);
        }
        return lines.Length - 1;
    }

    // The shared V04 fixtures vary raw pointer alignment, stride and header fields
    // that a well-formed Session.Batch call deliberately cannot express.
    private enum Mutation : uint
    {
        Normal, NullBoth, NullInput, NullOutput, UnalignedInput, UnalignedOutput, BadVersion, ShortHeader, StaleToken
    }

    private static void CheckVector(NovaLangScope scope, ReadOnlySpan<uint> words, string context)
    {
        Check(words[2] <= 20 && words[3] <= 16 && words[12] <= 2, context);
        uint* source = stackalloc uint[6];
        uint* arena = stackalloc uint[6];
        var input = new Span<uint>(source, 6);
        var output = new Span<uint>(arena, 6);
        words[5..10].CopyTo(input);
        input[5] = Sentinel;
        output.Fill(Sentinel);
        var batch = new NovaLangBatch
        {
            version = Native.Version, bytes = (uint)sizeof(NovaLangBatch), id = scope.id, generation = scope.generation,
            count = words[0], stride = words[1], readableBytes = words[2], capacityBytes = words[3],
            input = source, output = arena + 1
        };
        switch ((Mutation)words[4])
        {
            case Mutation.Normal: break;
            case Mutation.NullBoth: batch.input = batch.output = null; break;
            case Mutation.NullInput: batch.input = null; break;
            case Mutation.NullOutput: batch.output = null; break;
            case Mutation.UnalignedInput: batch.input = (byte*)batch.input + 1; break;
            case Mutation.UnalignedOutput: batch.output = (byte*)batch.output + 1; break;
            case Mutation.BadVersion: ++batch.version; break;
            case Mutation.ShortHeader: --batch.bytes; break;
            case Mutation.StaleToken: ++batch.generation; break;
            default: throw ErrorAt(context);
        }
        var result = new NovaLangResult { status = Sentinel, requiredBytes = Sentinel, writtenCount = Sentinel };
        uint status = ((NovaLangApi*)image)->batch(&scope, &batch, &result);
        Check(status == words[10] && result.status == status && result.requiredBytes == words[11] &&
              result.writtenCount == words[12], context);
        Check(input[..5].SequenceEqual(words[5..10]) && input[5] == Sentinel, context);
        ReadOnlySpan<uint> packed = [7u, 2u, 9u, 4u];
        int written = 2 * (int)result.writtenCount;
        Check(output[0] == Sentinel && output.Slice(1, written).SequenceEqual(packed[..written]) &&
              !output[(1 + written)..].ContainsAnyExcept(Sentinel), context);
    }
}
