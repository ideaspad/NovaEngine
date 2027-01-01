"""Own a fresh build and one direct child handle at a time."""
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys
from threading import Timer
from uuid import uuid4

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(ROOT / "tests/play/types/consumer"))
from probe import _environment


def require(condition, detail):
    if not condition:
        raise AssertionError(detail)


def dump(path, data):
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def sources():
    files = [HERE / name for name in ("run.py", "driver.py", "Faults.csproj", "Worker.cs")]
    files += [HERE.parent / "starfall/StarfallClaims.cs", ROOT / "games/Starfall/Scripts/Simulation.cs",
              ROOT / "tests/play/types/consumer/probe.py"]
    return {p.relative_to(ROOT).as_posix(): sha256(p.read_bytes()).hexdigest() for p in files}


def build(dotnet, out):
    config = out / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", "utf-8")
    env = _environment(dotnet, out)
    sdk = subprocess.check_output([dotnet, "--version"], env=env, cwd=out, text=True).strip()
    cmd = [dotnet, "build", HERE / "Faults.csproj", "-c", "Release", "--disable-build-servers",
           "-m:1", "--configfile", config, "--artifacts-path", out / "build", "--output", out / "app",
           "-p:UseSharedCompilation=false", "-p:NuGetAudit=false"]
    inputs = sources()
    dump(out / "inputs.json", dict(sdk=sdk, command=list(map(str, cmd)), sources=inputs))
    with (out / "build.log").open("wb") as log:
        subprocess.run(cmd, cwd=out, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=300, check=True)
    require(inputs == sources(), "source changed during build")
    return [dotnet, out / "app/Faults.dll"], env


class Trial:
    def __init__(self, path, command, env):
        self.path, self.command, self.env = path, command, env
        self.state = path / "state"
        self.state.mkdir(parents=True)
        self.steps = []

    def record(self, action, pid=None, code=None, reply=None):
        shot = self.path / "shots" / action
        shot.mkdir(parents=True)
        files = {}
        # A live writer intentionally denies reads of its empty lock file on Windows.
        writer_size = (self.state / ".writer").stat().st_size
        require(writer_size == 0, "unexpected account lock")
        for path in sorted(self.state.rglob("*")):
            if path == self.state / ".writer":
                continue
            if path.is_file():
                rel = path.relative_to(self.state)
                data = path.read_bytes()
                (shot / rel).parent.mkdir(parents=True, exist_ok=True)
                (shot / rel).write_bytes(data)
                files[rel.as_posix()] = sha256(data).hexdigest()
        events = reply["events"] if reply else []
        step = dict(action=action, pid=pid, exitCode=code, events=events, sends=events.count("after-send"),
                    queries=events.count("query"), reply=reply, files=files, writerSize=writer_size)
        with (self.path / "steps.jsonl").open("a", encoding="utf-8") as log:
            log.write(json.dumps(step) + "\n")
        self.steps.append(step)
        return step

    def call(self, action, op=None, request="", *, cut="", route="", minimum=8, activity="trial-01", error=None):
        token = uuid4().hex
        op = op or action
        args = [*self.command, token, op, request, cut, route, str(minimum), activity]
        with (self.path / "stderr.log").open("ab") as log, subprocess.Popen(
            args, cwd=self.path, env=self.env, stdout=subprocess.PIPE, stderr=log, stdin=subprocess.PIPE,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0)
        ) as child:
            timeout = Timer(60, child.kill)
            timeout.start()
            try:
                line = child.stdout.readline()
                timeout.cancel()
                require(line, (action, "worker closed pipe", child.poll()))
                reply = json.loads(line)
                require((reply["pid"], reply["token"], reply["op"]) == (child.pid, token, op), reply)
                if cut and reply["status"] == "paused":
                    require(child.poll() is None and reply["events"][-1] == cut, reply)
                    paused = self.record("paused", child.pid, None, reply)
                    child.kill()  # The handle belongs to this Popen, never looked up by PID.
                    code = child.wait(timeout=15)
                    step = self.record("killed", child.pid, code)
                    require(code != 0 and paused["files"] == step["files"], step)
                    return paused
                code = child.wait(timeout=15)
                step = self.record(action, child.pid, code, reply)
                require(code == 0 and not cut and reply["error"] == error and
                        reply["status"] == ("refused" if error else "done"), step)
                return step
            finally:
                timeout.cancel()
                if child.poll() is None:
                    child.kill()
                    child.wait(timeout=15)
