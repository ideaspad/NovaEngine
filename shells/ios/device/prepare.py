"""Generate the development test caller from the real four-stage Metal package."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/project_builder"))
sys.path.insert(0, str(ROOT / "shells/ios"))
import export_ios as ios
from nova_builder.prewarm import validate_pso_prewarm_v2
from nova_builder.templates_engine import render_template_dir


def embed(output, name, data):
    output.write(f"constexpr uint8_t {name}[] = {{\n")
    for offset in range(0, len(data), 64):
        output.write(",".join(map(str, data[offset:offset + 64])) + ",\n")
    output.write("};\n")


def resolve_diagnostic_baseline(min_ios: str = "15.0", msl: str = "2.4",
                                environ: dict[str, str] | None = None) -> dict:
    """Validate ADR-0031 iOS/iPadOS 15.0+ and MSL 2.4+ settings before creating any output."""
    env_src = os.environ if environ is None else environ
    if env_src.get("NOVA_IOS_MIN_VERSION") and env_src["NOVA_IOS_MIN_VERSION"] != min_ios:
        raise ValueError(
            f"NOVA_IOS_MIN_VERSION ({env_src['NOVA_IOS_MIN_VERSION']!r}) disagrees with --min-ios ({min_ios!r})")
    if env_src.get("NOVA_MSL_VERSION") and env_src["NOVA_MSL_VERSION"] != msl:
        raise ValueError(
            f"NOVA_MSL_VERSION ({env_src['NOVA_MSL_VERSION']!r}) disagrees with --msl ({msl!r})")
    packed_ios = ios.version(min_ios)
    if packed_ios < ios.IOS_MIN_VERSION_PACKED:
        raise ValueError(
            f"ADR-0031 requires iOS/iPadOS 15.0 or later (13/14 rejected), got {min_ios!r}")
    packed_msl = ios.version(msl)
    if (packed_msl & 255) != 0 or ((packed_msl >> 8) & 255) > 99 or packed_msl < ios.MSL_MIN_VERSION_PACKED:
        raise ValueError(
            f"ADR-0031 requires MSL 2.4 or later with zero patch, got {msl!r}")
    return dict(
        minIOS=min_ios,
        minIOSPacked=packed_ios,
        msl=msl,
        mslPacked=packed_msl,
        targetTriple=f"arm64-apple-ios{min_ios}",
    )


def check_diagnostic_xcode(min_ios_packed: int, environ: dict[str, str] | None = None) -> dict:
    """Independently verify Xcode 27+ and iPhoneOS device SDK before diagnostic compilation."""
    env = dict(os.environ if environ is None else environ)
    if sys.platform != "darwin":
        raise ValueError("iOS diagnostic package build requires macOS with Xcode 27+ and iPhoneOS SDK")
    xcrun = env.get("NOVA_XCRUN", "/usr/bin/xcrun")
    xcode_out = subprocess.check_output(
        [xcrun, "--sdk", "iphoneos", "xcodebuild", "-version"], text=True, env=env, stderr=subprocess.PIPE
    )
    xcode_ver, xcode_tuple, xcode_build = ios.parse_xcodebuild_version_output(xcode_out)
    if xcode_tuple < ios.XCODE_MIN_VERSION:
        raise ValueError(f"ADR-0031 requires Xcode 27.0 or later, got {xcode_ver!r}")
    sdk_path = subprocess.check_output(
        [xcrun, "--sdk", "iphoneos", "--show-sdk-path"], text=True, env=env, stderr=subprocess.PIPE
    ).strip()
    if "simulator" in sdk_path.lower() or "iphoneos" not in sdk_path.lower():
        raise ValueError(f"Expected iPhoneOS device SDK path, got {sdk_path!r}")
    sdk_ver = subprocess.check_output(
        [xcrun, "--sdk", "iphoneos", "--show-sdk-version"], text=True, env=env, stderr=subprocess.PIPE
    ).strip()
    if ios.version(sdk_ver) < min_ios_packed:
        raise ValueError(f"iPhoneOS SDK version {sdk_ver!r} is below minimum deployment target")
    sdk_build = subprocess.check_output(
        [xcrun, "--sdk", "iphoneos", "--show-sdk-build-version"], text=True, env=env, stderr=subprocess.PIPE
    ).strip()
    return dict(xcodeVersion=xcode_ver, xcodeBuild=xcode_build, sdkVersion=sdk_ver, sdkBuild=sdk_build)


def prepare(out: Path, *, min_ios: str = "15.0", msl: str = "2.4"):
    if out.is_relative_to(ROOT):
        raise ValueError("Use a new directory outside the checkout")
    if out.exists():
        raise ValueError(f"Output directory already exists (use a clean out-of-tree path): {out}")
    baseline = resolve_diagnostic_baseline(min_ios=min_ios, msl=msl)
    xcode_meta = check_diagnostic_xcode(baseline["minIOSPacked"])
    assets = ROOT / "engine/runtime_2d"
    shaders = assets / "shaders"
    inputs = [shaders / "builtin_shader_passes.json", *sorted(shaders.glob("*.slang")),
              assets / "ui/default_hud.rml", Path(__file__).with_name("arena.rcss"),
              Path(__file__).with_name("arena.mm"), Path(__file__).with_name("arena_tick.hpp"),
              ROOT / "shells/ios/ios_host.mm", ROOT / "shells/ios/package_mount.hpp"]
    build = "nova-" + hashlib.sha256(b"".join(p.read_bytes() for p in inputs)).hexdigest()[:16]
    out.mkdir(parents=True)
    env = dict(os.environ, NOVA_IOS_MIN_VERSION=baseline["minIOS"], NOVA_MSL_VERSION=baseline["msl"])
    subprocess.run([sys.executable, "-B", ROOT / "tools/shader_compiler/compile.py", "--output", out,
                    "build-v2", "--target", "ios", "--backend", "Metal", "--build-id", build,
                    "--builtin-root", shaders, "--builtin-passes", inputs[0]], env=env, check=True)
    raw = (out / "shaders/ios/Metal/pso_prewarm.json").read_bytes()
    validate_pso_prewarm_v2(raw, package_root=out, expected_target="ios", expected_backend="Metal",
                            expected_build_id=build, expected_min_ios=baseline["minIOSPacked"],
                            expected_msl=baseline["mslPacked"])
    stages = json.loads(raw)["stages"]
    if len(stages) != 4 or {s["bundlePath"] for s in stages} != {"shaders/ios/Metal/shaders.nvsh"}:
        raise ValueError("Expected the four built-in Metal stages")
    tpl = out / "tpl"
    tpl.mkdir()
    render_template_dir(templates_root=ROOT / "templates", target="ios", staging_dir=tpl,
                        variables=dict(BUILD_ID=build, PROFILE="release-2d-mobile", PROJECT_NAME="Nova QA"))
    ios.check_template_info_plist(
        plistlib.loads((tpl / "Info.plist").read_bytes()),
        expected_build_id=build,
        expected_profile="release-2d-mobile",
    )
    ios.check_entitlements(plistlib.loads((tpl / "entitlements.plist").read_bytes()))
    with (tpl / "content.inc").open("w", encoding="ascii") as output:
        output.write(f'constexpr char kDeviceBuild[] = "{build}";\n')
        embed(output, "manifest", raw)
        embed(output, "nvsh", (out / "shaders/ios/Metal/shaders.nvsh").read_bytes())
    with (tpl / "runtime2d_ui_assets.inc").open("w", encoding="ascii") as output:
        embed(output, "defaultHudRmlBytes", (assets / "ui/default_hud.rml").read_bytes())
        embed(output, "defaultHudRcssBytes", Path(__file__).with_name("arena.rcss").read_bytes())
    receipt = dict(
        buildId=build,
        minIOS=baseline["minIOS"],
        msl=baseline["msl"],
        targetTriple=baseline["targetTriple"],
        physicalDeviceExecuted=False,
        **xcode_meta,
    )
    (out / "prepare_receipt.json").write_text(json.dumps(receipt, indent=2, sort_keys=True), encoding="utf-8")
    print(build)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--min-ios", default="15.0", help="Minimum iOS/iPadOS deployment target (>= 15.0, ADR-0031)")
    parser.add_argument("--msl", default="2.4", help="MSL language version (>= 2.4, zero patch)")
    parsed = parser.parse_args()
    prepare(parsed.out.resolve(), min_ios=parsed.min_ios, msl=parsed.msl)
