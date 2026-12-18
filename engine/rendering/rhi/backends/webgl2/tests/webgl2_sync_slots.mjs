// Node regression for the EM_JS fence ownership protocol. No browser or GPU.
// This checks slot and error handling, not GPU completion or rendering.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';

const source = readFileSync(new URL('../webgl2_device.cpp', import.meta.url), 'utf8');
const header = readFileSync(new URL('../webgl2_internal.hpp', import.meta.url), 'utf8');
const capacity = Number(header.match(/kMaxWebGL2InFlightSyncs = (\d+)u;/)?.[1]);
assert.equal(capacity, 256);
const signature = /EM_JS\(uint32_t, NovaGlSync, \([^)]*\), (\{[\s\S]*?\n\})\);/.exec(source);
assert.ok(signature);
const sandbox = { GL: Object.freeze({ get currentContext() { return sandbox.owner; } }) };
const call = vm.runInNewContext('(function NovaGlSync(handle, op, slot, capacity) ' + signature[1] + ')', sandbox);
function device(handle) {
  const live = new Set();
  const ctx = {
    live, fault: '', status: 0x911b, invalid: 0,
    fenceSync(condition, flags) {
      if (condition !== 0x9117 || flags !== 0) ++this.invalid;
      if (this.fault === 'create') throw Error('creation');
      if (this.fault === 'null') return null;
      const fence = {};
      live.add(fence);
      return fence;
    },
    flush() { if (this.fault === 'flush') throw Error('flush'); },
    clientWaitSync(fence, flags, timeout) {
      if (!live.has(fence) || flags || timeout !== 0) ++this.invalid;
      if (this.fault === 'poll') throw Error('wait');
      return this.status;
    },
    deleteSync(fence) {
      if (this.fault === 'delete') throw Error('release');
      if (!live.delete(fence)) ++this.invalid;
    },
  };
  return {
    ctx, handle,
    activate() { sandbox.owner = { handle }; sandbox.GLctx = ctx; },
    create: () => call(handle, 0, 0, capacity),
    poll: id => call(handle, 1, id, capacity),
    release: id => call(handle, 2, id, capacity),
    forget: () => call(handle, 3, 0, capacity),
  };
}
const a = device(17);
const b = device(23);
a.activate();
for (let i = 0; i < 70000; ++i) {
  const id = a.create();
  assert.equal(id, i % capacity + 1);
  a.ctx.status = 0x911b;
  assert.equal(a.poll(id), 0x911b);
  a.ctx.status = i % 2 ? 0x911a : 0x911c;
  assert.equal(a.poll(id), a.ctx.status);
  assert.equal(a.release(id), 1);
}
assert.equal(a.ctx.live.size, 0);
assert.equal(call.owners.size, 1);
assert.equal(call.owners.get(a.handle).slots.length, capacity);
assert.ok(call.owners.get(a.handle).slots.every(v => v === null));
for (const fault of ['create', 'null', 'flush']) {
  a.ctx.fault = fault;
  assert.equal(a.create(), 0);
  assert.equal(a.ctx.live.size, 0);
}
a.ctx.fault = '';
const ids = Array.from({length: capacity}, a.create);
assert.equal(new Set(ids).size, capacity);
assert.equal(a.create(), 0);
assert.equal(a.ctx.live.size, capacity);
b.activate();
assert.equal(a.create(), 0);
const bId = b.create();
assert.equal(bId, 1);
assert.equal(call.owners.size, 2);
for (const id of ids) assert.equal(a.release(id), 1);
assert.equal(a.release(ids[0]), 0);
assert.equal(a.ctx.live.size, 0);
assert.equal(b.ctx.live.size, 1);
assert.equal(a.forget(), 1);
assert.equal(call.owners.size, 1);
b.ctx.fault = 'poll';
assert.equal(b.poll(bId), 0);
b.ctx.fault = 'delete';
assert.equal(b.release(bId), 0);
b.ctx.fault = '';
assert.equal(b.release(bId), 1);
assert.equal(b.ctx.live.size, 0);
assert.equal(b.create(), 2);
b.ctx.live.clear(); // device loss invalidates all outstanding driver objects
assert.equal(b.forget(), 1);
assert.equal(b.poll(2), 0);
assert.equal(call.owners.size, 0);
const restored = device(b.handle);
restored.activate();
assert.equal(restored.create(), 1);
assert.equal(restored.release(1), 1);
assert.equal(restored.forget(), 1);
assert.equal(call.owners.size, 0);
assert.equal(a.ctx.invalid + b.ctx.invalid + restored.ctx.invalid, 0);
console.log('PASS 70000 cycles, 256 slots, 2 contexts, restore, faults, no live references');
