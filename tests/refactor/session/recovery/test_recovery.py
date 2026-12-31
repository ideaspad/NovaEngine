"""Windows local IPC and queue tests with a counter. No graphics, gameplay or device claims."""

import argparse
from contextlib import contextmanager
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import threading
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
BRIDGE = ROOT / "engine/bridges/dev_session"
FIELDS = ("session", "buildId", "runtimeId", "generation", "contentRevision", "mountGeneration")

# This alternative project has no RewardCards, renderer, window or readback.
# The transport and command history sources are exactly the ones in the device build.
COUNTER = """using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using System.Threading.Tasks;
using Nova.Development;

internal sealed class Counter : IObservedProject
{
    private int count, copies;
    private bool failed;
    public IReadOnlyList<string> Commands { get; } = ["advance", "lose"];
    private static Observation Snapshot(int n) =>
        new(JsonSerializer.SerializeToElement(new { count = n }),
            JsonSerializer.SerializeToElement(new { id = 5, runtimeGeneration = 7, mount = 9,
                build = "counter", revision = "fixture", frame = n + 1, readback = "failed" }));
    public Observation Current { get; private set; } = Snapshot(0);
    public Observation Execute(string command, Action dispatched)
    {
        dispatched();
        Console.Error.WriteLine(command);
        System.Threading.Thread.Sleep(25);
        Current = Snapshot(++count);
        if (command == "lose") throw new EndOfStreamException();
        return Current;
    }
    public JsonElement Recapture(JsonElement frame)
    {
        if (frame.GetProperty("frame").GetInt32() == 3 && !failed)
        {
            failed = true;
            throw new IOException();
        }
        return JsonSerializer.SerializeToElement(new { copies = ++copies });
    }
    public static Task Main(string[] args) =>
        LocalSession.Run(Guid.NewGuid().ToString("N"), new Counter(), args.Length == 1);
}
"""


def require(good, msg):
    if not good:
        raise ValueError(msg)


def build(dotnet, root, env):
    src = root / "counter"
    src.mkdir()
    summary = {}
    for item in (BRIDGE / "LocalSession.cs", BRIDGE / "CommandHistory.cs", HERE / "Recovery.csproj"):
        dest = src / item.name
        shutil.copyfile(item, dest)
        summary[item.name] = sha256(dest.read_bytes()).hexdigest()
    (src / "RewardHost.cs").write_text(COUNTER, "utf-8")
    config = src / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", "utf-8")
    with (root / "build.log").open("xb") as log:
        subprocess.run([dotnet, "build", src / "Recovery.csproj", "--configuration", "Release",
                        "--disable-build-servers", "--output", root / "app", f"-p:RestoreConfigFile={config}",
                        "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false",
                        "-p:ImportDirectoryBuildTargets=false"], cwd=src, env=env, stdout=log,
                       stderr=subprocess.STDOUT, check=True, timeout=120)
    return summary


@contextmanager
def connect(endpoint):
    until = time.monotonic() + 10
    while True:
        try:
            channel = open("\\\\.\\pipe\\" + endpoint["pipe"], "r+b", buffering=0)
            break
        except OSError as error:
            if time.monotonic() >= until or getattr(error, "winerror", None) not in (None, 2, 231):
                raise
            time.sleep(.025)
    with channel:
        yield channel


def rpc(pipe, request, result="ok", reason="none", phase=None):
    wire = request if isinstance(request, bytes) else json.dumps(request).encode()
    require(pipe.write(wire + b"\n") == len(wire) + 1, "short write")
    reply = json.loads(pipe.readline())
    require(reply["result"] == result and reply["reason"] == reason and
            (phase is None or reply["phase"] == phase), f"unexpected response: {reply}")
    return reply


def exercise(endpoint, writable):
    identity = {k: endpoint[k] for k in FIELDS}
    hello = dict(op="hello", protocol=2, session=identity["session"])

    def op(name, seq, command=None):
        return dict(identity, op=name, seq=seq) | ({"command": command} if command else {})

    def execute(channel, seq, command):
        rpc(channel, op("submit", seq, command), phase="queued")
        rpc(channel, op("execute", seq, command), phase="running")
        return json.loads(channel.readline())

    with connect(endpoint) as client:
        rpc(client, op("query", 0), "expired", "session")
        rpc(client, dict(hello, protocol=1), "invalid", "protocol")
        rpc(client, dict(hello, session="wrong"), "expired", "session")
        first = rpc(client, hello)
        rpc(client, hello, "conflict", "connected")
        require(first["capabilities"]["control"] is writable and first["state"] == {"count": 0}, "wrong role")
        if not writable:
            for request in (op("submit", 1, "advance"), op("execute", 1, "advance"),
                            op("cancel", 1), op("capture", 1)):
                rpc(client, request, "denied", "read_only")
            return rpc(client, op("query", 0))["state"]
        for key in FIELDS:
            request = op("submit", 1, "advance")
            request[key] = "x" if isinstance(request[key], str) else request[key] + 1
            rpc(client, request, "expired", "session" if key == "session" else "target")
        rpc(client, b"x" * 4097, "invalid", "syntax")
        rpc(client, b'{"op":"query","op":"cancel"}', "invalid", "syntax")
        rpc(client, dict(op("query", 0), extra=True), "invalid", "syntax")
        for invalid in (0, -1, 1.5, True, 1 << 53):
            rpc(client, op("submit", invalid, "advance"), "invalid", "syntax")
        rpc(client, op("submit", 1, "other"), "invalid", "command")
        rpc(client, op("submit", 2, "advance"), "conflict", "sequence")
        rpc(client, op("execute", 1, "advance"), "missing", "sequence")
        rpc(client, op("submit", 1, "advance"), phase="queued")
        rpc(client, op("submit", 2, "advance"), "busy", "pending")
        rpc(client, op("submit", 1, "lose"), "conflict", "payload")
        rpc(client, op("execute", 1, "lose"), "conflict", "payload")
        rpc(client, op("cancel", 1), reason="cancelled", phase="cancelled")
        rpc(client, op("execute", 1, "advance"), reason="cancelled", phase="cancelled")
        rpc(client, op("submit", 2, "advance"), phase="queued")
        client.write(json.dumps(op("execute", 2, "advance")).encode())  # No newline, no execution.

    with connect(endpoint) as client:
        rpc(client, hello)
        rpc(client, op("query", 2), reason="disconnected", phase="cancelled")
        rpc(client, op("submit", 3, "advance"), phase="queued")
        rpc(client, op("execute", 3, "advance"), phase="running")
        # Drop this connection before the project returns its committed state.
    with connect(endpoint) as client:
        rpc(client, hello)
        known = rpc(client, op("query", 3), phase="done")
        require(known["state"] == {"count": 1} and known["capture"] is None, "lost committed action")
        rpc(client, op("cancel", 3), "conflict", "too_late")
        original = rpc(client, op("execute", 3, "advance"), phase="done")
        require(original["receipt"] == known["receipt"], "wrong original")
        a = rpc(client, op("capture", 3), phase="done")
        require(a == rpc(client, op("capture", 3)) and a["capture"]["copies"] == 1, "duplicate capture")
        require(original == rpc(client, op("execute", 3, "advance")), "supplement replaced the original")
        second = execute(client, 4, "advance")
        rpc(client, op("capture", 4), "failed", "readback")
        require(second == rpc(client, op("execute", 4, "advance")), "lost receipt on failure")
        copied = rpc(client, op("capture", 4), phase="done")
        require(copied["capture"] == {"copies": 2}, "retry did not supplement exactly once")
        execute(client, 5, "advance")
        execute(client, 6, "advance")
        rpc(client, op("capture", 5), "expired", "frame")
        for seq in range(7, 39):
            rpc(client, op("submit", seq, "advance"))
            rpc(client, op("cancel", seq), reason="cancelled")
        rpc(client, op("execute", 6, "advance"), "expired", "history")
        rpc(client, op("query", 7), reason="cancelled", phase="cancelled")
        require(rpc(client, op("query", 0))["state"] == {"count": 4}, "unexpected replay")
        uncertain = execute(client, 39, "lose")
        require(uncertain["phase"] == "unknown" and uncertain["business"] == "unknown", "lost response")
        require(uncertain == rpc(client, op("execute", 39, "lose"), "failed", "unknown"), "repeated unknown")
    with connect(endpoint) as client:
        rpc(client, hello)
        rpc(client, op("query", 39), "failed", "unknown", "unknown")
        rpc(client, op("submit", 40, "advance"), "failed", "unknown")
        rpc(client, op("query", 0), "failed", "unknown")
    return {"knownExecutions": 4, "unknownExecutions": 1}


def inspect(dotnet, root, env, control):
    log = root / ("control.log" if control else "read.log")
    argv = [dotnet, root / "app/Recovery.dll"] + (["control"] if control else [])
    with log.open("xb") as errors, subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                                   stderr=errors, cwd=root, env=env) as process:
        timer = threading.Timer(90, process.kill)
        timer.start()
        try:
            endpoint = json.loads(process.stdout.readline())
            result = exercise(endpoint, control)
        finally:
            process.stdin.close()
            process.wait(timeout=95)
            timer.cancel()
        require(process.returncode == 0, "counter child failed")
    calls = [row for row in log.read_text("utf-8").splitlines() if row in ("advance", "lose")]
    require(calls == (["advance"] * 4 + ["lose"] if control else []), "wrong call count")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dotnet", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    root = args.out.resolve()
    require(os.name == "nt" and not root.is_relative_to(ROOT), "requires Windows and a new outside directory")
    dotnet = args.dotnet.resolve(strict=True)
    root.mkdir(parents=True)
    tmp = root / "tmp"
    tmp.mkdir()
    env = dict(os.environ, DOTNET_CLI_HOME=str(tmp), TMPDIR=str(tmp), TEMP=str(tmp), TMP=str(tmp),
               NUGET_PACKAGES=str(tmp / "packages"), DOTNET_NOLOGO="1", DOTNET_CLI_TELEMETRY_OPTOUT="1",
               DOTNET_GENERATE_ASPNET_CERTIFICATE="false", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true")
    report = dict(scope="Windows named pipe with CPU counter only", source=build(dotnet, root, env),
                  read=inspect(dotnet, root, env, False), control=inspect(dotnet, root, env, True))
    (root / "summary.json").write_text(json.dumps(report, indent=2) + "\n", "utf-8")
    print("PASS", root / "summary.json")


if __name__ == "__main__":
    main()
