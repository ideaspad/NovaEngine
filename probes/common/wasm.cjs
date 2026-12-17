// Keep replay, size accounting and assertions outside the measured module.
const fs = require('node:fs');
const zlib = require('node:zlib');
const { constants, brotliCompressSync } = zlib;
const { calls, brotli } = JSON.parse(fs.readFileSync(0, 'utf8'));
const bytes = fs.readFileSync(process.argv[2]);
const moduleWasm = new WebAssembly.Module(bytes);
const api = new WebAssembly.Instance(moduleWasm, {}).exports;
api._initialize();
const results = calls.map(([name, ...args]) => api[name](...args));
const compressed = brotliCompressSync(bytes, {
    params: {
        [constants.BROTLI_PARAM_QUALITY]: brotli.quality,
        [constants.BROTLI_PARAM_LGWIN]: brotli.lgwin,
    },
});
fs.writeFileSync(process.argv[2] + '.br', compressed, { flag: 'wx' });
process.stdout.write(JSON.stringify({
    exports: Object.keys(api).sort(), results, brotliVersion: process.versions.brotli,
}));
