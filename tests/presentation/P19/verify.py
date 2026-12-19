"""Isolated P19 Stateful GPU Compute Particles verification runner (V01, V07, ADR-0012)."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
COMPUTE_DIR = ROOT / "engine/vfx/compute"
SHADER_SRC = COMPUTE_DIR / "shaders/particle_compute_kernels.slang"
SHADER_FRAG = COMPUTE_DIR / "shaders/compute_shader_fragment.json"

FORBIDDEN_STL_RE = re.compile(
    r"#\s*include\s*<\s*(vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"deque|list|forward_list|queue|stack|array|memory|functional|algorithm|iterator|"
    r"iostream|sstream|fstream|optional|variant|tuple|span)\s*>",
    re.MULTILINE,
)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    h.update(path.read_bytes())
    return h.hexdigest()


def check_adr0012_zero_stl() -> list[str]:
    violations: list[str] = []
    extra_files = [
        ROOT / "engine/runtime_2d/vfx_canvas_output.hpp",
        ROOT / "engine/runtime_2d/vfx_canvas_output.cpp",
    ]
    files: list[Path] = []
    for base in (COMPUTE_DIR, HERE):
        for p in sorted(base.rglob("*")):
            if p.suffix in (".hpp", ".cpp", ".h"):
                files.append(p)
    files.extend(p for p in extra_files if p.is_file())
    for p in files:
        text = p.read_text(encoding="utf-8")
        for m in FORBIDDEN_STL_RE.finditer(text):
            violations.append(f"{p.relative_to(ROOT)}:{m.group(0)}")
    return violations


def validate_shader_fragment() -> dict:
    data = json.loads(SHADER_FRAG.read_text(encoding="utf-8"))
    if data.get("schemaVersion") != 3:
        raise RuntimeError("compute_shader_fragment.json schemaVersion must be 3")
    if "web/WebGL2" not in data.get("excludedProfiles", []) or "android/GLES3" not in data.get("excludedProfiles", []):
        raise RuntimeError("compute_shader_fragment.json must exclude web/WebGL2 and android/GLES3")
    ref = data.get("referenceCapacity128Bytes", {})
    if ref.get("baseUnaligned") != 7744 or ref.get("baseAligned256") != 7936:
        raise RuntimeError("referenceCapacity128Bytes base mismatch")
    if ref.get("custom12Unaligned") != 11840 or ref.get("custom12Aligned256") != 12032:
        raise RuntimeError("referenceCapacity128Bytes custom12 mismatch")
    return {
        "fragmentSha256": sha256_file(SHADER_FRAG),
        "shaderSourceSha256": sha256_file(SHADER_SRC),
        "computeStageCount": len(data.get("computeStages", [])),
        "computeUseCount": len(data.get("computeUses", [])),
    }


def run_msvc_build(out_dir: Path) -> dict:
    vcvars = Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat")
    if not vcvars.is_file():
        return {"status": "SKIPPED", "reason": "vcvars64.bat not found"}

    build_dir = out_dir / "msvc-build"
    cmd_file = out_dir / "run_msvc.cmd"
    cmd_file.write_text(
        "@echo off\r\n"
        f'call "{vcvars}" >nul\r\n'
        "if errorlevel 1 exit /b 1\r\n"
        f'cmake -S "{HERE}" -B "{build_dir}" -G Ninja -DCMAKE_BUILD_TYPE=Release\r\n'
        "if errorlevel 1 exit /b 1\r\n"
        f'cmake --build "{build_dir}" --target nova_p19_vfx_compute_tests nova_p19_integration_tests\r\n'
        "if errorlevel 1 exit /b 1\r\n"
        f'"{build_dir}\\nova_p19_vfx_compute_tests.exe"\r\n'
        "if errorlevel 1 exit /b 1\r\n"
        f'"{build_dir}\\nova_p19_integration_tests.exe"\r\n',
        encoding="ascii",
    )
    proc = subprocess.run(["cmd.exe", "/c", str(cmd_file)], capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(f"MSVC build/test failed (rc={proc.returncode}):\n{proc.stdout}\n{proc.stderr}")
    return {"status": "PASS", "stdout": proc.stdout.strip()}


COMPUTE_SHADER_ENTRIES = [
    "cs_age_and_mark",
    "cs_prefix_scan_local",
    "cs_prefix_add_back",
    "cs_stable_compact",
    "cs_normal_emit",
    "cs_write_indirect_args",
    "cs_write_drain_summary",
]


def run_slang_check(out_dir: Path) -> dict:
    slang_env = Path(r"C:\nv41slang\env.ps1")
    dxc_exe = Path(r"C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\dxc.exe")
    slang_out = out_dir / "slang-spv"
    dxil_out = out_dir / "dxil-cs60"
    slang_out.mkdir(parents=True, exist_ok=True)
    dxil_out.mkdir(parents=True, exist_ok=True)

    if not slang_env.is_file():
        return {"status": "SKIPPED", "reason": "C:\\nv41slang\\env.ps1 not found"}

    # 1. Compile to SPIR-V and validate against Vulkan 1.1 target environment.
    spv_cmds = []
    for ep in COMPUTE_SHADER_ENTRIES:
        spv_path = slang_out / f"{ep}.spv"
        spv_cmds.append(
            f"slangc '{SHADER_SRC}' -target spirv -profile sm_6_0 -stage compute -entry {ep} "
            f"-o '{spv_path}'; if ($LASTEXITCODE -ne 0) {{ exit 1 }}; "
            f"spirv-val --target-env vulkan1.1 '{spv_path}'; if ($LASTEXITCODE -ne 0) {{ exit 1 }}"
        )
    proc_spv = subprocess.run(
        ["powershell", "-NoProfile", "-Command", f". '{slang_env}'; " + "; ".join(spv_cmds)],
        capture_output=True,
        text=True,
    )
    if proc_spv.returncode != 0:
        raise RuntimeError(f"Slang/spirv-val failed (rc={proc_spv.returncode}):\n{proc_spv.stdout}\n{proc_spv.stderr}")

    spv_info = {
        ep: {"bytes": (slang_out / f"{ep}.spv").stat().st_size, "sha256": sha256_file(slang_out / f"{ep}.spv")}
        for ep in COMPUTE_SHADER_ENTRIES
    }

    # 2. Emit HLSL via Slang and compile to DXIL cs_6_0 via Windows SDK dxc.exe.
    dxil_result: dict = {"status": "SKIPPED", "reason": "dxc.exe not found"}
    if dxc_exe.is_file():
        dxil_cmds = []
        for ep in COMPUTE_SHADER_ENTRIES:
            hlsl_path = dxil_out / f"{ep}.hlsl"
            dxil_path = dxil_out / f"{ep}.dxil"
            dxil_cmds.append(
                f"slangc '{SHADER_SRC}' -target hlsl -profile cs_6_0 -stage compute -entry {ep} "
                f"-o '{hlsl_path}'; if ($LASTEXITCODE -ne 0) {{ exit 1 }}; "
                f"& '{dxc_exe}' -T cs_6_0 -E {ep} -Fo '{dxil_path}' '{hlsl_path}'; if ($LASTEXITCODE -ne 0) {{ exit 1 }}"
            )
        proc_dxil = subprocess.run(
            ["powershell", "-NoProfile", "-Command", f". '{slang_env}'; " + "; ".join(dxil_cmds)],
            capture_output=True,
            text=True,
        )
        if proc_dxil.returncode != 0:
            raise RuntimeError(
                f"Slang+DXC DXIL cs_6_0 failed (rc={proc_dxil.returncode}):\n{proc_dxil.stdout}\n{proc_dxil.stderr}"
            )
        dxil_entries = {}
        for ep in COMPUTE_SHADER_ENTRIES:
            blob = (dxil_out / f"{ep}.dxil").read_bytes()
            if len(blob) < 32 or blob[:4] != b"DXBC":
                raise RuntimeError(f"Invalid DXIL container magic for {ep}")
            dxil_entries[ep] = {"bytes": len(blob), "sha256": hashlib.sha256(blob).hexdigest()}
        dxil_result = {"status": "PASS", "profile": "cs_6_0", "dxc": str(dxc_exe), "entries": dxil_entries}

    return {
        "status": "PASS" if dxil_result.get("status") in ("PASS", "SKIPPED") else "FAIL",
        "validatedEntries": COMPUTE_SHADER_ENTRIES,
        "spirvVulkan11": spv_info,
        "dxilCs60": dxil_result,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify P19 Stateful GPU Compute Particles")
    parser.add_argument("--output", required=True, help="Out-of-tree output directory")
    args = parser.parse_args()

    out_dir = Path(args.output).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    stl_violations = check_adr0012_zero_stl()
    if stl_violations:
        raise RuntimeError(f"ADR-0012 STL violations found: {stl_violations}")

    frag_info = validate_shader_fragment()
    msvc_info = run_msvc_build(out_dir)
    slang_info = run_slang_check(out_dir)

    report = {
        "package": "P19",
        "adr0012ZeroStlViolations": stl_violations,
        "shaderFragment": frag_info,
        "msvcNativeTests": msvc_info,
        "slangSpirvValidation": slang_info,
        "status": "PASS" if msvc_info.get("status") == "PASS" else "FAIL",
    }
    report_path = out_dir / "p19_verify_report.json"
    report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2))
    return 0 if report["status"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
