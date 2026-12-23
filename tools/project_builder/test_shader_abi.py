"""Check that a Web host cannot silently pair with the old init signature."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from nova_builder.web_runtime import smoke_runtime2d_game


def run_node(argv, **kwargs):
    completed = subprocess.run(argv, capture_output=True, text=True, **kwargs)
    return completed.returncode, completed.stdout + completed.stderr


@unittest.skipUnless(shutil.which("node"), "Web smoke requires Node")
class ShaderInitAbiTests(unittest.TestCase):
    def test_shader_ranges_required_before_canvas(self):
        identity = json.dumps(dict(gameId="web", buildId="b", apiSchemaSha256="hash"))
        with tempfile.TemporaryDirectory() as directory:
            stage = Path(directory)
            (stage / "content").mkdir()
            for path in ("content/bootstrap.pak", "build-manifest.json"):
                (stage / path).write_text(identity, encoding="utf-8")
            (stage / "nova_web_host.js").write_text(
                "exports.verifyCapabilityAgreement = () => ({ok:true});", encoding="utf-8")
            # Valid empty WASM with a custom section. Only the JS ABI is under test.
            (stage / "web.wasm").write_bytes(b"\0asm\1\0\0\0\0\x41\0" + bytes(64))
            for predicate in ("true", "a[23] && a[24]", "a[25] && a[26]",
                              "a[23] && a[24] && a[25] && a[26]"):
                with self.subTest(predicate=predicate):
                    (stage / "nova_web_runtime2d.js").write_text("""
let error;
module.exports = async () => ({
  _nova_r2d_verify_runtime_abi: () => 1,
  _nova_r2d_init(...a) {
    error = (PREDICATE) ? 'invalid init arguments' : 'missing or invalid shader package range';
    return 0;
  },
  _nova_r2d_last_error: () => error, UTF8ToString: s => s,
  _nova_r2d_register_project_png() {}, _nova_r2d_submit_level_read() {},
  _nova_r2d_text_state() {}, _nova_r2d_text_edit() {},
  _nova_r2d_advance_frame() {}, _nova_r2d_render() {}, _nova_r2d_shutdown() {},
  lengthBytesUTF8: s => s.length, _malloc: () => 8, _free() {}, stringToUTF8() {}
});
""".replace("PREDICATE", predicate), encoding="utf-8")
                    args = stage, "web.wasm", dict(os.environ), run_node
                    if predicate.count("&&") == 3:
                        self.assertIn("game_id=web", smoke_runtime2d_game(*args))
                    else:
                        with self.assertRaisesRegex(RuntimeError, "shader_init_abi_mismatch"):
                            smoke_runtime2d_game(*args)
