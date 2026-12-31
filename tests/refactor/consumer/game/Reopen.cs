#if !NOVA_PACK_ONLY
#nullable enable

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Threading;
using Nova.Assets;
using Nova.Composition;
using Nova.Ui;

internal static partial class Play
{
    private const uint OpenAgain = 117; // F6

    internal sealed partial class Session
    {
        // The window stays open across rounds. Each round has its own source
        // reader, world, panel, callbacks, request state and effect players.
        internal sealed class Preview : IDisposable
        {
            private readonly string project;
            private readonly Display display;
            internal Session Active { get; private set; }
            internal Panel Panel => Active.surface;
            internal string[] LastReads { get; private set; }
            internal AssetFault? Error { get; private set; }

            internal Preview(string project, Display display, PreviewLoader loader, PreviewSnapshot initial)
            {
                this.project = project;
                this.display = display;
                Active = new Session(loader, initial, display);
                try
                {
                    display.Stage(Active.image);
                    loader.Verify(initial);
                    LastReads = loader.Reads;
                }
                catch
                {
                    Active.Dispose();
                    throw;
                }
            }

            public void Dispose() => Active.Dispose();

            private (Paint Paint, Receipt Receipt) KeepPrevious(AssetFault error, bool capture)
            {
                display.Discard();
                Error = error;
                if (!capture) Console.Error.WriteLine(error);
                Active.feedback = "重开失败，保留原有进度";
                return playing && !capture ? DrawActive(0) : Active.DrawFrame(Panel, 0, capture);
            }

            // Only the local developer window and its fixed input test dispatch
            // F6. F5 still follows the scoped Scene transaction in Refresh.
            internal (Paint Paint, Receipt Receipt) Reopen(CounterInput input, bool capture)
            {
                if (input.Message != KeyDown || input.Key != OpenAgain)
                    throw new ArgumentException("Expected an F6 key press.", nameof(input));
                Active.pressed = Active.hover = 0;
                Error = null;
                PreviewLoader? loader = null;
                Session? next = null;
                try
                {
                    Paint paint;
                    PaintQuad[] commands;
                    try
                    {
                        loader = new PreviewLoader(project);
                        var initial = loader.Prepare();
                        next = new Session(loader, initial, display) { feedback = "已重开工程，领取进度已重置" };
                        paint = next.PrepareFrame(next.surface, 0);
                        CheckCaptions(paint);
                        commands = next.art.Compose(paint, next.shop, next.mode, 0, 0, next.feedback);
                        display.Stage(next.image);
                        // Recheck the exact bytes after layout, glyphs and texture setup.
                        loader.Verify(initial);
                    }
                    catch (AssetFault error)
                    {
                        return KeepPrevious(error, capture);
                    }
                    catch (Exception e) when (e is ArgumentException or InvalidOperationException or InvalidDataException
                                             or NotSupportedException or OverflowException or KeyNotFoundException)
                    {
                        // The sample also imposes presentation constraints beyond
                        // source validation (one-line captions and a single emitter).
                        if (!capture) Console.Error.WriteLine(e);
                        return KeepPrevious(new AssetFault("preview_unavailable", "nova.project.json"), capture);
                    }

                    // A displayed frame is irreversible. Never turn a later
                    // diagnostic/readback failure into a false rollback.
                    Receipt receipt;
                    try
                    {
                        receipt = playing && !capture ? SubmitVisible(commands, next.current)
                                                      : display.Draw(commands, capture);
                    }
                    catch (AssetFault error)
                    {
                        // Source changed after preparation and before retry.
                        return KeepPrevious(error, capture);
                    }
                    if (receipt.Presented != 1)
                    {
                        next.FinishFrame(next.surface, paint, receipt);
                        display.Discard();
                        throw new InvalidOperationException($"Unexpected reopen receipt {receipt}");
                    }

                    using var previous = Active;
                    Active = next;
                    next = null;
                    Active.FinishFrame(Panel, paint, receipt);
                    CheckDraw(receipt, commands.Length, capture);
                    return (paint, receipt);
                }
                finally
                {
                    next?.Dispose();
                    LastReads = loader?.Reads ?? [];
                }
            }

            private static void CheckCaptions(Paint paint)
            {
                for (int i = 0; i < paint.Layout.Rows.Count; ++i)
                {
                    if (paint.Layout.Rows[i].Kind != UiKind.Text) continue;
                    var origin = paint.Layout.Origins[i];
                    if (string.IsNullOrWhiteSpace(origin.Text))
                        throw new AssetFault("empty_caption", origin.File, origin.Path + "/text");
                }
            }

            private const uint Occluded = 5, Minimized = 6;
            private sealed class WindowClosed : OperationCanceledException { }
            private bool playing;
            private bool waited;

            private static bool CanWait(Receipt receipt, int count) =>
                receipt.Status switch
                {
                    Occluded => receipt is { Submitted: 1, Presented: 0, Readback: 0, Frame: > 0,
                        Device: > 0, Epoch: > 0, Completion: > 0, DrawCalls: > 0 } && receipt.Records == count,
                    Minimized => (receipt with { Status = 0, BeginQpc = 0, EndQpc = 0 }) == default,
                    _ => false
                };

            // There is no published hit map for this frame yet. Pump the owner
            // window while it is unavailable, but never queue a game action.
            private void Pause(int milliseconds)
            {
                long start = Stopwatch.GetTimestamp();
                for (int burst = 0; ; ++burst)
                {
                    var input = display.Next();
                    if (display.Closed || input.Message == 16 ||
                        (input.Message == KeyDown && input.Key == Escape))
                        throw new WindowClosed();
                    if (input.Message == 0)
                    {
                        if (Stopwatch.GetElapsedTime(start).TotalMilliseconds >= milliseconds) return;
                        Thread.Sleep(10);
                    }
                    else if (burst % 32 == 31) Thread.Sleep(1);
                }
            }

            // Revalidate the complete, still-unpublished project. An isolated
            // read avoids growing the loader's diagnostic log during a long wait.
            private void CheckUnpublished(PreviewSnapshot candidate)
            {
                var files = new SourceStore(project).Capture();
                if (files.Count != candidate.Hashes.Count)
                    throw new AssetFault("source_changed", "nova.project.json");
                foreach (var (name, bytes) in files)
                    if (!candidate.Hashes.ContainsKey(name) || !bytes.Span.SequenceEqual(candidate.Read(name).Span))
                        throw new AssetFault("source_changed", name);
            }

            private Receipt SubmitVisible(PaintQuad[] commands, PreviewSnapshot? candidate = null)
            {
                var receipt = display.Draw(commands, false);
                if (!CanWait(receipt, commands.Length)) return receipt;

                Console.Error.WriteLine($"等待窗口恢复，暂停游戏输入。{receipt}");
                Active.pressed = Active.hover = 0;
                waited = true;
                int delay = 80;
                do
                {
                    Pause(delay);
                    delay = Math.Min(500, delay * 2);
                    if (candidate != null) CheckUnpublished(candidate);
                    // Fresh submission, identical paint and staged image. Redraw
                    // would select the last shown frame, possibly another game.
                    receipt = display.Draw(commands, false);
                } while (CanWait(receipt, commands.Length));
                return receipt;
            }

            private (Paint Paint, Receipt Receipt) DrawActive(uint elapsedUs, bool opening = false)
            {
                var state = Active;
                var paint = state.PrepareFrame(Panel, elapsedUs);
                ulong pointer = state.hover | state.pressed;
                var commands = state.art.Compose(paint, state.shop, state.mode,
                                                 state.hover, state.pressed, state.feedback);
                var receipt = SubmitVisible(commands, opening ? state.current : null);
                state.FinishFrame(Panel, paint, receipt);
                CheckDraw(receipt, commands.Length, false);
                // The recovered image might still depict a press that was
                // cancelled during the pause. Clear it before accepting input.
                if (pointer != 0 && (state.hover | state.pressed) == 0)
                    return DrawActive(0);
                return (paint, receipt);
            }

            internal void Interact()
            {
                playing = true;
                try { RunWindow(); }
                catch (WindowClosed) { } // Esc or WM_CLOSE during a presentation wait.
                finally { playing = false; }
            }

            private long ResumeClock(long tick)
            {
                if (!waited) return tick;
                // Messages can arrive inside the final file check and native
                // draw. Drain only after publication so even an immediate Esc
                // cannot cancel an image that was already presented.
                Pause(0);
                waited = false;
                return Stopwatch.GetTimestamp();
            }

            private void RunWindow()
            {
                DrawActive(0, opening: true);
                long last = ResumeClock(Stopwatch.GetTimestamp());
                while (!display.Closed)
                {
                    var input = display.Next();
                    if (input.Message == KeyDown && input.Key == OpenAgain)
                    {
                        Reopen(input, false);
                        last = ResumeClock(Stopwatch.GetTimestamp());
                        continue;
                    }
                    if (!Active.Input(Panel, input)) break;
                    long now = Stopwatch.GetTimestamp();
                    double us = Stopwatch.GetElapsedTime(last, now).TotalMicroseconds;
                    if (Active.dirty || (Active.live != 0 && us >= 16_000))
                    {
                        DrawActive(Active.live == 0 ? 0 : (uint)Math.Min(500_000, us));
                        last = ResumeClock(now);
                    }
                    else if (input.Message == 0)
                    {
                        Thread.Sleep(Active.live == 0 ? 15 : 1);
                    }
                }
            }
        }
    }
}
#endif
