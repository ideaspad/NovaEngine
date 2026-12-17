// Reproducible Node wasm32 runner for TASK-001-01 (interpreter & Standalone+Nano tiers).
// Measures instantiation/init latency, extracts exact WASM imports/exports, computes per-file
// Brotli (quality=11, lgwin=22), replays full TASK-001-00 checks, and executes DAS-01..04 checks.
const fs = require('node:fs');
const path = require('node:path');
const zlib = require('node:zlib');
const { performance } = require('node:perf_hooks');

const { constants, brotliCompressSync } = zlib;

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

async function main() {
    const jsPath = path.resolve(process.argv[2]);
    const wasmPath = path.resolve(process.argv[3]);
    const payload = JSON.parse(fs.readFileSync(0, 'utf8'));
    const { calls, brotli, isInterpreter } = payload;

    const wasmInfo = compressFile(wasmPath, brotli);
    const jsInfo = compressFile(jsPath, brotli);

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

    const api = {
        nova_reset: instance._nova_reset,
        nova_step: instance._nova_step,
        nova_read: instance._nova_read,
        nova_layout_info: instance._nova_layout_info,
        nova_check_layout_case: instance._nova_check_layout_case,
        nova_select_program: instance._nova_select_program,
        nova_inject_panic: instance._nova_inject_panic,
        nova_test_missing_binding: instance._nova_test_missing_binding,
        nova_test_policy: instance._nova_test_policy,
        nova_event_count: instance._nova_event_count,
        nova_last_event_score: instance._nova_last_event_score,
        nova_shutdown: instance._nova_shutdown,
    };

    // DAS-01 layout query (before reset, proves layout is static/compiled).
    const fieldCount = api.nova_layout_info(-4);
    const offsets = [];
    for (let i = 0; i < fieldCount; i++) {
        offsets.push(api.nova_layout_info(i));
    }
    const layout = {
        structSize: api.nova_layout_info(-1),
        structAlign: api.nova_layout_info(-2),
        pointerSize: api.nova_layout_info(-3),
        fieldCount,
        offsets,
        checks: {
            valid: api.nova_check_layout_case(0),
            misalignedWorldKey: api.nova_check_layout_case(1),
            truncatedSize: api.nova_check_layout_case(2),
            loweredAlign: api.nova_check_layout_case(3),
        },
    };

    // Replay all TASK-001-00 checks verbatim (including cold calls before first reset).
    const tReplayStart = performance.now();
    let firstResetMs = null;
    const results = [];
    for (const [name, ...args] of calls) {
        if (firstResetMs === null && name === 'nova_reset') {
            const tR0 = performance.now();
            results.push(api[name](...args));
            firstResetMs = performance.now() - tR0;
        } else {
            results.push(api[name](...args));
        }
    }
    const replayMs = performance.now() - tReplayStart;

    // DAS-02 / DAS-03 / DAS-04 negative & recovery checks.
    const missingBinding = api.nova_test_missing_binding();
    const policy = {
        globalVar: api.nova_test_policy(1),
        initFn: api.nova_test_policy(2),
        unsafeBlock: api.nova_test_policy(3),
    };

    // Reset, run 1 tick (2 clicks -> score 20, x 392), reject unknown program, verify step still works,
    // inject script panic, verify state untouched, then run next tick (1 click -> score 30, x 408).
    const r0 = api.nova_reset();
    const s1 = api.nova_step(1, 2);
    const knownProg = api.nova_select_program(0);
    const unknownProg = api.nova_select_program(99);
    const afterUnknownStep = api.nova_step(2, 1); // score=30, x=408, actionSeq=3
    const beforePanic = {
        tick: api.nova_read(0),
        score: api.nova_read(1),
        x: api.nova_read(2),
        y: api.nova_read(3),
        actionSeq: api.nova_read(4),
        events: api.nova_read(5),
        eventCount: api.nova_event_count(),
        lastEventScore: api.nova_last_event_score(),
    };
    const panicRc = api.nova_inject_panic();
    const afterPanic = {
        tick: api.nova_read(0),
        score: api.nova_read(1),
        x: api.nova_read(2),
        y: api.nova_read(3),
        actionSeq: api.nova_read(4),
        events: api.nova_read(5),
        eventCount: api.nova_event_count(),
        lastEventScore: api.nova_last_event_score(),
    };
    const nextAfterPanicRc = api.nova_step(3, 1); // score=40, x=424, actionSeq=4
    const afterRecovery = {
        tick: api.nova_read(0),
        score: api.nova_read(1),
        x: api.nova_read(2),
        y: api.nova_read(3),
        actionSeq: api.nova_read(4),
        events: api.nova_read(5),
        eventCount: api.nova_event_count(),
        lastEventScore: api.nova_last_event_score(),
    };
    const shutdownRc = api.nova_shutdown();

    const output = {
        brotliVersion: process.versions.brotli,
        nodeVersion: process.version,
        isInterpreter: Boolean(isInterpreter),
        timingMs: {
            instantiate: Number((tInstEnd - tInstStart).toFixed(3)),
            firstReset: Number((firstResetMs ?? 0).toFixed(3)),
            totalInit: Number(((tInstEnd - tInstStart) + (firstResetMs ?? 0)).toFixed(3)),
            replayAllChecks: Number(replayMs.toFixed(3)),
        },
        sizes: {
            wasmRawBytes: wasmInfo.rawBytes,
            wasmBrotliBytes: wasmInfo.brotliBytes,
            jsRawBytes: jsInfo.rawBytes,
            jsBrotliBytes: jsInfo.brotliBytes,
            totalRawBytes: wasmInfo.rawBytes + jsInfo.rawBytes,
            totalBrotliBytes: wasmInfo.brotliBytes + jsInfo.brotliBytes,
        },
        imports,
        exports,
        layout,
        results,
        negativeChecks: {
            missingBinding,
            policy,
            resetRc: r0,
            step1Rc: s1,
            knownProgramRc: knownProg,
            unknownProgramRc: unknownProg,
            afterUnknownStepRc: afterUnknownStep,
            beforePanic,
            panicRc,
            afterPanic,
            nextAfterPanicRc,
            afterRecovery,
            shutdownRc,
        },
    };
    process.stdout.write(JSON.stringify(output));
}

main().catch((err) => {
    console.error(err);
    process.exit(1);
});
