"""Generate the development test caller from the real four-stage Metal package."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/project_builder"))
from nova_builder.prewarm import validate_pso_prewarm_v2
from nova_builder.templates_engine import render_template_dir


def embed(output, name, data):
    output.write(f"constexpr uint8_t {name}[] = {{\n")
    for offset in range(0, len(data), 64):
        output.write(",".join(map(str, data[offset:offset + 64])) + ",\n")
    output.write("};\n")


def prepare(out):
    if out.is_relative_to(ROOT):
        raise ValueError("Use a new directory outside the checkout")
    out.mkdir(parents=True)
    assets = ROOT / "engine/runtime_2d"
    shaders = assets / "shaders"
    inputs = [shaders / "builtin_shader_passes.json", *sorted(shaders.glob("*.slang")),
              assets / "ui/default_hud.rml", Path(__file__).with_name("arena.rcss"),
              Path(__file__).with_name("arena.mm")]
    build = "nova-" + hashlib.sha256(b"".join(p.read_bytes() for p in inputs)).hexdigest()[:16]
    env = dict(os.environ, NOVA_IOS_MIN_VERSION="15.0", NOVA_MSL_VERSION="2.4")
    subprocess.run([sys.executable, "-B", ROOT / "tools/shader_compiler/compile.py", "--output", out,
                    "build-v2", "--target", "ios", "--backend", "Metal", "--build-id", build,
                    "--builtin-root", shaders, "--builtin-passes", inputs[0]], env=env, check=True)
    raw = (out / "shaders/ios/Metal/pso_prewarm.json").read_bytes()
    validate_pso_prewarm_v2(raw, package_root=out, expected_target="ios", expected_backend="Metal",
                            expected_build_id=build, expected_min_ios=0x000f0000, expected_msl=0x00020400)
    stages = json.loads(raw)["stages"]
    if len(stages) != 4 or {s["bundlePath"] for s in stages} != {"shaders/ios/Metal/shaders.nvsh"}:
        raise ValueError("Expected the four built-in Metal stages")
    tpl = out / "tpl"
    tpl.mkdir()
    render_template_dir(templates_root=ROOT / "templates", target="ios", staging_dir=tpl,
                        variables=dict(BUILD_ID=build, PROFILE="release-2d-mobile", PROJECT_NAME="Nova QA"))
    with (tpl / "content.inc").open("w", encoding="ascii") as output:
        output.write(f'constexpr char kDeviceBuild[] = "{build}";\n')
        embed(output, "manifest", raw)
        embed(output, "nvsh", (out / "shaders/ios/Metal/shaders.nvsh").read_bytes())
    with (tpl / "runtime2d_ui_assets.inc").open("w", encoding="ascii") as output:
        embed(output, "defaultHudRmlBytes", (assets / "ui/default_hud.rml").read_bytes())
        embed(output, "defaultHudRcssBytes", Path(__file__).with_name("arena.rcss").read_bytes())
    print(build)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    prepare(parser.parse_args().out.resolve())
