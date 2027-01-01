"""Build the S3 surface and run CPU checks only. Does not open an HWND or GPU device."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(ROOT / "tools/binding_generator"))
from project_build import _run, _version


def digest(file):
    return sha256(file.read_bytes()).hexdigest()


def check(sdk, type_bin, dotnet, out):
    if out.is_relative_to(ROOT) or out.is_relative_to(sdk) or out.is_relative_to(type_bin):
        raise ValueError("Choose a new output directory outside the checkout and installed inputs.")
    inputs = [sdk / "sdk.json", type_bin / "Nova.Language.dll"]
    inputs.extend(sdk / f"native-sdk/{name}/lib/nova_{name}.lib" for name in ("runtime", "resources", "direct"))
    pins = {path.name: digest(path) for path in inputs}
    out.mkdir(parents=True)
    version = _version(out, dotnet, target=True)
    home = str(out / "home")
    native = out / "native"
    with (out / "native.log").open("xb") as log:
        for command in [
            ["cmake", "-S", HERE / "native", "-B", native, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             "-DNovaSdkRoot=" + str(sdk), "-DNOVA_VIEW_CPU_CHECKS=ON"],
            ["cmake", "--build", native, "--parallel", "2"],
            ["ctest", "--test-dir", native, "--no-tests=error", "-V"],
        ]:
            subprocess.run(command, cwd=out, env=dict(os.environ, TMP=home, TEMP=home, TMPDIR=home),
                           check=True, timeout=240, stdout=log, stderr=subprocess.STDOUT)
    config = out / "NuGet.Config"
    config.write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    build = _run(out, "build_failed", dotnet, "build", HERE / "checks/Checks.csproj", "-c", "Release",
                 "--disable-build-servers", "--configfile", config, "--artifacts-path", out / "managed",
                 "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false",
                 "-p:ImportDirectoryBuildTargets=false", "-p:ImportDirectoryPackagesProps=false",
                 "-p:TypeBin=" + str(type_bin))
    (out / "managed.log").write_text(build, encoding="utf-8")
    target = out / "managed/bin/Checks/release"
    library = native / "LiveDirect.dll"
    shutil.copyfile(library, target / library.name)
    if digest(target / "Nova.Language.dll") != pins["Nova.Language.dll"]:
        raise ValueError("Unexpected managed language assembly.")
    result = _run(out, "checks_failed", dotnet, target / "Checks.dll").strip()
    if any(digest(p) != pins[p.name] for p in inputs) or digest(library) != digest(target / library.name):
        raise ValueError("Input or native library changed during checks.")
    return dict(ok=True, scope="cpu", dotnet=version, inputs=pins, native=str(library),
                nativeSha256=digest(library), checks=result)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("sdk", "type-bin", "dotnet", "out"):
        parser.add_argument("--" + name, required=True, type=lambda value: Path(value).resolve())
    try:
        print(json.dumps(check(**vars(parser.parse_args())), ensure_ascii=False))
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print(json.dumps(dict(ok=False, error=str(error)), ensure_ascii=False))
        sys.exit(2)
