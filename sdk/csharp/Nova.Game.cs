#nullable enable

using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Nova.Language;

namespace Nova.Gameplay;

public enum EdgeKind : uint { Press, Release, Capture, Uncapture }
/// <summary>When HasPosition is true, X and Y are signed pixels from the render target's top left.</summary>
public readonly record struct Edge(EdgeKind Kind, uint Code, bool HasPosition, int X, int Y, bool Injected);

public abstract class Game2D
{
    /// <summary>Submit at least one sprite unless RequestStop succeeds.</summary>
    public abstract void Update(ref GameFrame frame);

    /// <summary>Handle a posted value before Update. Return a NovaLangStatus code.</summary>
    public virtual uint Deliver(NovaLangRequest request, ulong value) => (uint)NovaLangStatus.Unsupported;
    /// <summary>Release the corresponding ticket. Cancellation may settle inside CancelRequest.</summary>
    public virtual void Settle(NovaLangRequest request, uint status) { }
    /// <summary>Called once after outstanding requests settle, before the session is detached.</summary>
    public virtual void Stop(Session session) { }
}

/// <summary>
/// Keep this object on the owning Game2D and draw it once per visible frame.
/// Its nonzero ID identifies the same World object across consecutive submissions,
/// independent of draw order, texture and tag. Omitting a submission retires the
/// World object while preserving these managed properties for a later appearance.
/// </summary>
public class GameObject2D
{
    public uint ObjectId { get; }
    public uint Tag { get; set; }
    public uint Texture { get; set; }
    public uint Rgba { get; set; } = 0xffffffff;
    public bool Visible { get; set; } = true;
    public float X { get; set; }
    public float Y { get; set; }
    public float Width { get; set; } = 1;
    public float Height { get; set; } = 1;

    public GameObject2D(uint objectId, uint texture = 0)
    {
        if (objectId == 0) throw new ArgumentOutOfRangeException(nameof(objectId));
        ObjectId = Tag = objectId;
        Texture = texture;
    }

    /// <summary>Draw in target pixels from the top left. Hidden objects consume no commands.</summary>
    public void Draw(ref GameFrame frame)
    {
        if (Visible) frame.Draw(Tag, X, Y, Width, Height, Rgba, Texture, ObjectId);
    }
}

/// <summary>Borrowed for one Update. Each draw appends one sprite in submission order.</summary>
public readonly ref struct GameFrame
{
    public const int MaxSprites = 128;
    public const int MaxTextures = 16;
    internal const int SpriteWords = 10;
    internal const int HeaderWords = 3;
    private readonly ReadOnlySpan<uint> input;
    private readonly Span<uint> commands;
    public Session Session { get; }
    public ulong TimeNs { get; }
    public ulong ElapsedNs { get; }
    public uint Width => input[1];
    public uint Height => input[2];
    public int SpriteCount => (int)commands[2];
    public int RemainingSprites => MaxSprites - SpriteCount;
    public int EdgeCount => (int)input[4];
    public ulong Pressed => input[5] | ((ulong)input[6] << 32);
    public ulong Captured => input[7] | ((ulong)input[8] << 32);
    public uint ActiveContentVersion => input[3];

    /// <summary>Requested catalog (0 or 1). The active catalog changes only after publication.</summary>
    public uint ContentVersion
    {
        get => commands[1];
        set
        {
            if (value > 1) throw new ArgumentOutOfRangeException(nameof(value));
            commands[1] = value;
        }
    }

    internal GameFrame(Session session, ulong now, ulong elapsed, ReadOnlySpan<uint> input, Span<uint> commands)
    {
        Session = session;
        TimeNs = now;
        ElapsedNs = elapsed;
        this.input = input;
        this.commands = commands;
    }

    public uint RequestStop() => Session.RequestStop();

    public Edge ReadEdge(int index)
    {
        if (index < 0 || index >= EdgeCount) throw new ArgumentOutOfRangeException(nameof(index));
        ReadOnlySpan<uint> row = input.Slice(9 + index * 4, 4);
        return new Edge((EdgeKind)(row[0] & 255), row[1], (row[0] & 256) != 0,
                        unchecked((int)row[2]), unchecked((int)row[3]), (row[0] & 512) != 0);
    }

    /// <summary>
    /// Texture is a zero-based slot in the project's texture table. Object ID zero
    /// draws a transient sprite. A nonzero ID can appear only once per frame.
    /// </summary>
    public void Draw(uint tag, float x, float y, float width, float height, uint rgba = 0xffffffff,
                     uint texture = 0, uint objectId = 0) =>
        Transform(tag, width, 0, x, 0, height, y, rgba, texture, objectId);

    /// <summary>Draw with two affine rows. Color, texture and object ID follow Draw semantics.</summary>
    public void Transform(uint tag, float m00, float m01, float x, float m10, float m11, float y,
                          uint rgba = 0xffffffff, uint texture = 0, uint objectId = 0)
    {
        if (commands[2] >= MaxSprites) throw new InvalidOperationException("Sprite limit exceeded.");
        if (texture >= MaxTextures) throw new ArgumentOutOfRangeException(nameof(texture));
        if (!float.IsFinite(m00) || !float.IsFinite(m01) || !float.IsFinite(x) ||
            !float.IsFinite(m10) || !float.IsFinite(m11) || !float.IsFinite(y))
            throw new ArgumentException("Transform must be finite.");
        int offset = HeaderWords + SpriteCount * SpriteWords;
        // The bounded command list doubles as the per-frame ID set. Copies of
        // the borrowed frame share the same rows, including failed-draw retries.
        if (objectId != 0)
            for (int i = HeaderWords; i < offset; i += SpriteWords)
                if (commands[i + 9] == objectId) throw new InvalidOperationException("Duplicate sprite object ID.");
        Span<uint> row = commands.Slice(offset, SpriteWords);
        row[0] = BitConverter.SingleToUInt32Bits(m00);
        row[1] = BitConverter.SingleToUInt32Bits(m01);
        row[2] = BitConverter.SingleToUInt32Bits(x);
        row[3] = BitConverter.SingleToUInt32Bits(m10);
        row[4] = BitConverter.SingleToUInt32Bits(m11);
        row[5] = BitConverter.SingleToUInt32Bits(y);
        row[6] = rgba;
        row[7] = tag;
        row[8] = texture;
        row[9] = objectId;
        ++commands[2];
    }
}

public enum GameStage { Bind, Start, Input, Update, Draw, Deliver, Settle, Stop }

/// <summary>
/// Copyable exception details. The scope is empty for Bind. Only frame callbacks
/// carry a frame ID. Deliver and Settle identify the request by serial instead.
/// </summary>
public readonly record struct GameFailure(GameStage Stage, string BuildId, NovaLangScope Scope,
                                          ulong RequestSerial, string Detail);

/// <summary>One factory per loaded API image. Each active registration owns a distinct game.</summary>
public static unsafe class GameHost
{
    private const string Bridge = "nova_web_bridge";
    private const uint Protocol = 0x4e470002;
    private const int InputWords = 9 + 64 * 4;
    private const int CommandWords = GameFrame.HeaderWords + GameFrame.MaxSprites * GameFrame.SpriteWords;
    private const uint Failed = (uint)NovaLangStatus.Failed;
    private const uint Stale = (uint)NovaLangStatus.Stale;
    private const uint Invalid = (uint)NovaLangStatus.Invalid;
    private const uint Conflict = (uint)NovaLangStatus.Conflict;
    private static readonly Instance?[] instances = new Instance?[64];
    private static Func<Game2D>? factory;
    private static Action<GameFailure>? reporter;
    [ThreadStatic] private static bool reporting;
    private static nint image;

    [DllImport(Bridge, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaGameInput(NovaLangScope* scope, uint* words, uint count);

    [DllImport(Bridge, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaGameDraw(NovaLangScope* scope, uint* words, uint count);

    internal static bool ValidInput(ReadOnlySpan<uint> words)
    {
        if (words.Length != InputWords || words[0] != Protocol || words[1] == 0 || words[2] == 0 ||
            words[3] > 1 || words[4] > 64) return false;
        for (int i = 0; i < words[4]; ++i)
            if ((words[9 + i * 4] & ~0x303u) != 0 || words[10 + i * 4] >= 64) return false;
        return true;
    }

    private sealed class Instance(NovaLangScope owner)
    {
        public readonly NovaLangScope Owner = owner;
        public readonly int Thread = Environment.CurrentManagedThreadId;
        public Game2D? Game;
        public ulong LastFrame;
        public uint Desired;
        public bool Busy, Faulted, SettlementFailed;
    }

    private static uint Report(Action<GameFailure>? sink, GameStage stage, Exception error,
                               NovaLangScope scope = default, ulong request = 0)
    {
        if (sink == null || reporting) return Failed;
        reporting = true;
        try
        {
            // Formatting may itself execute user code. Never retain the exception
            // or let a failing diagnostic replace the original callback status.
            string detail;
            try { detail = error.ToString(); }
            catch (Exception) { detail = error.GetType().Name; }
            sink(new GameFailure(stage, Native.BuildId, scope, request, detail));
        }
        catch (Exception) { }
        finally { reporting = false; }
        return Failed;
    }

    // Native callbacks are serialized on their runtime owner. Only registration and
    // unregistration change the slots. An old ticket must never reach a reused slot.
    private static Instance? Find(uint id, uint generation, ulong registration)
    {
        if (id == 0 || id > instances.Length) return null;
        Instance? instance = System.Threading.Volatile.Read(ref instances[id - 1]);
        return instance != null && instance.Thread == Environment.CurrentManagedThreadId &&
               instance.Owner.generation == generation && instance.Owner.registration == registration &&
               instance.Game != null ? instance : null;
    }

    public static uint Bind(nint bind, NovaLangGame* output, Func<Game2D> create) =>
        Bind(bind, output, create, null);

    /// <summary>
    /// Optionally observe managed exceptions on the calling thread. The reporter
    /// belongs to the bound image like the factory. Do not reenter the host from it.
    /// After a game callback throws, only settlement and shutdown remain available.
    /// </summary>
    public static uint Bind(nint bind, NovaLangGame* output, Func<Game2D> create, Action<GameFailure>? report)
    {
        if (reporting) return Conflict;
        if (output == null) return Invalid;
        *output = default;
        try
        {
            if (create == null) return Invalid;
            uint status = Native.Bind(bind, out nint table, out _);
            if (status != 0) return status;
            lock (instances)
            {
                if (image != 0 && image != table) return Conflict;
                foreach (Instance? instance in instances)
                    if (instance != null) return Conflict;
                if (image == 0 && OperatingSystem.IsWindows())
                    NativeLibrary.SetDllImportResolver(typeof(GameHost).Assembly,
                        static (name, _, _) => name == Bridge ? NativeLibrary.GetMainProgramHandle() : 0);
                image = table;
                factory = create;
                reporter = report;
                *output = new NovaLangGame
                {
                    version = Native.Version, bytes = (uint)sizeof(NovaLangGame), api = (NovaLangApi*)image,
                    start = &Start, frame = &Frame, stop = &Stop, deliver = &Deliver, settle = &Settle
                };
                return 0;
            }
        }
        catch (Exception error) { return Report(report, GameStage.Bind, error); }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Start(NovaLangScope* scope)
    {
        if (reporting) return Conflict;
        try
        {
            if (scope == null || scope->id == 0 || scope->id > instances.Length || scope->generation == 0 ||
                scope->registration == 0 || scope->frameId != 0) return Invalid;
            var instance = new Instance(*scope);
            uint slot = scope->id - 1;
            Func<Game2D> create;
            lock (instances)
            {
                if (instances[slot] != null || factory == null) return Conflict;
                create = factory;
                instances[slot] = instance;
            }
            try
            {
                Game2D candidate = create();
                if (candidate == null) return Failed;
                // Factories may run concurrently on separate owner threads. Do
                // not publish shared business state or invoke a factory under lock.
                lock (instances)
                {
                    foreach (Instance? peer in instances)
                        if (ReferenceEquals(peer?.Game, candidate)) return Conflict;
                    instance.Game = candidate;
                }
                return 0;
            }
            catch (Exception error) { return Report(reporter, GameStage.Start, error, instance.Owner); }
            finally
            {
                if (instance.Game == null)
                    lock (instances) instances[slot] = null;
            }
        }
        catch (Exception) { return Failed; }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Frame(NovaLangScope* scope, ulong now, ulong elapsed)
    {
        if (reporting) return Conflict;
        try
        {
            if (scope == null || now < elapsed) return Invalid;
            Instance? current = Find(scope->id, scope->generation, scope->registration);
            if (current == null || scope->frameId <= current.LastFrame) return Stale;
            if (current.Busy) return Conflict;
            if (current.Faulted) return Failed;
            current.Busy = true;
            GameStage stage = GameStage.Input;
            try
            {
                uint* input = stackalloc uint[InputWords];
                input[0] = Protocol;
                uint status = NovaGameInput(scope, input, InputWords);
                if (status != 0) return status;
                var words = new ReadOnlySpan<uint>(input, InputWords);
                if (!ValidInput(words)) return Invalid;

                uint* commands = stackalloc uint[CommandWords];
                commands[0] = Protocol;
                if (current.LastFrame == 0) current.Desired = input[3];
                commands[1] = current.Desired;
                commands[2] = 0;
                current.LastFrame = scope->frameId;
                var frame = new GameFrame(new Session(image, *scope), now, elapsed,
                    words, new Span<uint>(commands, CommandWords));
                stage = GameStage.Update;
                current.Game!.Update(ref frame);
                if (current.Faulted) return Failed;
                if (commands[2] == 0) return 0; // Native Play permits this only for an accepted stop.
                stage = GameStage.Draw;
                status = NovaGameDraw(scope, commands, GameFrame.HeaderWords + commands[2] * GameFrame.SpriteWords);
                if (status == 0) current.Desired = commands[1];
                return status;
            }
            catch (Exception error)
            {
                current.Faulted = true;
                return Report(reporter, stage, error, *scope);
            }
            finally { current.Busy = false; }
        }
        catch (Exception) { return Failed; }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Deliver(NovaLangRequest* request, ulong value)
    {
        if (reporting) return Conflict;
        try
        {
            if (request == null || request->serial == 0) return Invalid;
            Instance? current = Find(request->id, request->generation, request->registration);
            if (current == null) return Stale;
            if (current.Busy) return Conflict;
            if (current.Faulted) return Failed;
            current.Busy = true;
            try
            {
                uint status = current.Game!.Deliver(*request, value);
                return current.Faulted && status == 0 ? Failed : status;
            }
            catch (Exception error)
            {
                current.Faulted = true;
                return Report(reporter, GameStage.Deliver, error, current.Owner, request->serial);
            }
            finally { current.Busy = false; }
        }
        catch (Exception) { return Failed; }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static void Settle(NovaLangRequest* request, uint status)
    {
        try
        {
            if (request == null || request->serial == 0) return;
            Instance? current = Find(request->id, request->generation, request->registration);
            if (current == null) return;
            // CancelRequest can settle synchronously inside Update or Deliver,
            // including diagnostic code. Never drop an owned cleanup. Report
            // itself guards against recursive error notifications.
            bool busy = current.Busy;
            current.Busy = true;
            try { current.Game!.Settle(*request, status); }
            catch (Exception error)
            {
                // This callback has no return slot. Preserve its failure through Stop.
                current.SettlementFailed = current.Faulted = true;
                Report(reporter, GameStage.Settle, error, current.Owner, request->serial);
            }
            finally { current.Busy = busy; }
        }
        catch (Exception) { }
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Stop(NovaLangScope* scope)
    {
        if (reporting) return Conflict;
        try
        {
            if (scope == null || scope->frameId != 0) return Invalid;
            Instance? current = Find(scope->id, scope->generation, scope->registration);
            if (current == null) return Stale;
            if (current.Busy) return Conflict;
            current.Busy = true;
            try
            {
                current.Game!.Stop(new Session(image, *scope));
                return current.SettlementFailed ? Failed : 0;
            }
            catch (Exception error) { return Report(reporter, GameStage.Stop, error, current.Owner); }
            finally
            {
                lock (instances) instances[current.Owner.id - 1] = null;
            }
        }
        catch (Exception) { return Failed; }
    }
}
