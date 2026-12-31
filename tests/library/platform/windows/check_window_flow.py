"""Run the Win32 host and Runtime on a private desktop, with a test graphics provider.

Use an x64 MSVC developer prompt and a fresh out-of-tree directory.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]


def build(out):
    fixture = runpy.run_path(str(ROOT / "tests/library/language/test_csharp_generator.py"))
    description = out / "halo.json"
    data = (json.dumps(fixture["_make_halo_description"](), indent=2, ensure_ascii=False) + "\n").encode()
    description.write_bytes(data)
    subprocess.run([sys.executable, "-B", ROOT / "sdk/csharp/generate.py", "--abi", ROOT / "sdk/csharp/abi.json",
                    "--description", description, "--out", out / "language", "--platform", "windows",
                    "--digest", hashlib.sha256(data).hexdigest(), "--build-id", fixture["VALID_BUILD_ID"]],
                   cwd=out, check=True)
    (out / "packages.hpp").write_text(
        '#pragma once\n#include "application.hpp"\nnamespace nova::app {\n'
        'inline constexpr uint32_t kAbi = 1;\ninline constexpr Package kPackages[2]{};\n}\n', encoding="utf-8")
    shell = ROOT / "shells/windows_dx12/library"
    includes = [out, out / "language/include", shell, ROOT / "templates/library/shared",
                ROOT / "engine/scripting/language/public", ROOT / "engine/library/public"]
    includes.extend(ROOT / "engine" / module / "library/public" for module in ("scene", "asset", "rendering"))
    subprocess.run(["cl", "/nologo", "/std:c++20", "/W4", "/WX", "/utf-8", "/permissive-", "/GR-", "/EHs-c-",
                    "/Zc:__cplusplus", "/D_HAS_EXCEPTIONS=0", "/DNOVA_LIBRARY_DEVELOPMENT=0",
                    "/DNOVA_LIBRARY_MANAGED=0", '/DNOVA_LIBRARY_BUILD_ID="window-test"',
                    *(f"/I{path}" for path in includes), ROOT / "engine/library/src/runtime.cpp",
                    shell / "window.cpp", shell / "main.cpp", HERE / "window_flow.cpp",
                    "/Fewindow_flow.exe", "/link", "/ENTRY:mainCRTStartup", "user32.lib", "psapi.lib"],
                   cwd=out, check=True, env={**os.environ, "TMP": str(out), "TEMP": str(out)})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    out = parser.parse_args().out.resolve()
    if out.is_relative_to(ROOT):
        parser.error("choose an output outside the source tree")
    out.mkdir(parents=True)
    build(out)
    for mode, expected in (("stop", 0), ("error", 5), ("receipts", 0), ("keyboard", 0)):
        result = subprocess.run([out / "window_flow.exe", mode], cwd=out, capture_output=True, timeout=15)
        (out / f"{mode}.log").write_bytes(result.stdout)
        (out / f"{mode}.err").write_bytes(result.stderr)
        if mode == "keyboard":
            valid = (result.stdout.count(b"WIN_RECEIPT ") == 26 and
                     result.stdout.count(b"frame=0 result=cancelled") == 2 and
                     result.stdout.count(b"frame=1 result=game") == 24)
        elif mode == "receipts":
            valid = (result.stdout.count(b"WIN_RECEIPT ") == 130 and
                     result.stdout.count(b"frame=0 result=cancelled") == 64)
        else:
            valid = (b"WIN_FLOW verified" in result.stdout and b"inputs=133 receipts=133" in result.stdout
                     and b"WIN_RECEIPT serial=133 frame=9 result=cancelled" in result.stdout
                     and result.stderr.count(b"WIN_OVERFLOW ") == 1
                     and (b"WIN_ERROR stage=tick" in result.stderr) == (mode == "error"))
        if result.returncode != expected or not valid:
            raise RuntimeError(f"unexpected {mode} exit {result.returncode}, see {out}")
        print(f"PASS {mode} exit={expected}")


if __name__ == "__main__":
    main()
