"""Drive the real host result adapter and browser probe with deterministic frame outcomes."""
from pathlib import Path
import subprocess
import sys
import unittest

sys.dont_write_bytecode = True

FOLDER = Path(__file__).resolve().parent
HOST_TEXT = (FOLDER.parents[1] / "templates/web/runtime2d_host.js.tmpl").read_text(encoding="utf8")
PROBE_TEXT = (FOLDER / "probe.html").read_text(encoding="utf8")


def _region(text: str, start: str, end: str) -> str:
    pos = text.index(start)
    return text[pos:text.index(end, pos)]


def _run_node(script: str) -> None:
    subprocess.run(
        ["node", "-"],
        input=script,
        text=True,
        encoding="utf8",
        check=True,
        shell=False,
        timeout=15,
    )


class ProbeBackpressureTest(unittest.TestCase):
    def _probe_preamble(self) -> str:
        return "\n".join((
            "'use strict';",
            _region(HOST_TEXT, "function finishFrame(", "// This is the only path"),
            _region(PROBE_TEXT, "function expect(", "async function check("),
            _region(PROBE_TEXT, "function point(", "function keyboard("),
            _region(PROBE_TEXT, "async function frameOnce(", "async function pixels("),
        ))

    def test_retry_only_busy_without_replaying_a_step(self):
        script = "\n".join((
            self._probe_preamble(),
            """
const assert = require('node:assert/strict');
let gpuBackpressureFrames = 7, steps, renders, waits, results, mutate;
const mod = {_nova_r2d_last_error: () => 0, UTF8ToString: () => 'sync fault'};
function getSnapshot() {
  const s = {simTick:2, kernelTick:2, worldStateHash:'85c598de2e8dd1c0', surfaceVersion:1,
    webgl2:{isWebGL2:true, glError:0, deviceGeneration:1}, activeActorCount:1,
    primaryActorX:100, uiDrawCommands:results.length ? 0 : 1, gpuBackpressureFrames};
  if (renders) mutate(s);
  return s;
}
const nextFrame = async () => { ++waits; };
const api = {
  step() { ++steps; return finishFrame(results.shift(), 'step'); },
  render() { ++renders; return finishFrame(results.shift(), 'render'); }
};
async function run(codes, change = () => {}) {
  steps = renders = waits = 0;
  results = codes;
  mutate = change;
  const s = await stepOnce();
  point(s, 0);
  assert.equal(s.frameResultCode, 1);
  assert.equal(steps, 1);
  assert.equal(waits, renders + 1);
}
(async () => {
  await run([1]);
  assert.equal(renders, 0);
  await run([2, 2, 1]);
  assert.equal(renders, 2);
  assert.equal(gpuBackpressureFrames, 9);
  assert.equal(getSnapshot().frameResultCode, undefined);
  await assert.rejects(run([3]), /missing output/);
  await assert.rejects(run([2, 3]), /missing output/);
  await assert.rejects(run([2, 0]), /render_failed:sync fault/);
  await assert.rejects(run([1, 1]), /invalid WebGL2 frame/);
  assert.equal(renders, 0);
  await assert.rejects(run(Array(10).fill(2)), /persistent backpressure/);
  assert.equal(steps, 1);
  assert.equal(renders, 8);
  for (const field of ['simTick','kernelTick','worldStateHash','surfaceVersion']) {
    await assert.rejects(run([2, 1], s => s[field] = 99), /changed committed/);
  }
  await assert.rejects(run([2, 1], s => ++s.webgl2.deviceGeneration), /changed committed/);
  await assert.rejects(run([2, 1], s => s.webgl2.glError = 1), /invalid frame state/);
  await assert.rejects(run([2, 1], s => s.awaitingFirstFrame = true), /missing output/);
  await assert.rejects(run([2, 1], s => s.hasFatalError = true), /invalid frame state/);
  assert.equal(finishFrame(2, 'advance', {fetchSnapshot:false}), null);
  assert.equal(finishFrame(1, 'advance', {fetchSnapshot:false}), null);
})().catch(err => { console.error(err); process.exitCode = 1; });
""",
        ))
        _run_node(script)

    def test_retry_boundary_eight_busy_succeeds_ninth_fails_and_on_presented_semantics(self):
        script = "\n".join((
            self._probe_preamble(),
            """
const assert = require('node:assert/strict');
let gpuBackpressureFrames = 0, steps = 0, renders = 0, waits = 0, results = [], presentedCalls = 0;
const mod = {_nova_r2d_last_error: () => 0, UTF8ToString: () => 'fault detail'};
function getSnapshot() {
  return {
    simTick: 5, kernelTick: 5, worldStateHash: 'abc123', surfaceVersion: 2,
    webgl2: {isWebGL2: true, contextLost: false, glError: 0, deviceGeneration: 3},
    deviceLost: false, hostBlocked: false, hasFatalError: false, awaitingFirstFrame: false,
    activeActorCount: 1, primaryActorX: 100, uiDrawCommands: 1, gpuBackpressureFrames,
  };
}
const nextFrame = async () => { ++waits; };
const api = {
  step() { ++steps; return finishFrame(results.shift(), 'step', { onPresented: () => ++presentedCalls }); },
  render() { ++renders; return finishFrame(results.shift(), 'render', { onPresented: () => ++presentedCalls }); },
};
(async () => {
  // Exactly 8 busy results followed by 1 presented must succeed at retry === 8 without replaying step.
  results = Array(8).fill(2).concat([1]);
  const ok = await stepOnce();
  assert.equal(ok.frameResultCode, 1);
  assert.equal(steps, 1);
  assert.equal(renders, 8);
  assert.equal(waits, 9);
  assert.equal(gpuBackpressureFrames, 8);
  assert.equal(presentedCalls, 1);

  // 9 consecutive busy results hit retry === 8 limit and reject as persistent backpressure.
  steps = renders = waits = presentedCalls = 0;
  results = Array(9).fill(2);
  await assert.rejects(stepOnce(), /persistent backpressure/);
  assert.equal(steps, 1);
  assert.equal(renders, 8);
  assert.equal(presentedCalls, 0);

  // finishFrame onPresented and invalid result codes.
  let cb = 0;
  const bpBefore = gpuBackpressureFrames;
  assert.equal(finishFrame(3, 'advance', { fetchSnapshot: false, onPresented: () => ++cb }), null);
  assert.equal(cb, 0);
  assert.equal(gpuBackpressureFrames, bpBefore);
  assert.equal(finishFrame(2, 'advance', { fetchSnapshot: false, onPresented: () => ++cb }), null);
  assert.equal(cb, 0);
  assert.equal(gpuBackpressureFrames, bpBefore + 1);
  assert.equal(finishFrame(1, 'advance', { fetchSnapshot: false, onPresented: () => ++cb }), null);
  assert.equal(cb, 1);
  for (const bad of [0, -1, 4, NaN, undefined, null, '1']) {
    const bpSnap = gpuBackpressureFrames;
    const cbSnap = cb;
    assert.throws(
      () => finishFrame(bad, 'step', { onPresented: () => ++cb }),
      /step_failed:fault detail/
    );
    assert.equal(gpuBackpressureFrames, bpSnap);
    assert.equal(cb, cbSnap);
  }
})().catch(err => { console.error(err); process.exitCode = 1; });
""",
        ))
        _run_node(script)

    def test_invalid_frame_states_direct_render_retry_and_point_checks(self):
        script = "\n".join((
            self._probe_preamble(),
            """
const assert = require('node:assert/strict');
let gpuBackpressureFrames = 0, steps = 0, renders = 0, waits = 0, results = [], mutate = () => {};
const mod = {_nova_r2d_last_error: () => 0, UTF8ToString: () => 'render fault'};
function makeBaseSnap() {
  return {
    simTick: 10, kernelTick: 10, worldStateHash: 'deadbeef', surfaceVersion: 4,
    webgl2: {isWebGL2: true, contextLost: false, glError: 0, deviceGeneration: 2},
    deviceLost: false, hostBlocked: false, hasFatalError: false, awaitingFirstFrame: false,
    activeActorCount: 1, primaryActorX: 140.2, uiDrawCommands: 2, gpuBackpressureFrames,
  };
}
function getSnapshot() {
  const s = makeBaseSnap();
  mutate(s);
  return s;
}
const nextFrame = async () => { ++waits; };
const api = {
  step() { ++steps; return finishFrame(results.shift(), 'step'); },
  render() { ++renders; return finishFrame(results.shift(), 'render'); },
};
(async () => {
  // Invalid frame state on initial step must fail immediately with 0 render retries.
  for (const fault of [
    s => { s.webgl2.isWebGL2 = false; },
    s => { s.webgl2.contextLost = true; },
    s => { s.deviceLost = true; },
    s => { s.hostBlocked = true; },
    s => { s.hasFatalError = true; },
    s => { s.webgl2.glError = 1282; },
  ]) {
    steps = renders = waits = 0;
    results = [1];
    mutate = fault;
    await assert.rejects(stepOnce(), /invalid frame state/);
    assert.equal(steps, 1);
    assert.equal(renders, 0);
  }
  // awaitingFirstFrame=true on initial result=1 must fail as missing output without retry.
  steps = renders = waits = 0;
  results = [1];
  mutate = s => { s.awaitingFirstFrame = true; };
  await assert.rejects(stepOnce(), /missing output/);
  assert.equal(renders, 0);

  // Direct frameOnce(() => api.render()) retries busy without calling step().
  steps = renders = waits = 0;
  results = [2, 1];
  mutate = () => {};
  const rendered = await frameOnce(() => api.render());
  assert.equal(rendered.frameResultCode, 1);
  assert.equal(steps, 0);
  assert.equal(renders, 2);
  assert.equal(waits, 2);

  // Direct render retry rejects committed-frame mutation.
  steps = renders = waits = 0;
  results = [2, 1];
  mutate = s => { if (renders > 1) s.worldStateHash = 'mutated'; };
  await assert.rejects(frameOnce(() => api.render()), /changed committed/);

  // point() boundary checks (rounded actor position, zero actors, wrong position, deviceLost, zero UI).
  point(makeBaseSnap(), 1);
  assert.throws(() => point({ ...makeBaseSnap(), activeActorCount: 0 }, 1), /expected actions=1/);
  assert.throws(() => point({ ...makeBaseSnap(), primaryActorX: 100 }, 1), /expected actions=1/);
  assert.throws(() => point({ ...makeBaseSnap(), deviceLost: true }, 1), /invalid WebGL2 frame/);
  assert.throws(() => point({ ...makeBaseSnap(), uiDrawCommands: 0 }, 1), /invalid WebGL2 frame/);
})().catch(err => { console.error(err); process.exitCode = 1; });
""",
        ))
        _run_node(script)

    def test_redraw_committed_frame_first_frame_gate_and_backpressure(self):
        script = "\n".join((
            "'use strict';",
            _region(HOST_TEXT, "function redrawCommittedFrame()", "function renderFrame()"),
            """
const assert = require('node:assert/strict');
let contextLost = false;
let backgroundMask = 0;
const document = { hidden: false };
let glLost = false;
const capturedGl = { isContextLost: () => glLost };
let surfaceSyncPending = false;
let surfaceSyncOk = true;
function syncResponsiveSurface() { return surfaceSyncOk; }
let devGen = 1;
let surfVer = 1;
const currentDeviceGen = () => devGen;
const currentSurfaceVer = () => surfVer;
let redrawPending = false;
let waitFrames = 5;
let awaitingFirstFrame = true;
let lastRafMs = 1234;
let loopFaulted = false;
let renderCalls = 0;
let recoveryResets = 0;
let banners = [];
let bootReadyCalls = 0;
let startLoopCalls = 0;
let textSyncCalls = 0;
let renderHook = () => 1;
const mod = { _nova_r2d_render: () => { ++renderCalls; return renderHook(); } };
const resetRecoveryCounters = () => { ++recoveryResets; };
const setStatusBanner = (reason, msg, show) => { banners.push({ reason, msg, show }); };
const bootFrameReady = () => { ++bootReadyCalls; };
const startLoop = () => { ++startLoopCalls; };
const textInput = { sync: () => { ++textSyncCalls; } };

// Pre-render blockers must return 3 without invoking _nova_r2d_render or unlocking first frame.
contextLost = true;
assert.equal(redrawCommittedFrame(), 3);
contextLost = false;
backgroundMask = 2;
assert.equal(redrawCommittedFrame(), 3);
backgroundMask = 0;
document.hidden = true;
assert.equal(redrawCommittedFrame(), 3);
document.hidden = false;
glLost = true;
assert.equal(redrawCommittedFrame(), 3);
glLost = false;
surfaceSyncPending = true;
surfaceSyncOk = false;
assert.equal(redrawCommittedFrame(), 3);
surfaceSyncPending = false;
assert.equal(renderCalls, 0);
assert.equal(awaitingFirstFrame, true);

// Busy (2) sets redrawPending and keeps awaitingFirstFrame locked.
renderHook = () => 2;
assert.equal(redrawCommittedFrame(), 2);
assert.equal(redrawPending, true);
assert.equal(awaitingFirstFrame, true);
assert.equal(bootReadyCalls, 0);
assert.equal(textSyncCalls, 0);

// Mid-render deviceGeneration / surfaceVersion drift returns 3 and keeps gate closed.
renderHook = () => { ++devGen; return 1; };
assert.equal(redrawCommittedFrame(), 3);
assert.equal(awaitingFirstFrame, true);
renderHook = () => { ++surfVer; return 1; };
assert.equal(redrawCommittedFrame(), 3);
assert.equal(awaitingFirstFrame, true);
assert.equal(bootReadyCalls, 0);

// Clean present (1) unlocks first frame, clears redrawPending/waitFrames/lastRafMs, restarts faulted loop.
loopFaulted = true;
renderHook = () => 1;
assert.equal(redrawCommittedFrame(), 1);
assert.equal(redrawPending, false);
assert.equal(waitFrames, 0);
assert.equal(awaitingFirstFrame, false);
assert.equal(lastRafMs, null);
assert.equal(recoveryResets, 1);
assert.equal(bootReadyCalls, 1);
assert.equal(loopFaulted, false);
assert.equal(startLoopCalls, 1);
assert.equal(textSyncCalls, 1);
assert.deepEqual(banners, [{ reason: 'playing', msg: '', show: false }]);
""",
        ))
        _run_node(script)


if __name__ == "__main__":
    unittest.main()
