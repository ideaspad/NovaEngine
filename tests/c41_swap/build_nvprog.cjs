'use strict';
// Offline wasm32 .nvprog builder for tests/c41_swap.
// Usage:
//   node build_nvprog.cjs <writer.js> <writer.wasm> <game_b.das> <out_bundle_dir> <lock.json>
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { performance } = require('node:perf_hooks');

function sha256(buf) {
  return crypto.createHash('sha256').update(buf).digest('hex');
}

function combineU64Hex(lo, hi) {
  const value = (BigInt(hi >>> 0) << 32n) | BigInt(lo >>> 0);
  return '0x' + value.toString(16).padStart(16, '0');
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
    const rc = inst._nova_writer_serialize_script(namePtr, srcPtr, sourceBuf.length, alterModuleHash ? 1 : 0);
    const dt = performance.now() - t0;
    if (rc !== 0) {
      const errPtr = inst._nova_writer_get_error() >>> 0;
      const errMsg = errPtr ? readCString(inst.HEAPU8, errPtr) : '';
      throw new Error(`serialize failed rc=${rc} alter=${alterModuleHash}: ${errMsg}`);
    }

    const ptr = inst._nova_writer_get_ptr() >>> 0;
    const len = inst._nova_writer_get_len() >>> 0;
    const payloadLen = inst._nova_writer_get_payload_len() >>> 0;
    const serializerVersion = inst._nova_writer_get_serializer_version() >>> 0;
    const bindingDigest = combineU64Hex(
      inst._nova_writer_get_binding_digest_lo(),
      inst._nova_writer_get_binding_digest_hi(),
    );
    const layoutDigest = combineU64Hex(
      inst._nova_writer_get_layout_digest_lo(),
      inst._nova_writer_get_layout_digest_hi(),
    );
    const bytes = Buffer.from(inst.HEAPU8.subarray(ptr, ptr + len));
    inst._nova_writer_release();

    return {
      bytes,
      envelopeBytes: len,
      payloadBytes: payloadLen,
      dasSerializerVersion: serializerVersion,
      bindingDigest,
      layoutDigest,
      serializeMs: Number(dt.toFixed(3)),
    };
  } finally {
    inst._nova_writer_free(namePtr);
    inst._nova_writer_free(srcPtr);
  }
}

async function main() {
  const [writerJs, writerWasm, scriptPath, outDir, lockPath] = process.argv.slice(2).map((p) => path.resolve(p));
  if (!writerJs || !writerWasm || !scriptPath || !outDir || !lockPath) {
    throw new Error('Usage: node build_nvprog.cjs <writer.js> <writer.wasm> <game_b.das> <out_dir> <lock.json>');
  }

  fs.mkdirSync(outDir, { recursive: true });
  const factory = require(writerJs);
  const sourceBuf = fs.readFileSync(scriptPath);
  const lock = JSON.parse(fs.readFileSync(lockPath, 'utf8'));

  const valid = await serializeOne(factory, writerWasm, writerJs, 'game_b.das', sourceBuf, false);
  const altered = await serializeOne(factory, writerWasm, writerJs, 'game_b.das', sourceBuf, true);

  // Negative 1: Corrupted envelope payload (breaks FNV-1a 64 checksum -> C41 returns -66 kCorruptPayload).
  const badEnvelope = Buffer.from(valid.bytes);
  badEnvelope[64 + Math.min(16, badEnvelope.length - 65)] ^= 0x55;

  // Negative 2: Corrupted envelope magic header (breaks NVPROG01 -> C41 returns -60 kBadEnvelopeMagic).
  const badMagic = Buffer.from(valid.bytes);
  badMagic[0] ^= 0x01;

  // Negative 3: Wrong binding digest in envelope header (offset 32..39 -> C41 returns -65 kBindingDigestMismatch).
  const badBinding = Buffer.from(valid.bytes);
  badBinding[32] ^= 0x01;

  const artifacts = {
    'B.nvprog': valid.bytes,
    'B_bad_envelope.nvprog': badEnvelope,
    'B_bad_magic.nvprog': badMagic,
    'B_bad_binding.nvprog': badBinding,
    'B_altered_modhash.nvprog': altered.bytes,
  };

  const fileMeta = {};
  for (const [name, buf] of Object.entries(artifacts)) {
    const dest = path.join(outDir, name);
    fs.writeFileSync(dest, buf);
    fileMeta[name] = { bytes: buf.length, sha256: sha256(buf) };
  }

  const manifest = {
    name: 'B',
    title: '反冲蓄力',
    binding: lock.binding,
    sourceSha256: sha256(sourceBuf),
    nvprogSha256: fileMeta['B.nvprog'].sha256,
    button: '蓄力',
    hudTemplate: '充能 %d',
  };
  const manifestBuf = Buffer.from(JSON.stringify(manifest, null, 2) + '\n', 'utf8');
  fs.writeFileSync(path.join(outDir, 'B.json'), manifestBuf);
  fileMeta['B.json'] = { bytes: manifestBuf.length, sha256: sha256(manifestBuf) };

  process.stdout.write(JSON.stringify({
    status: 'ok',
    targetPointerSize: 4,
    dasSerializerVersion: valid.dasSerializerVersion,
    bindingDigest: valid.bindingDigest,
    layoutDigest: valid.layoutDigest,
    validEnvelopeBytes: valid.envelopeBytes,
    validPayloadBytes: valid.payloadBytes,
    serializeValidMs: valid.serializeMs,
    serializeAlteredMs: altered.serializeMs,
    sourceSha256: sha256(sourceBuf),
    files: fileMeta,
  }, null, 2));
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
