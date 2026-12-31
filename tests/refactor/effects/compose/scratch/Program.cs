using System;
using System.Collections;
using System.Collections.Generic;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;
using Nova.Composition;
using Nova.Ui;

// UiRow is a public sequential, read-only native record. Fill its backing bytes
// before publishing the snapshot, using the installed type's field offsets.
static void Put<T>(Span<byte> row, string field, T value) where T : unmanaged =>
    MemoryMarshal.Write(row[(int)Marshal.OffsetOf<UiRow>(field)..], in value);

static Action Build(int count, uint tag, int stride = 1, Action? inside = null, bool broken = false)
{
    var rows = new UiRow[count];
    var origins = new UiOrigin[count];
    var expected = new List<PaintQuad>();
    for (int i = 0; i < count; ++i)
    {
        var bytes = MemoryMarshal.AsBytes(rows.AsSpan(i, 1));
        ulong id = (ulong)i + 1;
        int x = i % 256, y = i / 256;
        uint color = (tag << 24) | ((uint)i << 8) | 255;
        UiKind kind = i % stride == 0 ? UiKind.Button : UiKind.Panel;
        if (broken && i == count - 1) kind = UiKind.Image;
        Put(bytes, nameof(UiRow.LocalId), id);
        Put(bytes, nameof(UiRow.Parent), uint.MaxValue);
        Put(bytes, nameof(UiRow.Kind), kind);
        Put(bytes, nameof(UiRow.Transform), new UiTransform(1, 0, x, 0, 1, y));
        Put(bytes, nameof(UiRow.Bounds), new UiRect(0, 0, 1, 1));
        Put(bytes, nameof(UiRow.Clip), new UiRect(0, 0, 256, 128));
        Put(bytes, nameof(UiRow.Color), color);
        Put(bytes, nameof(UiRow.Opacity), 1f);
        origins[i] = new(id, "fixture", $"/{i}", "", null, null, null, null);
        if (kind == UiKind.Button) expected.Add(new PaintQuad(0, 0, x, y, 1, 1, color, (uint)i));
    }

    var layout = new UiSnapshot(tag, 1, 1, 1, 1, 1,
        inside == null ? rows : new CallbackRows(rows, inside), origins, "en", null);
    PaintFrame frame = Composer.Build(layout, 256, 128, [], []);
    var oracle = expected.ToArray();
    void Redraw()
    {
        if (!ReferenceEquals(layout, frame.Layout) || frame.Glyphs.Count != 0 || frame.Particles.Count != 0 ||
            !frame.Commands.SequenceEqual(oracle) || !frame.Quads.AsSpan().SequenceEqual(oracle))
            throw new InvalidOperationException($"Unexpected paint frame {tag}, rows {count}.");
    }
    var copy = frame.Quads;
    if (copy.Length != 0) Array.Fill(copy, default);
    Redraw();
    return Redraw;
}

int[] sizes = [0, 1, 4, 5, 17, 65, 257, 1025, 4097, 16385, 3, 0, 257, 1];
var held = new List<Action>();
for (int i = 0; i < sizes.Length; ++i)
    held.Add(Build(sizes[i], (uint)i + 1));
held.Add(Build(257, 20, stride: 3));

try
{
    Build(1025, 21, broken: true);
    throw new InvalidOperationException("Unbound image accepted.");
}
catch (ArgumentException) { }
held.Add(Build(0, 22));
held.Add(Build(3, 23));

Action? nested = null;
held.Add(Build(33, 24, inside: () => nested = Build(2049, 25)));
held.Add(nested ?? throw new InvalidOperationException("No nested call."));

using var barrier = new Barrier(2);
void Meet()
{
    if (!barrier.SignalAndWait(TimeSpan.FromSeconds(10))) throw new TimeoutException("No overlap.");
}
Task<Action> Start(int n, uint tag) => Task.Factory.StartNew(() => Build(n, tag, inside: Meet),
    CancellationToken.None, TaskCreationOptions.LongRunning, TaskScheduler.Default);
var left = Start(513, 26);
var right = Start(1025, 27);
Task.WaitAll(left, right);
if (barrier.CurrentPhaseNumber != 1) throw new InvalidOperationException("Missing overlap.");
held.Add(left.Result);
held.Add(right.Result);
foreach (var redraw in held) redraw();
Console.WriteLine($"verified={held.Count} max={sizes.Max()} rejected=1 nested=1 parallel=2");

// The first traversal validates the input. Interleave halfway through painting.
sealed class CallbackRows(UiRow[] rows, Action invoke) : IReadOnlyList<UiRow>
{
    private int visits;
    public int Count => rows.Length;
    public UiRow this[int i]
    {
        get
        {
            if (i == Count / 2 && ++visits == 2) invoke();
            return rows[i];
        }
    }
    public IEnumerator<UiRow> GetEnumerator() => ((IEnumerable<UiRow>)rows).GetEnumerator();
    IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();
}
