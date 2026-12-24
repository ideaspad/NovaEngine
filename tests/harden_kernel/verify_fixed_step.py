"""Run the unmodified kernel suite plus the C04 fixed-step transaction matrix.

Use an activated Emscripten environment and an isolated writable EM_CACHE.
python -B tests/harden_kernel/verify_fixed_step.py --output <external directory>
"""

import argparse
import json
from pathlib import Path
import shutil
import subprocess


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def run(output: Path, name: str, command: list[str]) -> str:
    tool = shutil.which(command[0])
    if not tool:
        raise FileNotFoundError(command[0])
    result = subprocess.run(
        [tool, *command[1:]], cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        encoding="utf-8", errors="replace", check=False,
    )
    (output / f"{name}.log").write_text(result.stdout, encoding="utf-8")
    if result.returncode:
        raise SystemExit(f"{name} exit {result.returncode}\n{result.stdout[-3000:]}")
    return result.stdout


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    out = parser.parse_args().output.resolve()
    if out.is_relative_to(ROOT):
        parser.error("Use an external build directory")
    out.mkdir(parents=True, exist_ok=True)
    run(out, "configure", ["emcmake", "cmake", "-S", str(HERE), "-B", str(out), "-G", "Ninja",
                           "-DCMAKE_BUILD_TYPE=Release", "-DNOVA_SANITIZER="])
    run(out, "build", ["cmake", "--build", str(out), "--target", "harden_kernel", "--parallel", "2"])
    base = run(out, "original", ["node", str(out / "harden_kernel.js")])
    if "NOVA_HARDEN_KERNEL_PASS" not in base or "failures=0 leaks=0" not in base:
        raise SystemExit("Missing baseline success report")
    script = out / "fixed_step_transaction.js"
    run(out, "compile_fixed_step", [
        "em++", "-std=c++20", "-O2", "-DNDEBUG", "-Wall", "-Wextra", "-Werror",
        "-ffp-contract=off", "-fno-exceptions", "-fno-rtti", "-Iengine/foundation",
        "-Iengine/kernel/core", "-Iengine/kernel/jobs", "-Iengine/platform/core",
        str(HERE / "fixed_step_transaction.cpp"), str(out / "kernel/libnova_kernel.a"),
        str(out / "kernel/libnova_jobs.a"), str(out / "platform/libnova_platform_core.a"),
        str(out / "libnova_foundation.a"), "-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0",
        "-sALLOW_MEMORY_GROWTH=1", "-sEXIT_RUNTIME=1", "-sSTACK_OVERFLOW_CHECK=2", "-o", str(script),
    ])
    matrix = run(out, "fixed_step", ["node", str(script)]).strip()
    if matrix != "PASS C04 fixed=72 display=8 reference=2 shutdown=3":
        raise SystemExit(f"Unexpected matrix report {matrix}")
    core07_30_script = out / "test_harden_kernel.js"
    run(out, "compile_core07_30", [
        "em++", "-std=c++20", "-O2", "-DNDEBUG", "-Wall", "-Wextra", "-Werror",
        "-ffp-contract=off", "-fno-exceptions", "-fno-rtti", "-Iengine/foundation",
        "-Iengine/kernel/core", "-Iengine/kernel/jobs", "-Iengine/platform/core",
        str(HERE / "test_harden_kernel.cpp"), str(out / "kernel/libnova_kernel.a"),
        str(out / "kernel/libnova_jobs.a"), str(out / "platform/libnova_platform_core.a"),
        str(out / "libnova_foundation.a"), "-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0",
        "-sALLOW_MEMORY_GROWTH=1", "-sEXIT_RUNTIME=1", "-sSTACK_OVERFLOW_CHECK=2", "-o", str(core07_30_script),
    ])
    core07_30 = run(out, "core07_30", ["node", str(core07_30_script)]).strip()
    if not core07_30.startswith("PASS CORE07_CORE30_KERNEL ") or "failures=0 leaks=0" not in core07_30:
        raise SystemExit(f"Unexpected core07_30 report {core07_30}")
    print(json.dumps({"original": base.strip().splitlines()[-1], "matrix": matrix, "core07_30": core07_30}))


if __name__ == "__main__":
    main()
