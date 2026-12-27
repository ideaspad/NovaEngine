"""Exercise the actual in-page observer at the final frame and exit. No WebGL hardware is emulated."""
import argparse
from pathlib import Path
import subprocess

from web import OBSERVE


# Keep the host logic under test in web.py. These objects only model identity,
# dimensions and scheduling, not rendering or the browser's event loop.
HARNESS = r"""
const assert = require('node:assert/strict');
function exercise(change, expected) {
    const callbacks = [];
    const raf = cb => callbacks.push(cb);
    const window = {requestAnimationFrame: raf};
    let exiting = false, delivered = 0, reads = 0, unrelated = 0;
    const canvas = {width:64, height:32, isConnected:true};
    let element = canvas;
    const document = {querySelector: name => element};
    class WebGL2RenderingContext {}
    const context = Object.assign(new WebGL2RenderingContext(), {
        canvas, drawingBufferWidth:64, drawingBufferHeight:32, isContextLost() { return false; }
    });
    const receipt = {contexts: [{width:64, height:32}]};
    const plan = {files:{}};
    const getContext = canvas.getContext = () => { ++reads; return context; };
    const client = {canvas, gl:context};
    const options = {canvas, novaSurfaceClient:client, onExit(code) {
        assert.equal(code, 0);
        exiting = true;
        ++delivered;
    }};
    /*OBSERVER*/
    canvas.getContext('webgl2');
    function lastFrame() {
        // The backend has finished rendering but has not entered onExit.
        switch (change) {
            case 'detached': canvas.isConnected = false; break;
            case 'dom': element = {...canvas}; break;
            case 'options': options.canvas = {...canvas}; break;
            case 'client': client.canvas = {...canvas}; break;
            case 'client-context': client.gl = {...context}; break;
            case 'lost': context.isContextLost = () => true; break;
            case 'context-canvas': context.canvas = {...canvas}; break;
            case 'size': canvas.width = 96; break;
            case 'buffer': context.drawingBufferHeight = 31; break;
            case 'last-sample': receipt.contexts[0].width = 96; break;
            case 'released': client.gl = null; break;
            case 'throws': context.isContextLost = () => { throw Error('torn down'); }; break;
        }
        const before = reads;
        options.onExit(0);
        assert.equal(reads, before, 'teardown must not create a context');
    }
    let final = false;
    function runnerCallback() {
        if (final) {
            if (change === 'temporary') element = canvas;
            lastFrame();
        } else {
            final = true;
            if (change === 'temporary') element = {...canvas};
            window.requestAnimationFrame(runnerCallback);
        }
    }
    enterSurface(() => {
        window.requestAnimationFrame(runnerCallback);
        window.requestAnimationFrame(() => { ++unrelated; });
    });
    assert.equal(window.requestAnimationFrame, raf);
    callbacks.shift()(1);
    callbacks.shift()(2);
    const last = callbacks.shift();
    last(3);
    last(4); // Late dispatch after exit.
    assert.equal(window.requestAnimationFrame, raf);
    assert.equal(unrelated, 1);
    assert.equal(delivered, 1);
    assert.equal(receipt.surfaceFrames, 2);
    assert.equal(receipt.sameContext, expected, change);
}
const invalid = ['detached','dom','options','client','client-context','lost','context-canvas',
                 'size','buffer','last-sample','released','throws','temporary'];
for (const change of invalid) {
    exercise(change, false);
    exercise('unchanged', true);
}
console.log('surface observer: %d changes rejected and restored', invalid.length);
"""


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--node", type=Path, required=True)
    args = parser.parse_args()
    subprocess.run([args.node.resolve(strict=True), "-"], check=True, timeout=30,
                   input=HARNESS.replace("/*OBSERVER*/", OBSERVE), text=True, encoding="utf-8")

