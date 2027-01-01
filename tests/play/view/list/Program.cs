using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Text.Json;
using System.Text.Json.Serialization;
using Nova.Language;
using Nova.Play.View;
using Nova.Ui;
using GameFrame = Nova.Gameplay.GameFrame;

internal sealed class Program(ListCase list)
{
    // The test host supplies the same frame buffer and edge records as the desktop host.
    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame NewFrame(Session session, ulong now, ulong elapsed,
                                            ReadOnlySpan<uint> input, Span<uint> commands);

    private readonly uint[] commands = new uint[3 + GameFrame.MaxSprites * 10];
    private readonly List<object> trace = new();
    private ulong now;

    private static void Check(bool ok, string what)
    {
        if (!ok) throw new InvalidOperationException(what);
    }

    private static void Reject(UiStatus status, Action action)
    {
        try { action(); }
        catch (UiException error) when (error.Status == status) { return; }
        throw new InvalidOperationException($"Expected {status}");
    }

    private static void CheckKeys()
    {
        // The first two keys have the same low word. The order is deliberately non-numeric.
        ulong[] keys = [0x100000007UL, 7, ulong.MaxValue, 91, 5, 3];
        var index = new UiListIndex(keys, 4, 2);
        keys[1] = 0;
        Check(index.Move(index[0], UiKey.Next, 0).Key == 7 && index.IndexOf(7) == 1, "mutable order");
        Check(index.Move(7, UiKey.Next, 0) == new UiListWindow(0, 4, 1, ulong.MaxValue), "offscreen key");
        Check(index.Move(5, UiKey.Previous, 4).Key == 91, "previous key");
        Check(index.Move(3, UiKey.Next, 4).Key == 3, "end wrap");
        Check(new UiListIndex([17UL], 4, 2).Locate(17, 9) == new UiListWindow(0, 1, 0, 17), "short list");
        Reject(UiStatus.InvalidTree, () => new UiListIndex([7UL, 2UL, 7UL], 2, 1));
        Reject(UiStatus.InvalidTree, () => new UiListIndex([0UL], 1, 1));
        Reject(UiStatus.Unavailable, () => index.Locate(404, 0));
    }

    private void Draw()
    {
        ReadOnlySpan<uint> input = [0x4e470002u, 432, 720, 0, 0, 0, 0, 0, 0];
        commands[0] = input[0];
        commands[2] = 0;
        var frame = NewFrame(default, ++now, 0, input, commands);
        list.Draw(ref frame);
    }

    private void Edge(bool down, int y)
    {
        ReadOnlySpan<uint> input = [0x4e470002u, 432, 720, 0, 1, 0, 0, down ? 2u : 0, 0,
                                    down ? 258u : 259u, 1, 216, (uint)y];
        var frame = NewFrame(default, now, 0, input, commands);
        list.Input(ref frame);
    }

    private void Note(string step, object? detail = null)
    {
        trace.Add(new {
            step, now, submission = list.Display?.Submission, list.First, list.Top, list.Focused,
            list.LastActivated, list.Activations, detail
        });
    }

    private void CheckPage(int top, int focus)
    {
        var display = list.Display!;
        var layout = list.Layout!;
        Check(list.Top == top && list.Focused == focus, $"wrong focus or offset at {focus}");
        Check(display.Submission == now && layout.Submission == now && layout.Version == display.Frame.Version,
              "split publication");
        Check(display.Controls.Count == 4 && layout.Rows.Count == 7 && list.First <= top && list.First + 4 > top + 1,
              "slot count or coverage");
        Check(list.Hit(216, 292) == top && list.Hit(216, 380) == top + 1, $"wrong row at {top}");
        Check(commands[2] == display.Commands.Count && commands[2] > 6, "paint count");
        for (int i = 0; i < display.Commands.Count; ++i)
        {
            var command = display.Commands[i];
            var rect = command.Pixels;
            var sprite = commands.AsSpan(3 + 10 * i, 10);
            int item = rect.Y < 336 ? top : top + 1;
            Check(command.Owner.Key == ListCase.FirstKey + (ulong)item &&
                  command.Owner.LocalId == (ulong)(3 + item - list.First) && command.Action == 901,
                  "wrong item, source slot or action");
            Check(sprite[7] == 7000 + item && sprite[8] == 0 && sprite[6] == command.Part.Rgba &&
                  BitConverter.UInt32BitsToSingle(sprite[0]) == rect.Width &&
                  BitConverter.UInt32BitsToSingle(sprite[2]) == rect.X &&
                  BitConverter.UInt32BitsToSingle(sprite[4]) == rect.Height &&
                  BitConverter.UInt32BitsToSingle(sprite[5]) == rect.Y, "wrong sprite");
            Check(rect.X >= 32 && rect.X + rect.Width <= 400 && rect.Y >= 248 && rect.Y + rect.Height <= 424,
                  "escaped clip");
        }
    }

    private void Show(int top, int focus)
    {
        int old = list.Focused;
        Draw();
        Check(list.Focused == old, "focus changed before display");
        Check(list.Present(now, true) == UiStatus.Ok, "failed presentation");
        CheckPage(top, focus);
    }

    private void Scenarios()
    {
        Check(list.FocusVisible(0) == UiStatus.NotPresented, "focus before first frame");
        Show(0, 0);
        var first = list.Display;
        Note("initial");
        list.Press(1, 216, 292);
        var ticket = list.RequestImage(0);
        var pending = list.Image(0);
        Check(ticket.Token != 0 && pending.State == UiImageState.Pending, "no old image request");
        list.Jump(4093);
        list.DuplicateTail(true);
        Reject(UiStatus.InvalidTree, Draw);
        Check(commands[2] == 0 && list.Display == first && list.Hit(216, 292) == 0, "bad tail changed layout");
        Check(list.Release(1, 216, 292).Hit.Action == 901 && list.Activations == 1 && list.LastActivated == 0,
              "bad tail broke old input");
        Note("duplicate-tail", UiStatus.InvalidTree);
        list.Press(1, 216, 292);
        list.DuplicateTail(false);
        foreach (bool submitted in new[] { false, true })
        {
            Draw();
            Check(list.Present(submitted ? now : 0, false) == UiStatus.NotPresented && list.Display == first &&
                  list.Image(0) == pending && list.Focused == 0, "failed candidate changed visible data");
            Check(list.Present(now, true) == UiStatus.Stale, "accepted replayed receipt");
            Note(submitted ? "failed-display" : "failed-submit");
        }
        Show(4092, 4093);
        var fresh = list.Image(4092);
        Check(fresh.Generation != pending.Generation && fresh.State == UiImageState.Empty, "image reuse");
        Check(list.FocusVisible(4094) == UiStatus.Unavailable && list.Focused == 4093, "focused clipped key");
        var released = list.Release(1, 216, 292);
        var stale = list.ResolveImage(ticket, 81);
        Check(released.Hit.Action == 0 && list.Activations == 1 && stale == UiStatus.Stale &&
              list.Image(4092) == fresh, "recycled row received a stale action or image");
        Note("rebound", new { old = pending, current = fresh, released.Hit, stale });
        var currentTicket = list.RequestImage(4092);
        Check(list.ResolveImage(currentTicket, 82) == UiStatus.Ok && list.Image(4092).Resource == 82,
              "fresh image rejected");
        Show(4092, 4093);
        Check(list.Display!.Commands.Any(c => c.Owner.Key == ListCase.FirstKey + 4092 &&
              c.Part.Rgba == 0x72f6a3ff), "ready badge missing");
        list.Move(1);
        Draw();
        Check(list.Focused == 4093 && list.Present(now, false) == UiStatus.NotPresented &&
              list.Focused == 4093 && list.Top == 4092, "focus advanced on failed receipt");
        Note("offscreen-move-rejected");
        Show(4093, 4094);
        Note("next-4094");
        list.Move(1);
        Show(4094, 4095);
        Check(list.Hit(32, 248) == 4094 && list.Hit(399, 335) == 4094 && list.Hit(32, 336) == 4095 &&
              list.Hit(400, 336) == -1 && list.Hit(216, 424) == -1, "half-open edges");
        Note("next-4095", list.Display!.Commands.Select(c => new {
            key = c.Owner.Key.ToString("x16"), c.Owner.LocalId, c.Pixels, c.Part.Rgba
        }).ToArray());
        Check(list.Activate().Hit.Action == 901 && list.LastActivated == 4095 && list.Activations == 2,
              "semantic confirm");
        Note("confirm");
        foreach (int item in new[] {4094, 4095})
        {
            int y = item == 4094 ? 292 : 380;
            int count = list.Activations;
            Edge(true, y);
            Show(4094, item);
            Edge(false, y);
            Edge(false, y);
            Check(list.LastActivated == item && list.Activations == count + 1, "click lost or duplicated");
            Note("click-" + item);
        }
        list.Press(3, 216, 380);
        list.Move(-1);
        Draw();
        list.Blur();
        Check(list.Present(now, true) == UiStatus.Stale && list.Focused == -1 &&
              list.Release(3, 216, 380).Hit.Action == 0 && list.Activations == 4, "stale blur event");
        list.Jump(0);
        Show(0, 0);
        Check(list.ResolveImage(ticket, 83) == UiStatus.Stale && list.Image(0).State == UiImageState.Empty,
              "stale image after returning to original key");
        Note("return");
    }

    private void Traverse()
    {
        // Exercise every offscreen transition through real layout, command output and native focus.
        for (int i = 1; i < ListCase.Count; ++i)
        {
            list.Move(1);
            Show(i - 1, i);
        }
        list.Move(1);
        Show(4094, 4095);
        for (int i = ListCase.Count - 2; i >= 0; --i)
        {
            list.Move(-1);
            Show(i, i);
        }
        list.Move(-1);
        Show(0, 0);
        Check(list.Activations == 4, "navigation triggered an action");
    }

    private static void Main(string[] args)
    {
        CheckKeys();
        using var list = new ListCase(File.ReadAllBytes(args[0]));
        var runner = new Program(list);
        runner.Scenarios();
        ulong start = runner.now;
        runner.Traverse();
        Console.WriteLine(JsonSerializer.Serialize(new
        {
            profile = "CPU", simulatedReceipts = true, hardwareGamepad = false,
            navigationFrames = runner.now - start, runner.trace
        }, new JsonSerializerOptions { Converters = { new JsonStringEnumConverter() } }));
    }
}
