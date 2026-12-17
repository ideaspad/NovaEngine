'use strict';
// Offline wasm32 .nvprog builder for P0-5 Tier B (C40-NoFusion-Oz dynamic restore).
// Compiles rules_a_dyn.das -> A.nvprog, rules_b_dyn.das -> B.nvprog, and 4 negative fixtures.
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { performance } = require('node:perf_hooks');

function sha256(buf) {
  return crypto.createHash('sha256').update(buf).digest('hex');
}

function readCString(heapU8, ptr) {
  let end = ptr;
  while (heapU8[end] !== 0) {
    ++end;
  }
  return Buffer.from(heapU8.subarray(ptr, end)).toString('utf8');
}

async function serializeOne(factory, wasmPath, jsPath, scriptName, sourceBuf, alterModuleHash) {
  const inst = await factory({
    locateFile: (p) => (p.endsWith('.wasm') ? wasmPath : path.join(path.dirname(jsPath), p)),
    print: () => {},
    printErr: () => {},
  });
  const nameBuf = Buffer.from(scriptName + '\0', 'utf8');
  const namePtr = inst._nova_writer_alloc(nameBuf.length) >>> 0;
  const srcPtr = inst._nova_writer_alloc(sourceBuf.length + 1) >>> 0;
  if (!namePtr || !srcPtr) {
    throw new Error('nova_writer_alloc failed');
  }
  try {
    inst.HEAPU8.set(nameBuf, namePtr);
    inst.HEAPU8.set(sourceBuf, srcPtr);
    inst.HEAPU8[srcPtr + sourceBuf.length] = 0;

    const t0 = performance.now();
    const rc = inst._nova_writer_serialize(namePtr, srcPtr, sourceBuf.length, alterModuleHash ? 1 : 0);
    const dt = performance.now() - t0;
    if (rc !== 0) {
      const errPtr = inst._nova_writer_get_error() >>> 0;
      const errMsg = errPtr ? readCString(inst.HEAPU8, errPtr) : '';
      throw new Error(`serialize ${scriptName} failed rc=${rc} alter=${alterModuleHash}: ${errMsg}`);
    }
    const ptr = inst._nova_writer_get_ptr() >>> 0;
    const len = inst._nova_writer_get_len() >>> 0;
    const payloadLen = inst._nova_writer_get_payload_len() >>> 0;
    const bytes = Buffer.from(inst.HEAPU8.subarray(ptr, ptr + len));
    inst._nova_writer_release();
    return {
      bytes,
      envelopeBytes: len,
      payloadBytes: payloadLen,
      serializeMs: Number(dt.toFixed(3)),
    };
  } finally {
    inst._nova_writer_free(namePtr);
    inst._nova_writer_free(srcPtr);
  }
}

async function main() {
  const [writerJs, writerWasm, rulesAPath, rulesBPath, outDir] = process.argv.slice(2).map((p) => path.resolve(p));
  if (!writerJs || !writerWasm || !rulesAPath || !rulesBPath || !outDir) {
    throw new Error('Usage: node build_nvprog.cjs <writer.js> <writer.wasm> <rules_a_dyn.das> <rules_b_dyn.das> <out_dir>');
  }
  fs.mkdirSync(outDir, { recursive: true });
  const factory = require(writerJs);

  const aRes = await serializeOne(factory, writerWasm, writerJs, 'rules_a_dyn.das', fs.readFileSync(rulesAPath), false);
  const bRes = await serializeOne(factory, writerWasm, writerJs, 'rules_b_dyn.das', fs.readFileSync(rulesBPath), false);
  const alteredRes = await serializeOne(factory, writerWasm, writerJs, 'rules_b_dyn.das', fs.readFileSync(rulesBPath), true);

  // Negative fixtures:
  const badMagic = Buffer.from(bRes.bytes);
  badMagic[0] ^= 0x01; // -> -60 kScriptBadMagic

  const corruptPayload = Buffer.from(bRes.bytes);
  corruptPayload[64 + Math.min(16, corruptPayload.length - 65)] ^= 0x55; // -> -66 kScriptCorruptPayload

  const badBinding = Buffer.from(bRes.bytes);
  badBinding[32] ^= 0x01; // -> -65 kScriptBindingMismatch

  const artifacts = {
    'A.nvprog': aRes.bytes,
    'B.nvprog': bRes.bytes,
    'bad_magic.nvprog': badMagic,
    'corrupt_payload.nvprog': corruptPayload,
    'bad_binding.nvprog': badBinding,
    'altered_modhash.nvprog': alteredRes.bytes,
  };

  const files = {};
  for (const [name, buf] of Object.entries(artifacts)) {
    const dest = path.join(outDir, name);
    fs.writeFileSync(dest, buf);
    files[name] = { bytes: buf.length, sha256: sha256(buf) };
  }

  console.log(JSON.stringify({
    status: 'ok',
    aSerializeMs: aRes.serializeMs,
    bSerializeMs: bRes.serializeMs,
    files,
  }, null, 2));
}

main().catch((err) => {
  console.error(err && err.stack ? err.stack : String(err));
  process.exit(1);
});
