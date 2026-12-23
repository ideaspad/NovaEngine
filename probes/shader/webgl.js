// Synchronous capture before presentation. INPUT is embedded by the offline driver.
"use strict";
const result = { programs: [], frames: [], canvas: [] };
function check(test, what) {
    if (!test) throw Error(what);
}

function matchesRenderer(profile, renderer, version) {
    if (profile === "rtx2070") return /RTX 2070/.test(renderer);
    return profile === "rtx3060ti" && /^WebGL 2\.0\b/.test(version) &&
        renderer === "ANGLE (NVIDIA, NVIDIA GeForce RTX 3060 Ti (0x000024C9) Direct3D11 vs_5_0 ps_5_0, D3D11)";
}

function run(input) {
    const canvas = document.createElement("canvas");
    canvas.width = 65;
    canvas.height = 37;
    const gl = canvas.getContext("webgl2", { antialias: false, premultipliedAlpha: false, depth: true });
    check(gl, "WebGL2 unavailable");
    const ext = gl.getExtension("WEBGL_debug_renderer_info");
    result.renderer = ext && gl.getParameter(ext.UNMASKED_RENDERER_WEBGL);
    result.version = gl.getParameter(gl.VERSION);
    result.dpr = devicePixelRatio;
    result.units = gl.getParameter(gl.MAX_TEXTURE_IMAGE_UNITS);
    check(matchesRenderer(input.deviceProfile, result.renderer, result.version) && result.units >= 2,
          "hardware renderer or units");
    const buffer = (target, data) => {
        const handle = gl.createBuffer();
        gl.bindBuffer(target, handle);
        gl.bufferData(target, new Float32Array(data), gl.STATIC_DRAW);
        return handle;
    };
    const stride = Math.ceil(96 / gl.getParameter(gl.UNIFORM_BUFFER_OFFSET_ALIGNMENT))
        * gl.getParameter(gl.UNIFORM_BUFFER_OFFSET_ALIGNMENT);
    result.stride = stride;
    const payload = new Float32Array(3 * stride / 4);
    input.blocks.forEach((block, i) => payload.set(block, i * stride/4));
    const ubo = buffer(gl.UNIFORM_BUFFER, payload);
    buffer(gl.ARRAY_BUFFER, input.vertices);
    input.layout.forEach(([offset, size], i) => {
        gl.vertexAttribPointer(i, size, gl.FLOAT, false, input.vertexStride, offset);
        gl.enableVertexAttribArray(i);
    });
    function program(spec, target) {
        const p = gl.createProgram();
        const record = {name: spec.name, target, logs: [], attributes: [], uniforms: [], remap: []};
        result.programs.push(record);
        for (const [type, src] of [[gl.VERTEX_SHADER, spec[target]], [gl.FRAGMENT_SHADER, spec.frag]]) {
            const s = gl.createShader(type);
            gl.shaderSource(s, src);
            gl.compileShader(s);
            record.logs.push(gl.getShaderInfoLog(s));
            check(gl.getShaderParameter(s, gl.COMPILE_STATUS), record.logs.join());
            gl.attachShader(p, s);
            gl.deleteShader(s);
        }
        gl.linkProgram(p);
        record.logs.push(gl.getProgramInfoLog(p));
        check(gl.getProgramParameter(p, gl.LINK_STATUS), record.logs.join());
        gl.useProgram(p);
        const block = gl.getUniformBlockIndex(p, spec.block);
        check(block !== gl.INVALID_INDEX &&
            gl.getActiveUniformBlockParameter(p, block, gl.UNIFORM_BLOCK_DATA_SIZE) === 96, "UBO");
        gl.uniformBlockBinding(p, block, spec.point);
        for (let i = 0; i < gl.getProgramParameter(p, gl.ACTIVE_ATTRIBUTES); ++i) {
            const {name, type} = gl.getActiveAttrib(p, i);
            const loc = gl.getAttribLocation(p, name);
            check([gl.FLOAT_VEC4, gl.FLOAT_VEC3, gl.FLOAT_VEC4][loc] === type, name);
            record.attributes.push({name, type, loc});
        }
        check(record.attributes.length === 3, "vertex inputs");
        for (let i = 0; i < gl.getProgramParameter(p, gl.ACTIVE_UNIFORMS); ++i) {
            const {name, type, size} = gl.getActiveUniform(p, i);
            const get = prop => gl.getActiveUniforms(p, [i], prop)[0];
            record.uniforms.push({name, type, size, offset:get(gl.UNIFORM_OFFSET),
                array:get(gl.UNIFORM_ARRAY_STRIDE), matrix:get(gl.UNIFORM_MATRIX_STRIDE),
                rowMajor:get(gl.UNIFORM_IS_ROW_MAJOR)});
        }
        const m = record.uniforms.find(v => v.type === gl.FLOAT_MAT4);
        const t = record.uniforms.find(v => v.type === gl.FLOAT_VEC4);
        check(m.offset === 0 && m.matrix === 16 && !!m.rowMajor === spec.fields["M.rowMajor"]
            && t.offset === 64 && t.size === 2 && t.array === 16, "active layout");
        for (const pair of spec.combined) {
            const loc = gl.getUniformLocation(p, pair.uniform);
            check(loc !== null, pair.uniform);
            gl.uniform1i(loc, pair.unit);
            check(gl.getUniform(p, loc) === pair.unit, "texture unit");
            record.remap.push([pair.uniform, pair.unit]);
        }
        return p;
    }
    const programs = input.programs.map(spec => ({
        fbo: program(spec, "fbo"), direct: program(spec, "direct")
    }));
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);
    gl.pixelStorei(gl.UNPACK_COLORSPACE_CONVERSION_WEBGL, gl.NONE);
    function texture([w, h, channels, pixels]) {
        const tex = gl.createTexture();
        gl.bindTexture(gl.TEXTURE_2D, tex);
        gl.texImage2D(gl.TEXTURE_2D, 0, channels === 1 ? gl.R8 : gl.RGBA8, w, h,
            0, channels === 1 ? gl.RED : gl.RGBA, gl.UNSIGNED_BYTE, pixels ? new Uint8Array(pixels) : null);
        return tex;
    }
    const textures = input.textures.map(texture);
    const samplers = [gl.NEAREST, gl.LINEAR].map(filter => {
        const s = gl.createSampler();
        for (const prop of [gl.TEXTURE_MIN_FILTER, gl.TEXTURE_MAG_FILTER]) gl.samplerParameteri(s, prop, filter);
        for (const prop of [gl.TEXTURE_WRAP_S, gl.TEXTURE_WRAP_T]) gl.samplerParameteri(s, prop, gl.CLAMP_TO_EDGE);
        return s;
    });
    const outputs = {};
    for (const h of [37, 43]) {
        outputs[h] = [0, 1].map(() => {
            const fbo = gl.createFramebuffer();
            gl.bindFramebuffer(gl.FRAMEBUFFER, fbo);
            const tex = texture([65, h, 4]);
            gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, tex, 0);
            const z = gl.createRenderbuffer();
            gl.bindRenderbuffer(gl.RENDERBUFFER, z);
            gl.renderbufferStorage(gl.RENDERBUFFER, gl.DEPTH_COMPONENT24, 65, h);
            gl.framebufferRenderbuffer(gl.FRAMEBUFFER, gl.DEPTH_ATTACHMENT, gl.RENDERBUFFER, z);
            check(gl.checkFramebufferStatus(gl.FRAMEBUFFER) === gl.FRAMEBUFFER_COMPLETE, "framebuffer");
            return {fbo, tex};
        });
    }
    gl.disable(gl.DITHER);
    gl.enable(gl.CULL_FACE);
    gl.blendFunc(gl.ONE, gl.ONE_MINUS_SRC_ALPHA);
    gl.depthFunc(gl.LESS);
    function draw(c, i, direct) {
        const {h, domain} = c;
        if (canvas.height !== h) canvas.height = h;
        gl.bindFramebuffer(gl.FRAMEBUFFER, direct ? null : outputs[h][i%2].fbo);
        gl.useProgram(programs[domain][direct ? "direct" : "fbo"]);
        gl.frontFace(direct ? gl.CCW : gl.CW);
        gl.disable(gl.SCISSOR_TEST);
        gl.clearDepth(c.depth);
        gl.clearColor(...c.clear.map(v => v/255));
        gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
        if (c.clip === 2) gl.viewport(32, 0, 1, h);
        else if (h === 43) gl.viewport(2, direct ? h-40 : 1, 60, 39);
        else gl.viewport(0, 0, 65, h);
        if (c.clip === 1) {
            gl.enable(gl.SCISSOR_TEST);
            gl.scissor(7, direct ? h-8 : 3, 11, 5);
        }
        if (domain === 0) gl.enable(gl.DEPTH_TEST);
        else gl.disable(gl.DEPTH_TEST);
        if (domain === 0 || domain === 2) gl.enable(gl.BLEND);
        else gl.disable(gl.BLEND);
        gl.bindBufferRange(gl.UNIFORM_BUFFER, 0, ubo, c.block*stride, 96);
        for (let unit = 0; unit < 2; ++unit) {
            gl.activeTexture(gl.TEXTURE0 + unit);
            gl.bindTexture(gl.TEXTURE_2D, c.tex === 5 ? outputs[h][1-i%2].tex : textures[c.tex]);
            gl.bindSampler(unit, samplers[unit ^ c.swap]);
        }
        for (let k = 0; k < c.count; k += 3) gl.drawArrays(gl.TRIANGLES, c.start+k, 3);
        const raw = new Uint8Array(65*h*4);
        gl.readPixels(0, 0, 65, h, gl.RGBA, gl.UNSIGNED_BYTE, raw);
        check(gl.getError() === gl.NO_ERROR && !gl.isContextLost(), c.name);
        const pixels = raw.slice();
        if (direct) for (let y = 0; y < h; ++y)
            pixels.set(raw.subarray(260*y, 260*(y+1)), 260*(h-1-y));
        return btoa(String.fromCharCode(...pixels));
    }
    input.cases.forEach((c, i) => {
        result.frames.push(draw(c, i, false));
        result.canvas.push(draw(c, i, true));
    });
}
try { run(INPUT); }
catch (e) { result.error = String(e) + " " + e.stack; }
document.body.textContent = JSON.stringify(result);
