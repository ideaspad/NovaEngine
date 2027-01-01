"""Build and drive the two real C# consumers. All artifacts stay in caller-owned fresh directories."""
from hashlib import sha256
import json
import os
from pathlib import Path
from subprocess import PIPE, Popen, run, TimeoutExpired
from threading import Timer


HERE = Path(__file__).resolve().parent
LIBRARIES = ("Nova.Language", "Nova.Scene", "Nova.Assets", "Nova.SceneAssets", "Game.Types", "Game.Factory")


def _environment(dotnet, out):
    env = dict(os.environ, DOTNET_ROOT=str(dotnet.parent), DOTNET_ROOT_X64=str(dotnet.parent),
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
               DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1", DOTNET_CLI_USE_MSBUILD_SERVER="0",
               MSBUILDDISABLENODEREUSE="1", NUGET_CERT_REVOCATION_MODE="offline")
    env["PATH"] = str(dotnet.parent) + os.pathsep + env.get("PATH", "")
    for key in ("DOTNET_CLI_HOME", "NUGET_PACKAGES", "NUGET_HTTP_CACHE_PATH", "NUGET_SCRATCH", "TEMP"):
        (out / key).mkdir()
        env[key] = str(out / key)
    env["TMP"] = env["TMPDIR"] = env["TEMP"]
    return env


def _command(out, args):
    args = list(map(str, args))
    (out / "command.json").write_text(json.dumps(args, indent=2) + "\n", encoding="utf-8")
    return args


def build_probe(dotnet: Path, type_bin: Path, game: str, profile: str, out: Path) -> Path:
    if game not in ("starfall", "starport") or profile not in ("preview", "pack"):
        raise ValueError("expected starfall/starport and preview/pack")
    dotnet, type_bin, out = Path(dotnet).resolve(strict=True), Path(type_bin).resolve(strict=True), Path(out).resolve()
    out.mkdir(parents=True)
    expected = {name + ".dll": sha256((type_bin / (name + ".dll")).read_bytes()).hexdigest() for name in LIBRARIES}
    args = _command(out, [dotnet, "build", HERE / "Probe.csproj", "-c", "Release", "--disable-build-servers",
                          "--artifacts-path", out / "build", "--output", out / "app",
                          "-p:UseSharedCompilation=false", "-p:TypeBin=" + str(type_bin),
                          "-p:Game=" + game, "-p:Profile=" + profile])
    result = run(args, cwd=out, env=_environment(dotnet, out), capture_output=True, timeout=300)
    (out / "stdout.log").write_bytes(result.stdout)
    (out / "stderr.log").write_bytes(result.stderr)
    if result.returncode:
        raise RuntimeError(f"consumer build failed ({result.returncode}), see {out}")
    for name, digest in expected.items():
        if sha256((out / "app" / name).read_bytes()).hexdigest() != digest:
            raise ValueError(f"unexpected {name} in {out}")
    (out / "libraries.json").write_text(json.dumps(expected, indent=2) + "\n", encoding="utf-8")
    return (out / "app" / "Probe.dll").resolve(strict=True)


class Probe:
    """One line per request, one persistent process. Inspect response['ok'] on each request."""

    def __init__(self, dotnet: Path, dll: Path, out: Path):
        self.dotnet = Path(dotnet).resolve(strict=True)
        self.dll = Path(dll).resolve(strict=True)
        self.out = Path(out).resolve()
        self.out.mkdir(parents=True)

    def __enter__(self):
        args = _command(self.out, [self.dotnet, self.dll])
        with (self.out / "stderr.log").open("wb") as error:
            self.process = Popen(args, cwd=self.out, env=_environment(self.dotnet, self.out), stdin=PIPE,
                                 stdout=PIPE, stderr=error, text=True, encoding="utf-8")
        return self

    def request(self, request: dict) -> dict:
        line = json.dumps(request, allow_nan=False) + "\n"
        with (self.out / "requests.jsonl").open("a", encoding="utf-8") as stream:
            stream.write(line)
        proc = self.process
        timeout = Timer(120, proc.kill)
        timeout.start()
        try:
            proc.stdin.write(line)
            proc.stdin.flush()
            result = proc.stdout.readline()
        finally:
            timeout.cancel()
        if not result:
            raise RuntimeError(f"no response from process {proc.pid}, see {self.out}")
        with (self.out / "responses.jsonl").open("a", encoding="utf-8") as stream:
            stream.write(result)
        return json.loads(result)

    def __exit__(self, kind, value, traceback):
        proc = self.process
        try:
            proc.stdin.close()
            code = proc.wait(timeout=30)
            if code and kind is None:
                raise RuntimeError(f"consumer exited with {code}, see {self.out}")
        except TimeoutExpired:
            proc.kill()
            proc.wait()
            raise
        finally:
            proc.stdout.close()
