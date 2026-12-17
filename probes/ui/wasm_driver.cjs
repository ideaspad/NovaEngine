// Node wasm32 verification harness for TASK-001-02 (RML-01..05).
// Keeps replay, Brotli compression, and assertions outside the measured WASM module.
const fs = require('node:fs');
const path = require('node:path');
const zlib = require('node:zlib');
const { constants, brotliCompressSync } = zlib;

function allocUtf8(mod, text) {
    const byteLen = mod.lengthBytesUTF8(text) + 1;
    const ptr = mod._malloc(byteLen);
    mod.stringToUTF8(text, ptr, byteLen);
    return ptr;
}

function readI32Array(mod, ptr, count) {
    const base = ptr >> 2;
    const out = [];
    for (let i = 0; i < count; i++) {
        out.push(mod.HEAP32[base + i]);
    }
    return out;
}

function readU32(mod, ptr) {
    return mod.HEAPU32[ptr >> 2];
}

function readRect(vals, offset) {
    return {
        x: vals[offset + 0],
        y: vals[offset + 1],
        width: vals[offset + 2],
        height: vals[offset + 3],
    };
}

function readHudText(mod) {
    const cap = 256;
    const ptr = mod._malloc(cap);
    try {
        const rc = mod._nova_ui_read_hud_text(ptr, cap);
        if (rc < 0) {
            throw new Error(`nova_ui_read_hud_text failed: ${rc}`);
        }
        return mod.UTF8ToString(ptr);
    } finally {
        mod._free(ptr);
    }
}

function getElementBox(mod, id) {
    const idPtr = allocUtf8(mod, id);
    const outPtr = mod._malloc(16);
    try {
        const rc = mod._nova_ui_get_element_box(idPtr, outPtr);
        if (rc !== 0) {
            throw new Error(`nova_ui_get_element_box(${id}) failed: ${rc}`);
        }
        return readRect(readI32Array(mod, outPtr, 4), 0);
    } finally {
        mod._free(idPtr);
        mod._free(outPtr);
    }
}

function measureText(mod, text, sizePx) {
    const textPtr = allocUtf8(mod, text);
    const outPtr = mod._malloc(40);
    try {
        const rc = mod._nova_ui_measure_text(textPtr, sizePx, outPtr);
        if (rc !== 0) {
            throw new Error(`nova_ui_measure_text failed: ${rc}`);
        }
        const v = readI32Array(mod, outPtr, 10);
        return {
            text,
            sizePx,
            widthPx: v[0],
            lineHeightPx: v[1],
            ascentPx: v[2],
            descentPx: v[3],
            codepointCount: v[4],
            cjkCount: v[5],
            asciiCount: v[6],
            missingCount: v[7],
            utf8Errors: v[8],
            pixelAligned: v[9],
        };
    } finally {
        mod._free(textPtr);
        mod._free(outPtr);
    }
}

function getFontStats(mod) {
    const outPtr = mod._malloc(44);
    try {
        const rc = mod._nova_ui_get_font_stats(outPtr);
        if (rc !== 0) {
            throw new Error(`nova_ui_get_font_stats failed: ${rc}`);
        }
        const v = readI32Array(mod, outPtr, 11);
        return {
            atlasWidth: v[0],
            atlasHeight: v[1],
            atlasPaddingPx: v[2],
            atlasPages: v[3],
            glyphsRasterized: v[4],
            missingGlyphHits: v[5],
            placeholderRenders: v[6],
            refilledGlyphs: v[7],
            fontVersion: v[8],
            versionBumps: v[9],
            utf8DecodeErrors: v[10],
        };
    } finally {
        mod._free(outPtr);
    }
}

function getRenderStats(mod) {
    const outPtr = mod._malloc(80);
    try {
        const rc = mod._nova_ui_get_render_stats(outPtr);
        if (rc !== 0) {
            throw new Error(`nova_ui_get_render_stats failed: ${rc}`);
        }
        const v = readI32Array(mod, outPtr, 20);
        return {
            compiledGeometries: v[0],
            activeGeometries: v[1],
            releasedGeometries: v[2],
            invalidIndexRejections: v[3],
            drawCommandsLastFrame: v[4],
            verticesLastFrame: v[5],
            indicesLastFrame: v[6],
            scissorEnableCalls: v[7],
            scissorDisableCalls: v[8],
            scissorSetCalls: v[9],
            lastScissorRect: readRect(v, 10),
            texturesGenerated: v[14],
            activeTextures: v[15],
            texturesReleased: v[16],
            staleTextureRejections: v[17],
            staleGeometryRejections: v[18],
            transformSetCalls: v[19],
        };
    } finally {
        mod._free(outPtr);
    }
}

function runStaleTextureTest(mod) {
    const outPtr = mod._malloc(28);
    try {
        const rc = mod._nova_ui_test_stale_texture(outPtr);
        if (rc !== 0) {
            throw new Error(`nova_ui_test_stale_texture failed: ${rc}`);
        }
        const v = readI32Array(mod, outPtr, 7);
        return {
            oldHandle: readU32(mod, outPtr + 0),
            newHandle: readU32(mod, outPtr + 4),
            reusedSameSlot: v[2],
            staleRejected: v[3],
            newAccepted: v[4],
            newTextureDrawHits: v[5],
            staleRejectionCountAfter: v[6],
        };
    } finally {
        mod._free(outPtr);
    }
}

function runMissingGlyphRecovery(mod) {
    const outPtr = mod._malloc(36);
    try {
        const rc = mod._nova_ui_test_missing_glyph_recovery(outPtr);
        if (rc !== 0) {
            throw new Error(`nova_ui_test_missing_glyph_recovery failed: ${rc}`);
        }
        const v = readI32Array(mod, outPtr, 9);
        return {
            codepoint: readU32(mod, outPtr + 0),
            missingBefore: v[1],
            placeholderBefore: v[2],
            versionBefore: v[3],
            versionAfter: v[4],
            refilledAfter: v[5],
            widthBeforePx: v[6],
            widthAfterPx: v[7],
            geometryRegenerated: v[8],
        };
    } finally {
        mod._free(outPtr);
    }
}

function clickAt(mod, x, y) {
    const relayoutPtr = mod._malloc(4);
    const eventPtr = mod._malloc(4);
    try {
        const rc = mod._nova_ui_click(x, y, relayoutPtr, eventPtr);
        if (rc !== 0) {
            throw new Error(`nova_ui_click failed: ${rc}`);
        }
        return {
            relayoutDelta: mod.HEAP32[relayoutPtr >> 2],
            scoreEventDelta: mod.HEAP32[eventPtr >> 2],
        };
    } finally {
        mod._free(relayoutPtr);
        mod._free(eventPtr);
    }
}

function readState(mod) {
    const outPtr = mod._malloc(84);
    try {
        const rc = mod._nova_ui_read_state(outPtr);
        if (rc !== 0) {
            throw new Error(`nova_ui_read_state failed: ${rc}`);
        }
        const v = readI32Array(mod, outPtr, 21);
        return {
            tick: v[0],
            score: v[1],
            x: v[2],
            y: v[3],
            sequence: v[4],
            events: v[5],
            layoutCount: v[6],
            lastClickRelayoutDelta: v[7],
            drawCommandsLastFrame: v[8],
            buttonBox: readRect(v, 9),
            scoreBox: readRect(v, 13),
            clipBox: readRect(v, 17),
        };
    } finally {
        mod._free(outPtr);
    }
}

async function main() {
    const payload = JSON.parse(fs.readFileSync(0, 'utf8'));
    const jsPath = path.resolve(payload.jsPath);
    const wasmPath = path.resolve(payload.wasmPath);

    const createProbe = require(jsPath);
    const mod = await createProbe({
        locateFile: (file) => (file.endsWith('.wasm') ? wasmPath : path.join(path.dirname(jsPath), file)),
    });

    if (mod._nova_ui_init(720, 1280) !== 0) {
        throw new Error('nova_ui_init failed');
    }

    const rmlPtr = allocUtf8(mod, payload.rml);
    const rcssPtr = allocUtf8(mod, payload.rcss);
    let loadRc = -1;
    try {
        loadRc = mod._nova_ui_load_document(rmlPtr, rcssPtr);
    } finally {
        mod._free(rmlPtr);
        mod._free(rcssPtr);
    }
    if (loadRc !== 0) {
        throw new Error(`nova_ui_load_document failed: ${loadRc}`);
    }

    const boxes = {
        hud_panel: getElementBox(mod, 'hud_panel'),
        score_label: getElementBox(mod, 'score_label'),
        clip_box: getElementBox(mod, 'clip_box'),
        btn_add_score: getElementBox(mod, 'btn_add_score'),
    };

    const textMeasurements = payload.textSamples.map((s) => measureText(mod, s, 20));
    const missingGlyphRecovery = runMissingGlyphRecovery(mod);
    const fontStats = getFontStats(mod);
    const renderStatsInitial = getRenderStats(mod);
    const staleTexture = runStaleTextureTest(mod);

    // RML-04: Interactive hit-test, edge miss, single-click relayout check, and full input.json replay.
    if (mod._nova_reset() !== 0) {
        throw new Error('nova_reset failed');
    }
    const hudBefore = readHudText(mod);
    const btn = boxes.btn_add_score;
    const missLeft = clickAt(mod, btn.x - 1, btn.y + Math.floor(btn.height / 2));
    const missRight = clickAt(mod, btn.x + btn.width + 1, btn.y + Math.floor(btn.height / 2));
    const missBottom = clickAt(mod, btn.x + Math.floor(btn.width / 2), btn.y + btn.height + 1);
    const stateAfterMiss = readState(mod);
    const hudAfterMiss = readHudText(mod);

    const hitCenter = clickAt(mod, btn.x + Math.floor(btn.width / 2), btn.y + Math.floor(btn.height / 2));
    const stateAfterHit = readState(mod);
    const hudAfterHit = readHudText(mod);

    // Full session replay matching TASK-001-00 input.json.
    const replayTrace = {};
    for (const [name, counts] of Object.entries(payload.sessions)) {
        if (mod._nova_reset() !== 0) {
            throw new Error(`nova_reset failed for ${name}`);
        }
        const steps = [];
        for (let i = 0; i < counts.length; i++) {
            const tick = i + 1;
            const clicks = counts[i];
            const rc = mod._nova_step(tick, clicks);
            const snap = [];
            for (let f = 0; f < 6; f++) {
                snap.push(mod._nova_read(f));
            }
            const state = readState(mod);
            steps.push({
                tick,
                clicks,
                rc,
                snapshot: snap,
                hudText: readHudText(mod),
                lastClickRelayoutDelta: clicks > 0 ? state.lastClickRelayoutDelta : 0,
                drawCommandsLastFrame: state.drawCommandsLastFrame,
            });
        }
        replayTrace[name] = steps;
    }

    const renderStatsFinal = getRenderStats(mod);
    mod._nova_ui_shutdown();

    // Brotli compression (quality 11, lgwin 22) per TASK-001-00 baseline lock.
    const brotliOpts = {
        params: {
            [constants.BROTLI_PARAM_QUALITY]: payload.brotli.quality,
            [constants.BROTLI_PARAM_LGWIN]: payload.brotli.lgwin,
        },
    };
    const wasmBytes = fs.readFileSync(wasmPath);
    const jsBytes = fs.readFileSync(jsPath);
    const wasmBr = brotliCompressSync(wasmBytes, brotliOpts);
    const jsBr = brotliCompressSync(jsBytes, brotliOpts);
    fs.writeFileSync(wasmPath + '.br', wasmBr);
    fs.writeFileSync(jsPath + '.br', jsBr);

    process.stdout.write(JSON.stringify({
        target: 'wasm32',
        brotliVersion: process.versions.brotli,
        sizes: {
            wasmRawBytes: wasmBytes.length,
            wasmBrotliBytes: wasmBr.length,
            jsRawBytes: jsBytes.length,
            jsBrotliBytes: jsBr.length,
            combinedRawBytes: wasmBytes.length + jsBytes.length,
            combinedBrotliBytes: wasmBr.length + jsBr.length,
        },
        boxes,
        textMeasurements,
        missingGlyphRecovery,
        fontStats,
        renderStatsInitial,
        renderStatsFinal,
        staleTexture,
        interaction: {
            hudBefore,
            missLeft,
            missRight,
            missBottom,
            scoreAfterMiss: stateAfterMiss.score,
            xAfterMiss: stateAfterMiss.x,
            hudAfterMiss,
            hitCenter,
            scoreAfterHit: stateAfterHit.score,
            xAfterHit: stateAfterHit.x,
            hudAfterHit,
        },
        replayTrace,
    }));
}

main().catch((err) => {
    console.error(err);
    process.exit(1);
});
