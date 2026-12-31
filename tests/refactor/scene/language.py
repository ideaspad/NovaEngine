"""Install and relocate the public Windows SDK used by the managed scene tests."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
CS = ROOT / "sdk/csharp"
SHARE = Path("share/NovaLanguage")
SOURCES = ("Nova.Game.cs", "Nova.Spatial.cs", "Nova.Language.cs", "Nova.Language.g.cs")


def verify(path: Path) -> Path:
    """Accept a read-only installed SDK only if its managed inputs match this checkout."""
    share = path.resolve(strict=True)
    if not path.is_absolute() or share.is_relative_to(ROOT) or share.parent.name != "share" or share.name != "NovaLanguage":
        raise ValueError("expected an absolute installed share/NovaLanguage directory outside the repository")
    manifest = json.loads((share / "manifest.json").read_bytes())
    build_id = manifest.get("buildId", "")
    if manifest.get("platform") != "windows" or not re.fullmatch("[0-9a-f]{64}", build_id):
        raise ValueError("expected a Windows NovaLanguage manifest with a build ID")
    # Derive the expected no-Halo bindings from the current public generator.
    # Never execute scripts from a supplied installation or compile the reference output.
    with tempfile.TemporaryDirectory() as scratch:
        subprocess.run([sys.executable, "-I", "-B", CS / "generate.py", "--no-halo",
                        "--platform", "windows", "--build-id", build_id, "--out", scratch], check=True)
        for name in (*SOURCES, "manifest.json", "abi.json"):
            expected = CS if name in ("Nova.Game.cs", "Nova.Spatial.cs") else Path(scratch)
            installed = share / name
            if installed.resolve(strict=True).parent != share or installed.read_bytes() != (expected / name).read_bytes():
                raise ValueError(f"incompatible NovaLanguage file: {name}")
    return share


def install(out: Path, dotnet: Path) -> Path:
    out = out.resolve()
    if out.is_relative_to(ROOT) or ROOT.is_relative_to(out):
        raise ValueError("use a fresh output directory outside the repository")
    out.mkdir(parents=True)
    temp = out / "temp"
    temp.mkdir()
    env = dict(os.environ, TMP=str(temp), TEMP=str(temp), TMPDIR=str(temp), DOTNET_CLI_HOME=str(temp),
               DOTNET_ROOT=str(dotnet.resolve(strict=True).parent), PYTHONDONTWRITEBYTECODE="1",
               MSBUILDDISABLENODEREUSE="1")

    def run(label, *args):
        command = ["cmake", *map(str, args)]
        with (out / "commands.jsonl").open("a", encoding="utf-8") as file:
            print(json.dumps(command), file=file)
        log = out / f"{label}.log"
        with log.open("wb") as stream:
            result = subprocess.run(command, cwd=out, env=env, stdout=stream, stderr=subprocess.STDOUT, timeout=180)
        if result.returncode:
            raise RuntimeError(f"{label} failed, see {log}")

    prefix = out / "prefix"
    for name, source, options in (
            ("runtime", "cmake/library", []),
            ("language", "engine/scripting/language", ["-DNOVA_LANGUAGE_HALO=OFF",
                f"-DPython3_EXECUTABLE={sys.executable}", f"-DNovaRuntime_DIR={prefix / 'lib/cmake/NovaRuntime'}"])):
        build = out / name
        run(name + "-configure", "-S", ROOT / source, "-B", build, "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_INSTALL_PREFIX={prefix}", *options)
        run(name + "-install", "--build", build, "--config", "Release", "--target", "install")
    return verify(prefix.rename(out / "moved SDK") / SHARE)
