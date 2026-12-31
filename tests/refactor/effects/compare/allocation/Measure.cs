using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text.Json;
using Nova.Composition;
using Nova.Ui;

internal static class Measure
{
    private static FileStream Create(string path) => new(path, FileMode.CreateNew, FileAccess.Write);
    private static long Bytes() => GC.GetAllocatedBytesForCurrentThread();

    public static void Main(string[] args)
    {
        if (args.Length != 4 || !BitConverter.IsLittleEndian || Marshal.SizeOf<PaintQuad>() != 40)
            throw new InvalidDataException("Expected a package, build ID, revision and side on Windows x64.");
        var work = Workload.Load(args[0], args[1], args[2], false);
        var graph = work.Graph;
        string panel = graph.Identities.ResolveKey("game:shop/panel", "", "");
        string scene = graph.Identities.ResolveKey("game:shop/main", "", "");
        var theme = new UiStyle(0xffffffff, "Microsoft YaHei UI", 24, 400);
        UiAction[] actions = [UiAction.Invoke("claim", 1, _ => throw new InvalidOperationException())];
        var bindings = new List<UiBinding>();
        var images = new ImageSlot[2];
        for (int i = 0; i < 2; i++)
        {
            ulong card = 16UL + (ulong)i, image = card * 10 + 1;
            var slot = new FloatSlot(scene, [card.ToString(CultureInfo.InvariantCulture), "4"],
                                     "9", "11", "opacity", "d100000000000001", "2");
            bindings.Add(new(card, Local: new UiStyle(i == 0 ? 0x183453ffu : 0x203048ffu), Clip: true));
            bindings.Add(new(image, Opacity: slot, Payload: image));
            bindings.Add(new(image + 1, Clip: true));
            bindings.Add(new(image + 2, Payload: image + 2));
            bindings.Add(new(image + 3, Local: new UiStyle(0xffc434ff)));
            var blade = graph.Assets[panel].GetProperty("children")[i].GetProperty("children")[0].GetProperty("image");
            images[i] = new(image, Convert.ToUInt64(graph.Targets[(panel, $"/children/{i}/children/0/image")], 16),
                            ulong.Parse(blade.GetProperty("localId").GetString()!, CultureInfo.InvariantCulture));
        }

        var rows = bindings.ToArray();
        using var ui = new UiSession();
        using var left = Players.Open(args[3], work.Plan, 16);
        using var right = Players.Open(args[3], work.Plan, 17);
        using var counts = new BinaryWriter(Create("counts.bin"));
        using var trace = new BinaryWriter(new GZipStream(Create("frames.gz"), CompressionLevel.Fastest));
        var json = new JsonSerializerOptions { IncludeFields = true };
        void Record(ReadOnlySpan<byte> payload)
        {
            trace.Write(payload.Length);
            trace.Write(payload);
        }

        // Match the original CPU probe's continuous stream, including its 1,200 warmup steps.
        for (ulong tick = 1; tick <= 4200; ++tick)
        {
            long start = Bytes();
            var input = work.Next(tick, false);
            var idle = left.Step(input with { EventId = 0 });
            var report = right.Step(input);
            var a = left.Read(idle);
            var b = right.Read(report);
            long read = Bytes();
            var frame = new UiFrame(41, tick, tick, 1, 960, 540, Theme: theme);
            long request = Bytes();
            var layout = ui.Prepare(graph, panel, frame, rows, actions);
            long prepared = Bytes();
            var paint = Composer.Build(layout, 960, 540, images, [new(163, work.Plan, a), new(173, work.Plan, b)]);
            long composed = Bytes();
            var status = paint.Present(ui, tick, false);
            long end = Bytes();

            // End the measured interval before validation, serialization or compression.
            if (status != UiStatus.NotPresented || ui.Shown != null || !ReferenceEquals(layout, paint.Layout))
                throw new InvalidDataException("Unexpected presentation or snapshot.");
            counts.Write(tick);
            counts.Write(start);
            counts.Write(read);
            counts.Write(request);
            counts.Write(prepared);
            counts.Write(composed);
            counts.Write(end);
            Record(MemoryMarshal.AsBytes(paint.Commands));
            Record(JsonSerializer.SerializeToUtf8Bytes(new { Layout = layout, paint.Glyphs }, json));
            Record(JsonSerializer.SerializeToUtf8Bytes(new { Input = input, Left = a, Right = b, paint.Particles }, json));
        }

        using var process = Process.GetCurrentProcess();
        var paths = process.Modules.Cast<ProcessModule>().Select(m => m.FileName)
            .Concat([typeof(UiSession).Assembly.Location, typeof(Composer).Assembly.Location])
            .ToHashSet(StringComparer.OrdinalIgnoreCase);
        string[] loaded = ["Nova.Ui.dll", "Nova.Composition.dll", "NovaUiBinding.dll", "NovaGlyphs.dll",
                           args[3] == "A" ? "NovaFxLegacy.dll" : "NovaEffects.dll"];
        if (loaded.Any(name => !paths.Contains(Path.Combine(AppContext.BaseDirectory, name))))
            throw new InvalidDataException("Expected local runtime modules.");
        Console.WriteLine(JsonSerializer.Serialize(loaded));
    }
}
