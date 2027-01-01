using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using Nova.Application;
using Nova.Gameplay;
using Nova.Language;

namespace Check;

// Only the in-process CPU probe can supply its own scene provider. It does
// not change the application source or export a command to a player process.
internal sealed class Driver : IDisposable
{
    internal static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private static readonly Type Entry = Assembly.LoadFrom(Path.Combine(AppContext.BaseDirectory,
        "Game.Business.dll")).GetType("Project.Game", true)!;
    private readonly uint[] rows = new uint[3 + GameFrame.MaxSprites * 10];
    private readonly IncrementalHash sequence = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
    private readonly string name;
    private readonly TextWriter? trace;
    private ulong now;
    private bool held;
    internal readonly IApplication App;
    internal int Number { get; private set; }
    internal int Peak { get; private set; }
    internal JsonElement State { get; private set; }
    internal int Count => (int)rows[2];
    internal ReadOnlySpan<uint> Words => rows.AsSpan(0, 3 + Count * 10);
    internal string Digest() => Convert.ToHexStringLower(sequence.GetHashAndReset());

    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame Borrow(Session session, ulong now, ulong elapsed,
                                          ReadOnlySpan<uint> input, Span<uint> commands);

    internal Driver(StartInfo info, string name, TextWriter? trace = null,
                    Func<CancellationToken, Task<SceneDefinition>>? provider = null)
    {
        this.name = name;
        this.trace = trace;
        App = (IApplication)(provider == null ? Activator.CreateInstance(Entry)!
            : Activator.CreateInstance(Entry, BindingFlags.NonPublic | BindingFlags.Instance,
                                       null, [provider], null)!);
        App.Start(info);
    }

    internal void Cancel()
    {
        held = false;
        App.CancelInput();
    }

    internal void Tap(int x, int y, int upMs = 0)
    {
        Step(0, 2, x, y);
        Step(upMs, 3, x, y);
    }

    internal void Step(int ms = 0, int edge = 0, int x = 0, int y = 0)
    {
        Span<uint> input = stackalloc uint[13];
        input.Clear();
        input[0] = 0x4e470002;
        input[1] = 960;
        input[2] = 540;
        if (edge != 0)
        {
            input[4] = 1;
            input[9] = (uint)edge | 256u | 512u;
            input[10] = 1;
            input[11] = (uint)x;
            input[12] = (uint)y;
            held = edge == 2;
        }
        input[7] = held ? 2u : 0u;
        rows[0] = input[0];
        rows[1] = rows[2] = 0;
        ulong dt = checked((ulong)ms * 1_000_000);
        now += dt;
        var frame = Borrow(default, now, dt, input, rows);
        App.Update(ref frame);
        App.Presented((ulong)++Number); // CPU acceptance only, no D3D12 or client window.
        Check(Count is >= 1 and <= GameFrame.MaxSprites, "sprite count");
        Peak = Math.Max(Peak, Count);
        sequence.AppendData(MemoryMarshal.AsBytes(Words));
#if !NOVA_PACK_ONLY
        var view = App.Inspect();
        State = JsonSerializer.SerializeToElement(view.State, Json);
        if (trace != null)
            trace.WriteLine(JsonSerializer.Serialize(new { name, Number, ms, edge, x, y, view, rows = Words.ToArray() }, Json));
#endif
    }

    internal uint Cell(uint tag, int column = 7)
    {
        for (int i = 3; i < Words.Length; i += 10)
            if (rows[i + 7] == tag) return rows[i + column];
        throw new InvalidDataException($"{name} frame {Number} missing tag {tag}");
    }

    internal int InRange(uint first, uint last)
    {
        int count = 0;
        for (int i = 3; i < Words.Length; i += 10)
            if (rows[i + 7] >= first && rows[i + 7] <= last) ++count;
        return count;
    }

    internal void Check(bool ok, string reason)
    {
        if (!ok) throw new InvalidDataException($"{name} frame {Number}: {reason}");
    }

    public void Dispose()
    {
        sequence.Dispose();
        App.Dispose();
    }
}
