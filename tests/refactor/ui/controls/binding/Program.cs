using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using Nova.Assets;
using Nova.Ui;

static class Program
{
    private const string Panel = "c300000000000024";
    private const ulong First = 9007199254740993;
    private static int checks;
    private static readonly List<ulong> Calls = new();
    private static readonly List<string> Rejected = new();

    private static void Require(bool ok, string message)
    {
        if (!ok) throw new InvalidOperationException(message);
        ++checks;
    }

    private static void Reject(UiStatus status, Action action)
    {
        try { action(); }
        catch (UiException error) when (error.Status == status)
        {
            Rejected.Add(status.ToString());
            return;
        }
        throw new InvalidOperationException($"Expected {status}");
    }

    private static AssetGraph Read(string path)
    {
        var reader = new PreviewLoader(path);
        var snapshot = reader.Prepare();
        reader.Verify(snapshot);
        return snapshot.Graph;
    }

    public static void Main(string[] args)
    {
        var main = Read(Path.Combine(args[0], "main"));
        var modal = Read(Path.Combine(args[0], "modal"));
        using var ui = new UiSession();
        bool retire = false;
        void Claim(ulong id)
        {
            Calls.Add(id);
            if (retire)
            {
                Reject(UiStatus.Reentrant, () => ui.Process(UiEvent.Key(UiKey.Enter)));
                ui.Invalidate();
            }
        }
        UiAction[] actions = [
            UiAction.Invoke("claim", First, Claim), UiAction.Invoke("buy", First + 1, Calls.Add),
            UiAction.Invoke("dismiss", First + 2, Calls.Add), UiAction.Invoke("confirm", First + 3, Calls.Add)
        ];
        ulong version = 0;
        ulong first = First;
        UiSnapshot Show(AssetGraph graph, bool visible = true, bool enabled = true, float font = 16)
        {
            ++version;
            var frame = new UiFrame(41, version, version, 1, 960, 540, Theme: new UiStyle(FontSize: font));
            UiBinding[] bindings = [
                new(17, Enabled: enabled), new(25, Payload: first),
                new(26, Payload: first + 1), new(27, Payload: first + 2)
            ];
            var candidate = ui.Prepare(graph, Panel, frame, bindings, actions);
            Require(ui.Present(candidate, version, visible) == (visible ? UiStatus.Ok : UiStatus.NotPresented),
                    "presentation mismatch");
            return candidate;
        }
        Show(main);
        Require(ui.HitTest(680, 270).Action == First, "base UI did not receive input");
        if (args.Length == 2 && args[1] == "legacy")
        {
            Reject(UiStatus.IncompatibleAbi, () => ui.ReadControl());
            Reject(UiStatus.IncompatibleAbi, () => ui.Process(UiEvent.Blur()));
            Require(ui.InvokeAt(680, 270) && Calls.SequenceEqual([17UL]), "legacy activation failed");
            Console.WriteLine("legacy-ok");
            return;
        }
        Require(ui.Process().Length == 0 && !ui.ReadControl().Keyboard.Requested, "unexpected initial state");
        Reject(UiStatus.InvalidArgument, () => ui.ReadControl(6));
        Reject(UiStatus.Capacity, () => ui.Process(new UiEvent[65537]));
        Reject(UiStatus.InvalidArgument, () => ui.Process(UiEvent.Press(1, 680, 270), UiEvent.Release(64, 680, 270)));
        Require(ui.Process(UiEvent.Release(1, 680, 270))[0].Hit.Action == 0, "invalid batch changed capture");

        Require(ui.Focus(1) == UiStatus.Ok, "text focus failed");
        var keyboard = ui.ReadControl().Keyboard;
        Require(keyboard is { Requested: true, Row: 1, Token: > 0 } &&
                keyboard.Area == new UiRect(80, 90, 300, 60), "keyboard target");
        var composition = ui.Process(UiEvent.Composition(keyboard.Token, "拼音"), UiEvent.Key(UiKey.Enter));
        Require(composition.All(r => r.Status == UiStatus.Ok && r.Hit.Action == 0), "unintended IME submission");
        Show(main, font: 21);
        var edit = ui.ReadControl(1);
        Require(edit.Keyboard.Token == keyboard.Token && edit.Text == "" && edit.Preedit == "拼音",
                "theme committed or lost composition");
        var committed = ui.Process(UiEvent.Commit(keyboard.Token, "剑🧭"), UiEvent.Commit(keyboard.Token, "重复"),
                                   UiEvent.Key(UiKey.Backspace));
        edit = ui.ReadControl(1);
        Require(committed[0].Status == UiStatus.Ok && committed[1].Status == UiStatus.Stale &&
                committed[2].Status == UiStatus.Ok && edit.Text == "剑" && edit.Preedit == "",
                "stale token, surrogate pair or partial batch failure");

        var cancel = ui.Process(UiEvent.Composition(edit.Keyboard.Token, "未提交"),
                                UiEvent.Cancel(edit.Keyboard.Token));
        Require(cancel.All(r => r.Status == UiStatus.Ok) && ui.ReadControl(1) is { Text: "剑", Preedit: "" },
                "cancel changed committed data");
        var token = ui.ReadControl().Keyboard.Token;
        var lost = ui.Process(UiEvent.Blur(), UiEvent.Commit(token, "过期"));
        Require(!ui.ReadControl().Keyboard.Requested && lost[1].Status == UiStatus.Stale,
                "late commit after focus loss");

        var press = ui.Process(UiEvent.Press(2, 40, 235), UiEvent.RequestImage(3));
        var old = press[1].Ticket;
        var pending = ui.ReadControl(3).Image;
        Require(press[0].Hit is { Row: 3, Action: 0 } && old.Row == 3 && old.Key == First &&
                pending.State == UiImageState.Pending, "list key, capture or pending image");
        first += 999997;
        Show(main, visible: false);
        Require(ui.ReadControl(3).Image == pending && ui.Shown!.Rows[3].Payload == First,
                "failed presentation published list reuse");
        Show(main);
        var replacement = ui.ReadControl(3).Image;
        Require(replacement.Key == first && replacement.Generation != pending.Generation &&
                replacement.State == UiImageState.Empty, "slot reuse did not rotate the image identity");
        var late = ui.Process(UiEvent.ResolveImage(old, 77), UiEvent.Release(2, 40, 235), UiEvent.RequestImage(3));
        Require(late[0].Status == UiStatus.Stale && late[1].Hit.Action == 0 &&
                late[2].Status == UiStatus.Ok && late[2].Ticket.Key == first && Calls.Count == 0,
                "late image or release reached a new list item");
        var failed = ui.Process(UiEvent.ResolveImage(late[2].Ticket, 0));
        Require(failed[0].Status == UiStatus.MissingResource && ui.ReadControl(3).Image.State == UiImageState.Failed,
                "missing image accepted");
        var ticket = ui.Process(UiEvent.RequestImage(3))[0].Ticket;
        using (var other = new UiSession())
        {
            var same = other.Prepare(main, Panel, new UiFrame(41, 1, 1, 1, 960, 540),
                [new(25, Payload: first), new(26, Payload: first + 1), new(27, Payload: first + 2)], actions);
            Require(other.Present(same, 1, true) == UiStatus.Ok && other.Focus(1) == UiStatus.Ok,
                    "parallel window setup");
            var foreign = other.Process(UiEvent.RequestImage(3), UiEvent.ResolveImage(ticket, 78),
                                        UiEvent.Commit(keyboard.Token, "串窗"));
            Require(foreign[0].Ticket.Token != ticket.Token && foreign[1].Status == UiStatus.Stale &&
                    foreign[2].Status == UiStatus.Stale && other.ReadControl(3).Image.State == UiImageState.Pending,
                    "ticket or IME token changed another window");
        }
        var restored = ui.Process(UiEvent.ResolveImage(ticket, First), UiEvent.ResolveImage(ticket, 99),
                                  UiEvent.ScrollTo(2, 60));
        Require(restored[0].Status == UiStatus.Ok && restored[1].Status == UiStatus.Stale &&
                restored[2].Status == UiStatus.Ok && ui.ReadControl(3).Image is
                    { State: UiImageState.Ready, Resource: First }, "retry or duplicate resolution");
        Require(ui.HitTest(40, 235).Row == 3 && ui.ReadControl(2).Offset == 0, "scroll visible before presentation");
        Show(main, visible: false);
        Require(ui.HitTest(40, 235).Row == 3 && ui.ReadControl(2).Offset == 0, "failed presentation scrolled");
        ui.Process(UiEvent.ScrollTo(2, 60));
        var scrolled = Show(main);
        Require(ui.HitTest(40, 235).Row == 4 && ui.ReadControl(2).Offset == 60 &&
                scrolled.Rows[4].Transform.M12 == 210 && ui.HitTest(40, 330).Input == UiInput.Pass,
                "shown scroll, transform and clip diverged");
        var buy = ui.Process(UiEvent.Press(3, 40, 235), UiEvent.Release(3, 40, 235), UiEvent.Release(3, 40, 235));
        Require(buy[1].Hit.Action == First + 1 && buy[2].Hit.Action == 0 && Calls.SequenceEqual([26UL]),
                "reused row action count");

        ui.Process(UiEvent.Press(4, 680, 270));
        Show(modal);
        var blocked = ui.Process(UiEvent.Release(4, 680, 270));
        Require(blocked[0].Hit.Action == 0 && ui.Focus(0) == UiStatus.Unavailable &&
                ui.HitTest(40, 235).Input == UiInput.Block, "modal let input through");
        Require(ui.Focus(7) == UiStatus.Ok, "modal text focus");
        var composing = ui.ReadControl().Keyboard.Token;
        var escape = ui.Process(UiEvent.Composition(composing, "候选"), UiEvent.Key(UiKey.Escape));
        Require(escape[1].Hit.Action == 0 && ui.ReadControl(7).Preedit == "" && Calls.Count == 1,
                "composition cancelled the modal");
        var close = ui.Process(UiEvent.Key(UiKey.Escape))[0];
        Require(close.Hit.Action == First + 2 && Calls.SequenceEqual([26UL, 30UL]), "modal dismissal");
        ui.Process(UiEvent.Press(5, 680, 270));
        Show(main);
        Require(ui.Focused == 0 && ui.Process(UiEvent.Release(5, 680, 270))[0].Hit.Action == 0 &&
                Calls.Count == 2, "release passed through the closed popup");
        ui.Process(UiEvent.Press(6, 680, 270));
        Show(main, enabled: false);
        Require(ui.Process(UiEvent.Release(6, 680, 270))[0].Hit.Action == 0 &&
                ui.HitTest(680, 270).Input == UiInput.Block && Calls.Count == 2, "disabled action fired");
        Show(main);
        var focusLoss = ui.Process(UiEvent.Press(7, 680, 270), UiEvent.Blur(), UiEvent.Release(7, 680, 270));
        Require(focusLoss[2].Hit.Action == 0 && Calls.Count == 2, "focus loss left capture alive");
        var click = ui.Process(UiEvent.Press(8, 680, 270), UiEvent.Release(8, 680, 270), UiEvent.Release(8, 680, 270));
        Require(click[1].Hit.Action == First && click[2].Hit.Action == 0 && Calls.SequenceEqual([26UL, 30UL, 17UL]),
                "fresh click did not dispatch exactly once");

        retire = true;
        var last = ui.Process(UiEvent.Key(UiKey.Enter), UiEvent.Key(UiKey.Enter));
        Require(last[0].Hit.Action == First && last[1].Status == UiStatus.Stale && last[1].Hit.Action == 0 &&
                !ui.InvokeAt(680, 270) && Calls.SequenceEqual([26UL, 30UL, 17UL, 17UL]),
                "callback rebound a retired action");
        Console.WriteLine(JsonSerializer.Serialize(new
        {
            checks, calls = Calls, rejected = Rejected, keyboard.Area, edit.Text, first,
            late = late[0].Status.ToString(), replaced = replacement.Generation != pending.Generation,
            scroll = scrolled.Rows[4].Transform.M12, version, runtime = Environment.Version.ToString()
        }));
    }
}
