"""Standalone P04 verification runner (out-of-tree build, standalone headers, ADR-0012 STL audit)."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
P04_HEADERS_DIR = ROOT / "engine" / "scene" / "presentation"
P04_TEST_DIR = ROOT / "tests" / "presentation" / "P04"

FORBIDDEN_STL = re.compile(
    r"#\s*include\s*<(?:vector|string|string_view|map|unordered_map|set|unordered_set|list|deque|queue|stack|"
    r"memory|functional|algorithm|iterator|sstream|iostream|fstream|optional|variant|any|span|array|tuple)>|"
    r"\bstd::(?:vector|string|string_view|map|unordered_map|set|unordered_set|unique_ptr|shared_ptr|weak_ptr|"
    r"function|optional|variant|span|array|tuple|sort|find)\b"
)


def audit_zero_stl():
    violations = []
    for folder in (P04_HEADERS_DIR, P04_TEST_DIR):
        for path in sorted(folder.rglob("*")):
            if path.suffix not in {".hpp", ".cpp", ".h"}:
                continue
            text = path.read_text(encoding="utf-8")
            for lineno, line in enumerate(text.splitlines(), 1):
                m = FORBIDDEN_STL.search(line)
                if m:
                    violations.append(f"{path.relative_to(ROOT)}:{lineno}: {m.group(0)}")
    if violations:
        raise RuntimeError("ADR-0012 STL violations:\n" + "\n".join(violations))
    return True


def run_cmd(out: Path, cmd, env=None, timeout=180):
    res = subprocess.run(cmd, cwd=out, env=env, capture_output=True, text=True, timeout=timeout)
    if res.returncode != 0:
        raise RuntimeError(f"Command failed ({res.returncode}): {cmd}\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}")
    return res.stdout, res.stderr


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    out = args.output.resolve()
    if out.is_relative_to(ROOT):
        parser.error("output directory must be outside repository")
    out.mkdir(parents=True, exist_ok=True)

    audit_zero_stl()

    env = os.environ.copy()
    em_bin = shutil.which("em++")
    if not em_bin:
        for candidate in (
            Path("C:/nv41sdk/emsdk/install/emscripten/em++.bat"),
            Path("C:/Users/admin/.nova_toolchains/emsdk/install/emscripten/em++.bat"),
        ):
            if candidate.exists():
                env["PATH"] = f"{candidate.parent};{candidate.parent.parent / 'bin'};" + env.get("PATH", "")
                em_bin = str(candidate)
                break
    if not em_bin:
        raise RuntimeError("em++ not found in PATH or C:/nv41sdk/emsdk/install/emscripten")

    if not env.get("EM_CACHE"):
        cache_dir = out / "em-cache"
        seed = env.get("NOVA_EM_CACHE_SEED")
        if not seed:
            for cand_seed in (
                Path("C:/nv41sdk/em-cache-seed"),
                Path("C:/Users/admin/.nova_toolchains/emsdk/cache"),
            ):
                if cand_seed.exists():
                    seed = str(cand_seed)
                    break
        if seed and Path(seed).exists() and not cache_dir.exists():
            shutil.copytree(Path(seed), cache_dir, ignore=shutil.ignore_patterns("*.lock", "build"))
        env["EM_CACHE"] = str(cache_dir)

    emcmake = shutil.which("emcmake", path=env["PATH"]) or str(Path(em_bin).with_name("emcmake.bat"))
    node = shutil.which("node", path=env["PATH"])
    if not node:
        raise RuntimeError("node not found")

    build_dir = out / "wasm-build"
    run_cmd(out, [emcmake, "cmake", "-G", "Ninja", "-S", str(P04_TEST_DIR), "-B", str(build_dir),
                  "-DCMAKE_BUILD_TYPE=Release"], env=env)
    run_cmd(out, ["cmake", "--build", str(build_dir), "--parallel", "4"], env=env)

    # Standalone compile every header under engine/scene/presentation/
    hdr_dir = out / "header-checks"
    hdr_dir.mkdir(exist_ok=True)
    checked_headers = []
    for hdr in sorted(P04_HEADERS_DIR.glob("*.hpp")):
        unit = hdr_dir / f"{hdr.stem}_check.cpp"
        unit.write_text(f'#include "{hdr.as_posix()}"\n', encoding="utf-8")
        run_cmd(out, [em_bin, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions",
                      f"-I{(ROOT / 'engine' / 'foundation').as_posix()}",
                      f"-I{(ROOT / 'engine' / 'scene').as_posix()}",
                      "-c", str(unit), "-o", str(unit.with_suffix(".o"))], env=env)
        checked_headers.append(hdr.name)

    p04_out, p04_err = run_cmd(out, [node, str(build_dir / "nova_p04_scene_tests.js")], env=env)
    base_out, base_err = run_cmd(out, [node, str(build_dir / "scene" / "nova_scene_tests.js")], env=env)

    if "6/6 passed" not in p04_err or "active_bytes=0" not in p04_err:
        raise RuntimeError(f"Unexpected P04 test output:\n{p04_out}\n{p04_err}")
    if "40/40 passed" not in base_err:
        raise RuntimeError(f"Unexpected baseline nova_scene_tests output:\n{base_err}")

    report = {
        "status": "PASS",
        "stl_audit": "PASS",
        "standalone_headers": checked_headers,
        "p04_tests": p04_err.strip(),
        "baseline_scene_tests": base_err.strip(),
    }
    (out / "summary.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
