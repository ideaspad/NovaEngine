// Reproducible Node wasm32 runner for TASK-001-08 (REST-01..03).
// Supports:
//   node wasm_restore_runner.cjs write <writer.js> <writer.wasm> <out_valid.nvprog> <out_altered.nvprog>
//   node wasm_restore_runner.cjs run <reader.js> <reader.wasm>  (JSON payload on stdin)
const fs = require('node:fs');
const path = require('node:path');
const zlib = require('node:zlib');
const { performance } = require('node:perf_hooks');

const { constants, brotliCompressSync } = zlib;

const FNV_OFFSET_BASIS = 14695981039346656037n;
const FNV_PRIME = 1099511628211n;
const MASK64 = 0xFFFFFFFFFFFFFFFFn;

function fnv1a64(buf) {
    let h = FNV_OFFSET_BASIS;
    for (let i = 0; i < buf.length; i++) {
        h = ((h ^ BigInt(buf[i])) * FNV_PRIME) & MASK64;
    }
    return h;
}

function writeU64LE(buf, offset, val) {
    buf.writeBigUInt64LE(val & MASK64, offset);
}

function compressFile(filePath, brotliParams) {
    const raw = fs.readFileSync(filePath);
    const compressed = brotliCompressSync(raw, {
        params: {
            [constants.BROTLI_PARAM_QUALITY]: brotliParams.quality,
            [constants.BROTLI_PARAM_LGWIN]: brotliParams.lgwin,
        },
    });
    fs.writeFileSync(filePath + '.br', compressed);
    return {
        rawBytes: raw.length,
        brotliBytes: compressed.length,
        rawBuffer: raw,
    };
}

function makeMutatedEnvelopes(validBuf) {
    const badMagic = Buffer.from(validBuf);
    badMagic[0] ^= 0x01;

    const truncatedHeader = Buffer.from(validBuf.subarray(0, 32));
    const truncatedPayload = Buffer.from(validBuf.subarray(0, validBuf.length - 8));

    const flippedPayload = Buffer.from(validBuf);
    flippedPayload[64 + Math.min(16, flippedPayload.length - 65)] ^= 0x55;

    // Inner AstSerializer stream corruption WITH recomputed envelope checksum,
    // so it passes envelope verification and tests daScript's own error containment.
    const corruptInner = Buffer.from(validBuf);
    for (let i = 64; i < Math.min(corruptInner.length, 96); i++) {
        corruptInner[i] ^= 0xFF;
    }
    writeU64LE(corruptInner, 40, fnv1a64(corruptInner.subarray(64)));

    const badBindingDigest = Buffer.from(validBuf);
    badBindingDigest[32] ^= 0x01;

    const badLayoutDigest = Buffer.from(validBuf);
    badLayoutDigest[24] ^= 0x01;

    const badSerializerVersion = Buffer.from(validBuf);
    badSerializerVersion.writeUInt32LE(badSerializerVersion.readUInt32LE(12) + 1, 12);

    return {
        badMagic,
        truncatedHeader,
        truncatedPayload,
        flippedPayload,
        corruptInner,
        badBindingDigest,
        badLayoutDigest,
        badSerializerVersion,
    };
}

async function runWriter(jsPath, wasmPath, outValidPath, outAlteredPath) {
    const factory = require(jsPath);

    async function serializeOne(alterFlag, destPath) {
        const inst = await factory({
            locateFile: (p) => (p.endsWith('.wasm') ? wasmPath : path.join(path.dirname(jsPath), p)),
            print: () => {},
            printErr: () => {},
        });
        const t0 = performance.now();
        const rc = inst._nova_writer_serialize_host_a(alterFlag ? 1 : 0);
        const dt = performance.now() - t0;
        if (rc !== 0) {
            throw new Error(`wasm writer failed with rc=${rc} (alter=${alterFlag})`);
        }
        const ptr = inst._nova_writer_get_ptr() >>> 0;
        const len = inst._nova_writer_get_len() >>> 0;
        const payloadLen = inst._nova_writer_get_payload_len() >>> 0;
        const serVer = inst._nova_writer_get_serializer_version() >>> 0;
        const bytes = Buffer.from(inst.HEAPU8.subarray(ptr, ptr + len));
        fs.writeFileSync(destPath, bytes);
        inst._nova_writer_release();
        return {
            file: destPath,
            envelopeBytes: len,
            payloadBytes: payloadLen,
            dasSerializerVersion: serVer,
            serializeMs: Number(dt.toFixed(3)),
        };
    }

    const valid = await serializeOne(false, outValidPath);
    const altered = await serializeOne(true, outAlteredPath);
    process.stdout.write(JSON.stringify({ status: 'ok', targetPointerSize: 4, valid, altered }));
}

function loadEnvelopeIntoWasm(instance, buf, allowCrossTarget) {
    const ptr = instance._nova_alloc(buf.length) >>> 0;
    if (!ptr) {
        throw new Error(`nova_alloc(${buf.length}) returned null`);
    }
    try {
        instance.HEAPU8.set(buf, ptr);
        return instance._nova_restore_load(ptr, buf.length, allowCrossTarget ? 1 : 0);
    } finally {
        instance._nova_free(ptr);
    }
}

function combineU64Hex(lo, hi) {
    const v = (BigInt(hi >>> 0) << 32n) | BigInt(lo >>> 0);
    return '0x' + v.toString(16).padStart(16, '0');
}

async function runReader(jsPath, wasmPath) {
    const payload = JSON.parse(fs.readFileSync(0, 'utf8'));
    const {
        calls,
        brotli,
        validBlobPath,
        alteredModHashBlobPath,
        crossTargetBlobPath,
    } = payload;

    const wasmInfo = compressFile(wasmPath, brotli);
    const jsInfo = compressFile(jsPath, brotli);
    const blobInfo = compressFile(validBlobPath, brotli);

    const wasmModule = new WebAssembly.Module(wasmInfo.rawBuffer);
    const imports = WebAssembly.Module.imports(wasmModule)
        .map((imp) => `${imp.module}.${imp.name}:${imp.kind}`)
        .sort();
    const exports = WebAssembly.Module.exports(wasmModule)
        .map((exp) => `${exp.name}:${exp.kind}`)
        .sort();

    const factory = require(jsPath);
    const tInstStart = performance.now();
    const instance = await factory({
        locateFile: (p) => (p.endsWith('.wasm') ? wasmPath : path.join(path.dirname(jsPath), p)),
        print: () => {},
        printErr: () => {},
    });
    const tInstEnd = performance.now();

    const validBuf = fs.readFileSync(validBlobPath);
    const alteredBuf = alteredModHashBlobPath ? fs.readFileSync(alteredModHashBlobPath) : null;
    const crossBuf = crossTargetBlobPath ? fs.readFileSync(crossTargetBlobPath) : null;
    const mutated = makeMutatedEnvelopes(validBuf);

    // Layout metadata
    const fieldCount = instance._nova_layout_info(-4);
    const offsets = [];
    for (let i = 0; i < fieldCount; i++) {
        offsets.push(instance._nova_layout_info(i));
    }
    const layout = {
        structSize: instance._nova_layout_info(-1),
        structAlign: instance._nova_layout_info(-2),
        pointerSize: instance._nova_layout_info(-3),
        fieldCount,
        offsets,
    };

    // REST-01 & REST-03 negative tests BEFORE valid load
    const negativeTests = {
        badMagic: loadEnvelopeIntoWasm(instance, mutated.badMagic, false),
        truncatedHeader: loadEnvelopeIntoWasm(instance, mutated.truncatedHeader, false),
        truncatedPayload: loadEnvelopeIntoWasm(instance, mutated.truncatedPayload, false),
        flippedPayload: loadEnvelopeIntoWasm(instance, mutated.flippedPayload, false),
        corruptInnerStream: loadEnvelopeIntoWasm(instance, mutated.corruptInner, false),
        mismatchedBindingDigest: loadEnvelopeIntoWasm(instance, mutated.badBindingDigest, false),
        mismatchedLayoutDigest: loadEnvelopeIntoWasm(instance, mutated.badLayoutDigest, false),
        mismatchedSerializerVersion: loadEnvelopeIntoWasm(instance, mutated.badSerializerVersion, false),
        alteredModuleSemanticHash: alteredBuf ? loadEnvelopeIntoWasm(instance, alteredBuf, false) : null,
        crossTargetStrictRejected: crossBuf ? loadEnvelopeIntoWasm(instance, crossBuf, false) : null,
        missingBinding: instance._nova_test_missing_binding(),
    };

    // Retry with original valid serialized Program (REST-01 / REST-03)
    const tLoad0 = performance.now();
    const validLoadRc = loadEnvelopeIntoWasm(instance, validBuf, false);
    const firstLoadMs = performance.now() - tLoad0;
    if (validLoadRc !== 0) {
        throw new Error(`Valid load after negative tests failed: rc=${validLoadRc}`);
    }

    const restoreTimingUs = {
        validate: instance._nova_restore_timing_us(0),
        deserialize: instance._nova_restore_timing_us(1),
        simulate: instance._nova_restore_timing_us(2),
        total: instance._nova_restore_timing_us(3),
    };

    // REST-03 first host binding step check
    const firstStepResetRc = instance._nova_reset();
    const firstStepRc = instance._nova_step(1, 1);
    const firstStepState = {
        resetRc: firstStepResetRc,
        stepRc: firstStepRc,
        tick: instance._nova_read(0),
        score: instance._nova_read(1),
        x: instance._nova_read(2),
        y: instance._nova_read(3),
        actionSeq: instance._nova_read(4),
        events: instance._nova_read(5),
        eventCount: instance._nova_event_count(),
        lastEventTick: instance._nova_last_event_tick(),
        lastEventScore: instance._nova_last_event_score(),
        lastEventX: instance._nova_last_event_x(),
        lastEventWorldKey: combineU64Hex(instance._nova_last_event_world_lo(), instance._nova_last_event_world_hi()),
        lastEventEntityHandle: combineU64Hex(instance._nova_last_event_entity_lo(), instance._nova_last_event_entity_hi()),
    };

    // Inject mismatched binding digest WHILE active program is running -> must reject & keep active state working
    const activeBadDigestRc = loadEnvelopeIntoWasm(instance, mutated.badBindingDigest, false);
    const activeAfterRejectStepRc = instance._nova_step(2, 1);
    const activeAfterRejectState = {
        rejectRc: activeBadDigestRc,
        nextStepRc: activeAfterRejectStepRc,
        tick: instance._nova_read(0),
        score: instance._nova_read(1),
        x: instance._nova_read(2),
        eventCount: instance._nova_event_count(),
        lastEventScore: instance._nova_last_event_score(),
    };

    // Reload valid Program into fresh cold state (g_ready=false) and replay ALL TASK-001-00 checks
    const reloadForReplayRc = loadEnvelopeIntoWasm(instance, validBuf, false);
    if (reloadForReplayRc !== 0) {
        throw new Error(`Reload before replay failed: rc=${reloadForReplayRc}`);
    }

    const api = {
        nova_reset: instance._nova_reset,
        nova_step: instance._nova_step,
        nova_read: instance._nova_read,
    };
    const tReplay0 = performance.now();
    const results = [];
    for (const [name, ...args] of calls) {
        results.push(api[name](...args));
    }
    const replayMs = performance.now() - tReplay0;

    // Panic & recovery verification on restored Program
    const pReset = instance._nova_reset();
    const pStep1 = instance._nova_step(1, 2);
    const pStep2 = instance._nova_step(2, 1);
    const beforePanic = {
        tick: instance._nova_read(0),
        score: instance._nova_read(1),
        x: instance._nova_read(2),
        y: instance._nova_read(3),
        actionSeq: instance._nova_read(4),
        events: instance._nova_read(5),
        eventCount: instance._nova_event_count(),
        lastEventScore: instance._nova_last_event_score(),
    };
    const panicRc = instance._nova_inject_panic();
    const afterPanic = {
        tick: instance._nova_read(0),
        score: instance._nova_read(1),
        x: instance._nova_read(2),
        y: instance._nova_read(3),
        actionSeq: instance._nova_read(4),
        events: instance._nova_read(5),
        eventCount: instance._nova_event_count(),
        lastEventScore: instance._nova_last_event_score(),
    };
    const nextAfterPanicRc = instance._nova_step(3, 1);
    const afterRecovery = {
        tick: instance._nova_read(0),
        score: instance._nova_read(1),
        x: instance._nova_read(2),
        y: instance._nova_read(3),
        actionSeq: instance._nova_read(4),
        events: instance._nova_read(5),
        eventCount: instance._nova_event_count(),
        lastEventScore: instance._nova_last_event_score(),
    };

    const provenance = {
        compilerEntryCount: instance._nova_compiler_entry_count(),
        sourceReadCount: instance._nova_source_read_count(),
        dasSerializerVersion: instance._nova_serializer_version() >>> 0,
        bindingDigest: combineU64Hex(instance._nova_binding_digest_lo(), instance._nova_binding_digest_hi()),
    };
    const shutdownRc = instance._nova_shutdown();

    // Optional cross-target research probe in a completely isolated WASM instance (scripting.md §6.3.2 #2)
    let crossTargetResearch = null;
    if (crossBuf) {
        const probeInst = await factory({
            locateFile: (p) => (p.endsWith('.wasm') ? wasmPath : path.join(path.dirname(jsPath), p)),
            print: () => {},
            printErr: () => {},
        });
        const loadRc = loadEnvelopeIntoWasm(probeInst, crossBuf, true);
        let stepRc = null;
        let score = null;
        let x = null;
        if (loadRc === 0) {
            probeInst._nova_reset();
            stepRc = probeInst._nova_step(1, 1);
            score = probeInst._nova_read(1);
            x = probeInst._nova_read(2);
        }
        probeInst._nova_shutdown();
        crossTargetResearch = { loadRc, stepRc, score, x };
    }

    const output = {
        brotliVersion: process.versions.brotli,
        nodeVersion: process.version,
        timingMs: {
            instantiate: Number((tInstEnd - tInstStart).toFixed(3)),
            firstRestoreLoad: Number(firstLoadMs.toFixed(3)),
            totalInit: Number(((tInstEnd - tInstStart) + firstLoadMs).toFixed(3)),
            replayAllChecks: Number(replayMs.toFixed(3)),
        },
        restoreTimingUs,
        sizes: {
            wasmRawBytes: wasmInfo.rawBytes,
            wasmBrotliBytes: wasmInfo.brotliBytes,
            jsRawBytes: jsInfo.rawBytes,
            jsBrotliBytes: jsInfo.brotliBytes,
            blobRawBytes: blobInfo.rawBytes,
            blobBrotliBytes: blobInfo.brotliBytes,
            totalShellRawBytes: wasmInfo.rawBytes + jsInfo.rawBytes,
            totalShellBrotliBytes: wasmInfo.brotliBytes + jsInfo.brotliBytes,
            totalWithBlobRawBytes: wasmInfo.rawBytes + jsInfo.rawBytes + blobInfo.rawBytes,
            totalWithBlobBrotliBytes: wasmInfo.brotliBytes + jsInfo.brotliBytes + blobInfo.brotliBytes,
        },
        imports,
        exports,
        layout,
        provenance,
        negativeTests,
        validLoadRc,
        firstStepState,
        activeAfterRejectState,
        panicRecovery: {
            resetRc: pReset,
            step1Rc: pStep1,
            step2Rc: pStep2,
            beforePanic,
            panicRc,
            afterPanic,
            nextAfterPanicRc,
            afterRecovery,
        },
        crossTargetResearch,
        shutdownRc,
        results,
    };
    process.stdout.write(JSON.stringify(output));
}

async function main() {
    const mode = process.argv[2];
    if (mode === 'write') {
        await runWriter(
            path.resolve(process.argv[3]),
            path.resolve(process.argv[4]),
            path.resolve(process.argv[5]),
            path.resolve(process.argv[6]),
        );
    } else if (mode === 'run') {
        await runReader(path.resolve(process.argv[3]), path.resolve(process.argv[4]));
    } else {
        throw new Error(`Unknown mode: ${mode}`);
    }
}

main().catch((err) => {
    console.error(err);
    process.exit(1);
});
