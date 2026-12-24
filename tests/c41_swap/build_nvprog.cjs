'use strict';
// Offline wasm32 .nvprog builder for tests/c41_swap.
// Usage:
//   node build_nvprog.cjs <writer.js> <writer.wasm> <game_b.das> <out_bundle_dir> <lock.json>
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { performance } = require('node:perf_hooks');

const ENVELOPE_HEADER_BYTES = 64;
const ENVELOPE_MAGIC = 'NVPROG01';
const MAX_PATH_LENGTH = 4096;
const MAX_ASSET_NAME_LENGTH = 256;
const MAX_SOURCE_BYTES = 1024 * 1024;
const MAX_LOCK_BYTES = 1024 * 1024;
const MAX_ENVELOPE_BYTES = 16 * 1024 * 1024;
const MAX_CSTRING_BYTES = 4096;
const MAX_BINDING_LENGTH = 512;
const SERIALIZE_TIMEOUT_MS = 30000;
const CONTROL_CHAR_RE = /[\x00-\x1f\x7f]/;
const REQUIRED_WRITER_EXPORTS = [
  '_nova_writer_alloc',
  '_nova_writer_free',
  '_nova_writer_serialize_script',
  '_nova_writer_get_ptr',
  '_nova_writer_get_len',
  '_nova_writer_get_payload_len',
  '_nova_writer_get_serializer_version',
  '_nova_writer_get_binding_digest_lo',
  '_nova_writer_get_binding_digest_hi',
  '_nova_writer_get_layout_digest_lo',
  '_nova_writer_get_layout_digest_hi',
  '_nova_writer_get_error',
  '_nova_writer_release',
];

function sha256(buf) {
  return crypto.createHash('sha256').update(buf).digest('hex');
}

function isPlainObject(value) {
  return value !== null && typeof value === 'object' && !Array.isArray(value);
}

function normalizeForCompare(targetPath) {
  const resolved = path.resolve(targetPath);
  return process.platform === 'win32' ? resolved.toLowerCase() : resolved;
}

function isSameOrInside(candidate, root) {
  const rel = path.relative(normalizeForCompare(root), normalizeForCompare(candidate));
  return rel === '' || (!rel.startsWith('..') && !path.isAbsolute(rel));
}

function assertSafeCliPath(raw, label) {
  if (typeof raw !== 'string' || raw.trim().length === 0) {
    throw new Error(`Invalid ${label}: path must be a non-empty string`);
  }
  if (raw.length > MAX_PATH_LENGTH) {
    throw new Error(`Invalid ${label}: path exceeds ${MAX_PATH_LENGTH} characters`);
  }
  if (CONTROL_CHAR_RE.test(raw)) {
    throw new Error(`Invalid ${label}: NUL or control character forbidden`);
  }
  return path.resolve(raw);
}

function assertSafeRelativeAsset(name, label) {
  if (typeof name !== 'string' || name.length === 0 || name.length > MAX_ASSET_NAME_LENGTH) {
    throw new Error(`Invalid ${label}: must be 1..${MAX_ASSET_NAME_LENGTH} characters`);
  }
  if (CONTROL_CHAR_RE.test(name)) {
    throw new Error(`Invalid ${label}: NUL or control character forbidden`);
  }
  if (name.includes('\\') || name.includes(':') || name.startsWith('/') || path.isAbsolute(name)) {
    throw new Error(`Invalid ${label}: absolute path, backslash, or drive prefix forbidden`);
  }
  const segments = name.split('/');
  for (const seg of segments) {
    if (seg.length === 0 || seg === '.' || seg === '..') {
      throw new Error(`Invalid ${label}: path traversal or empty segment forbidden`);
    }
  }
  return name;
}

function assertRegularFile(filePath, label, allowedExts) {
  let stat;
  try {
    stat = fs.statSync(filePath);
  } catch (err) {
    throw new Error(`Missing ${label}: ${filePath} (${err.code || err.message})`);
  }
  if (!stat.isFile()) {
    throw new Error(`Invalid ${label}: expected a regular file at ${filePath}`);
  }
  if (allowedExts && allowedExts.length > 0) {
    const ext = path.extname(filePath).toLowerCase();
    if (!allowedExts.includes(ext)) {
      throw new Error(`Invalid ${label}: unexpected extension "${ext}" (expected ${allowedExts.join('/')})`);
    }
  }
  return stat;
}

function parseCliArgs(argv) {
  if (!Array.isArray(argv) || argv.length !== 5) {
    throw new Error('Usage: node build_nvprog.cjs <writer.js> <writer.wasm> <game_b.das> <out_dir> <lock.json>');
  }
  const writerJs = assertSafeCliPath(argv[0], 'writer.js');
  const writerWasm = assertSafeCliPath(argv[1], 'writer.wasm');
  const scriptPath = assertSafeCliPath(argv[2], 'scriptPath');
  const outDir = assertSafeCliPath(argv[3], 'outDir');
  const lockPath = assertSafeCliPath(argv[4], 'lockPath');

  assertRegularFile(writerJs, 'writer.js', ['.js', '.cjs']);
  assertRegularFile(writerWasm, 'writer.wasm', ['.wasm']);
  assertRegularFile(scriptPath, 'scriptPath', ['.das']);
  assertRegularFile(lockPath, 'lockPath', ['.json']);

  if (path.parse(outDir).root === outDir) {
    throw new Error(`Invalid outDir: filesystem root forbidden (${outDir})`);
  }
  if (fs.existsSync(outDir) && !fs.statSync(outDir).isDirectory()) {
    throw new Error(`Invalid outDir: exists and is not a directory (${outDir})`);
  }
  for (const [label, inputPath] of [
    ['writer.js', writerJs],
    ['writer.wasm', writerWasm],
    ['scriptPath', scriptPath],
    ['lockPath', lockPath],
  ]) {
    if (isSameOrInside(inputPath, outDir)) {
      throw new Error(`Invalid outDir: overlaps input ${label} (${inputPath})`);
    }
  }

  return { writerJs, writerWasm, scriptPath, outDir, lockPath };
}

function readScriptSource(scriptPath) {
  const stat = fs.statSync(scriptPath);
  if (stat.size <= 0 || stat.size > MAX_SOURCE_BYTES) {
    throw new Error(`Invalid scriptSource size: ${stat.size} bytes (allowed 1..${MAX_SOURCE_BYTES})`);
  }
  const buf = fs.readFileSync(scriptPath);
  if (buf.length !== stat.size) {
    throw new Error(`Script read size mismatch: expected ${stat.size}, got ${buf.length}`);
  }
  if (buf.includes(0)) {
    throw new Error('Invalid scriptSource: embedded NUL byte forbidden');
  }
  try {
    new TextDecoder('utf-8', { fatal: true }).decode(buf);
  } catch (err) {
    throw new Error(`Invalid scriptSource UTF-8: ${err.message}`);
  }
  return buf;
}

function parseLockJson(lockPath) {
  const stat = fs.statSync(lockPath);
  if (stat.size <= 0 || stat.size > MAX_LOCK_BYTES) {
    throw new Error(`Invalid lock.json size: ${stat.size} bytes (allowed 1..${MAX_LOCK_BYTES})`);
  }
  const buf = fs.readFileSync(lockPath);
  if (buf.includes(0)) {
    throw new Error('Invalid lock.json: embedded NUL byte forbidden');
  }
  let text;
  try {
    text = new TextDecoder('utf-8', { fatal: true }).decode(buf);
  } catch (err) {
    throw new Error(`Invalid lock.json UTF-8: ${err.message}`);
  }
  let parsed;
  try {
    parsed = JSON.parse(text);
  } catch (err) {
    throw new Error(`Malformed lock.json: ${err.message}`);
  }
  if (!isPlainObject(parsed)) {
    throw new Error('Invalid lock.json: top-level value must be a JSON object');
  }
  if (!Object.prototype.hasOwnProperty.call(parsed, 'binding')) {
    throw new Error('Invalid lock.json: missing required "binding" field');
  }
  if (
    typeof parsed.binding !== 'string' ||
    parsed.binding.length === 0 ||
    parsed.binding.length > MAX_BINDING_LENGTH ||
    CONTROL_CHAR_RE.test(parsed.binding)
  ) {
    throw new Error('Invalid lock.json: "binding" must be a safe non-empty string');
  }
  return parsed;
}

function combineU64Hex(lo, hi) {
  const value = (BigInt(hi >>> 0) << 32n) | BigInt(lo >>> 0);
  return '0x' + value.toString(16).padStart(16, '0');
}

function readCString(heapU8, ptr) {
  if (!(heapU8 instanceof Uint8Array)) {
    throw new Error('Invalid WASM HEAPU8 buffer');
  }
  if (!Number.isInteger(ptr) || ptr < 0 || ptr >= heapU8.length) {
    throw new Error(`Invalid C-string pointer: ${ptr}`);
  }
  const limit = Math.min(heapU8.length, ptr + MAX_CSTRING_BYTES);
  let end = ptr;
  while (end < limit && heapU8[end] !== 0) {
    ++end;
  }
  return Buffer.from(heapU8.subarray(ptr, end)).toString('utf8');
}

function withTimeout(promise, ms, label) {
  let timer = null;
  const timeoutPromise = new Promise((_, reject) => {
    timer = setTimeout(() => {
      reject(new Error(`${label} timed out after ${ms}ms`));
    }, ms);
    if (typeof timer.unref === 'function') {
      timer.unref();
    }
  });
  return Promise.race([promise, timeoutPromise]).finally(() => {
    if (timer !== null) {
      clearTimeout(timer);
    }
  });
}

function createSafeLocateFile(wasmPath, jsPath) {
  const writerDir = path.dirname(path.resolve(jsPath));
  const resolvedWasm = path.resolve(wasmPath);
  return (p) => {
    const safeRel = assertSafeRelativeAsset(p, 'locateFile');
    if (safeRel.endsWith('.wasm')) {
      return resolvedWasm;
    }
    const candidate = path.resolve(writerDir, safeRel);
    if (!isSameOrInside(candidate, writerDir)) {
      throw new Error(`locateFile escaped writer directory: ${p}`);
    }
    return candidate;
  };
}

function assertWriterInstance(inst) {
  if (!isPlainObject(inst)) {
    throw new Error('Writer factory did not return an instance object');
  }
  if (!(inst.HEAPU8 instanceof Uint8Array)) {
    throw new Error('Writer instance missing HEAPU8 Uint8Array');
  }
  for (const name of REQUIRED_WRITER_EXPORTS) {
    if (typeof inst[name] !== 'function') {
      throw new Error(`Writer instance missing required export: ${name}`);
    }
  }
}

async function serializeOne(factory, wasmPath, jsPath, scriptName, sourceBuf, alterModuleHash) {
  if (typeof factory !== 'function') {
    throw new Error('Writer module must export a factory function');
  }
  assertSafeRelativeAsset(scriptName, 'scriptName');
  if (scriptName === 'builtin.das' || scriptName.includes('daslib/builtin.das')) {
    throw new Error(`Invalid scriptName: collides with embedded builtin (${scriptName})`);
  }
  if (!(sourceBuf instanceof Uint8Array) || sourceBuf.length === 0 || sourceBuf.length > MAX_SOURCE_BYTES) {
    throw new Error('Invalid sourceBuf bounds');
  }
  if (sourceBuf.includes(0)) {
    throw new Error('Invalid sourceBuf: embedded NUL byte forbidden');
  }

  const inst = await withTimeout(
    Promise.resolve().then(() => factory({
      locateFile: createSafeLocateFile(wasmPath, jsPath),
      print: () => {},
      printErr: () => {},
    })),
    SERIALIZE_TIMEOUT_MS,
    'WASM writer instantiation',
  );
  assertWriterInstance(inst);

  const nameBuf = Buffer.from(scriptName + '\0', 'utf8');
  let namePtr = 0;
  let srcPtr = 0;
  let hasBlob = false;
  try {
    namePtr = inst._nova_writer_alloc(nameBuf.length) >>> 0;
    if (!namePtr) {
      throw new Error('nova_writer_alloc failed for scriptName');
    }
    srcPtr = inst._nova_writer_alloc(sourceBuf.length + 1) >>> 0;
    if (!srcPtr) {
      throw new Error('nova_writer_alloc failed for scriptSource');
    }

    const heapIn = inst.HEAPU8;
    if (namePtr + nameBuf.length > heapIn.length || srcPtr + sourceBuf.length + 1 > heapIn.length) {
      throw new Error('nova_writer_alloc returned out-of-bounds WASM pointer');
    }
    if (namePtr < srcPtr + sourceBuf.length + 1 && srcPtr < namePtr + nameBuf.length) {
      throw new Error('nova_writer_alloc returned overlapping WASM buffers');
    }

    heapIn.set(nameBuf, namePtr);
    heapIn.set(sourceBuf, srcPtr);
    heapIn[srcPtr + sourceBuf.length] = 0;

    const t0 = performance.now();
    const rc = inst._nova_writer_serialize_script(namePtr, srcPtr, sourceBuf.length, alterModuleHash ? 1 : 0);
    const dt = performance.now() - t0;
    if (rc !== 0) {
      const errPtr = inst._nova_writer_get_error() >>> 0;
      const errMsg = errPtr && errPtr < inst.HEAPU8.length ? readCString(inst.HEAPU8, errPtr) : '';
      throw new Error(`serialize failed rc=${rc} alter=${Boolean(alterModuleHash)}: ${errMsg}`);
    }
    hasBlob = true;

    const heapOut = inst.HEAPU8;
    const ptr = inst._nova_writer_get_ptr() >>> 0;
    const len = inst._nova_writer_get_len() >>> 0;
    const payloadLen = inst._nova_writer_get_payload_len() >>> 0;
    const serializerVersion = inst._nova_writer_get_serializer_version() >>> 0;
    if (
      !ptr ||
      len < ENVELOPE_HEADER_BYTES + 1 ||
      len > MAX_ENVELOPE_BYTES ||
      payloadLen === 0 ||
      len !== ENVELOPE_HEADER_BYTES + payloadLen ||
      ptr + len > heapOut.length
    ) {
      throw new Error(
        `Invalid serialized envelope bounds: ptr=${ptr} len=${len} payloadLen=${payloadLen} heap=${heapOut.length}`,
      );
    }
    if (serializerVersion === 0) {
      throw new Error('Invalid serializerVersion: 0');
    }

    const bindingDigest = combineU64Hex(
      inst._nova_writer_get_binding_digest_lo(),
      inst._nova_writer_get_binding_digest_hi(),
    );
    const layoutDigest = combineU64Hex(
      inst._nova_writer_get_layout_digest_lo(),
      inst._nova_writer_get_layout_digest_hi(),
    );
    const bytes = Buffer.from(heapOut.subarray(ptr, ptr + len));
    if (bytes.subarray(0, 8).toString('ascii') !== ENVELOPE_MAGIC) {
      throw new Error('Serialized envelope missing NVPROG01 magic header');
    }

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
    if (hasBlob) {
      try {
        inst._nova_writer_release();
      } catch (_) {}
    }
    if (srcPtr) {
      try {
        inst._nova_writer_free(srcPtr);
      } catch (_) {}
    }
    if (namePtr) {
      try {
        inst._nova_writer_free(namePtr);
      } catch (_) {}
    }
  }
}

function buildNegativeArtifacts(validBytes, alteredBytes) {
  if (!Buffer.isBuffer(validBytes) || validBytes.length < ENVELOPE_HEADER_BYTES + 1) {
    throw new Error('Valid envelope buffer is too short to build negative fixtures');
  }
  if (!Buffer.isBuffer(alteredBytes) || alteredBytes.length < ENVELOPE_HEADER_BYTES + 1) {
    throw new Error('Altered envelope buffer is too short');
  }
  if (validBytes.subarray(0, 8).toString('ascii') !== ENVELOPE_MAGIC) {
    throw new Error('Valid envelope missing NVPROG01 magic');
  }
  if (alteredBytes.subarray(0, 8).toString('ascii') !== ENVELOPE_MAGIC) {
    throw new Error('Altered envelope missing NVPROG01 magic');
  }
  if (sha256(validBytes) === sha256(alteredBytes)) {
    throw new Error('Altered module hash fixture is byte-identical to valid B.nvprog');
  }

  // Negative 1: Corrupted envelope payload (breaks FNV-1a 64 checksum -> C41 returns -66 kCorruptPayload).
  const badEnvelope = Buffer.from(validBytes);
  badEnvelope[ENVELOPE_HEADER_BYTES + Math.min(16, badEnvelope.length - (ENVELOPE_HEADER_BYTES + 1))] ^= 0x55;

  // Negative 2: Corrupted envelope magic header (breaks NVPROG01 -> C41 returns -60 kBadEnvelopeMagic).
  const badMagic = Buffer.from(validBytes);
  badMagic[0] ^= 0x01;

  // Negative 3: Wrong binding digest in envelope header (offset 32..39 -> C41 returns -65 kBindingDigestMismatch).
  const badBinding = Buffer.from(validBytes);
  badBinding[32] ^= 0x01;

  return [
    ['B.nvprog', validBytes],
    ['B_bad_envelope.nvprog', badEnvelope],
    ['B_bad_magic.nvprog', badMagic],
    ['B_bad_binding.nvprog', badBinding],
    ['B_altered_modhash.nvprog', alteredBytes],
  ];
}

function writeContainedFile(outDir, filename, buf) {
  assertSafeRelativeAsset(filename, 'output filename');
  if (filename.includes('/')) {
    throw new Error(`Output filename must be a flat basename: ${filename}`);
  }
  const dest = path.resolve(outDir, filename);
  if (path.dirname(dest) !== outDir) {
    throw new Error(`Output path escaped outDir: ${dest}`);
  }
  fs.writeFileSync(dest, buf);
  return { bytes: buf.length, sha256: sha256(buf) };
}

async function main(argv = process.argv.slice(2)) {
  const { writerJs, writerWasm, scriptPath, outDir, lockPath } = parseCliArgs(argv);

  const sourceBuf = readScriptSource(scriptPath);
  const lock = parseLockJson(lockPath);
  const factory = require(writerJs);
  if (typeof factory !== 'function') {
    throw new Error(`Writer module did not export a factory function: ${writerJs}`);
  }

  const valid = await serializeOne(factory, writerWasm, writerJs, 'game_b.das', sourceBuf, false);
  const altered = await serializeOne(factory, writerWasm, writerJs, 'game_b.das', sourceBuf, true);
  if (valid.bindingDigest !== altered.bindingDigest || valid.layoutDigest !== altered.layoutDigest) {
    throw new Error('Binding or layout digest drifted between valid and altered serializations');
  }

  fs.mkdirSync(outDir, { recursive: true });
  const artifactEntries = buildNegativeArtifacts(valid.bytes, altered.bytes);
  const fileMeta = {};
  for (const [name, buf] of artifactEntries) {
    fileMeta[name] = writeContainedFile(outDir, name, buf);
  }

  const sourceHash = sha256(sourceBuf);
  const manifest = {
    name: 'B',
    title: '反冲蓄力',
    binding: lock.binding,
    sourceSha256: sourceHash,
    nvprogSha256: fileMeta['B.nvprog'].sha256,
    button: '蓄力',
    hudTemplate: '充能 %d',
  };
  const manifestBuf = Buffer.from(JSON.stringify(manifest, null, 2) + '\n', 'utf8');
  fileMeta['B.json'] = writeContainedFile(outDir, 'B.json', manifestBuf);

  const summary = {
    status: 'ok',
    targetPointerSize: 4,
    dasSerializerVersion: valid.dasSerializerVersion,
    bindingDigest: valid.bindingDigest,
    layoutDigest: valid.layoutDigest,
    validEnvelopeBytes: valid.envelopeBytes,
    validPayloadBytes: valid.payloadBytes,
    serializeValidMs: valid.serializeMs,
    serializeAlteredMs: altered.serializeMs,
    sourceSha256: sourceHash,
    files: fileMeta,
  };
  process.stdout.write(JSON.stringify(summary, null, 2) + '\n');
  return summary;
}

module.exports = {
  assertSafeCliPath,
  assertSafeRelativeAsset,
  buildNegativeArtifacts,
  combineU64Hex,
  createSafeLocateFile,
  main,
  parseCliArgs,
  parseLockJson,
  readCString,
  readScriptSource,
  serializeOne,
};

if (require.main === module) {
  main().catch((err) => {
    console.error(err && err.stack ? err.stack : String(err));
    process.exit(1);
  });
}
