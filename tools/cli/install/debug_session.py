"""Run one managed source breakpoint in a verified Windows development package."""
from __future__ import annotations

from contextlib import ExitStack
import ctypes as ct
from ctypes import wintypes as wt
from hashlib import file_digest, sha256
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory, TemporaryFile, gettempdir
from threading import Timer
from time import monotonic, sleep


_TIMEOUT = 45
_ADAPTER_LIBRARIES = ("dbgshim.dll", "ManagedPart.dll", "Microsoft.CodeAnalysis.dll",
                      "Microsoft.CodeAnalysis.CSharp.dll", "Microsoft.CodeAnalysis.Scripting.dll",
                      "Microsoft.CodeAnalysis.CSharp.Scripting.dll")


def _require(condition, reason):
    if not condition:
        raise ValueError(reason)


def _digest(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def _source(project, package, breakpoint):
    name, _, number = breakpoint.replace("\\", "/").rpartition(":")
    parts = name.split("/")
    _require(parts[0] == "Scripts" and name.endswith(".cs")
             and all(part not in ("", ".", "..") and ":" not in part for part in parts)
             and re.fullmatch(r"[1-9][0-9]{0,8}", number),
             "Expected a project-relative breakpoint such as Scripts/Game.cs:13")
    original = project / name
    staged = package.joinpath("src", "project", *parts[1:])
    for path in (original, staged):
        _require(path.is_file() and path.resolve() == path, f"Missing or redirected source: {path}")
    data = original.read_bytes()
    _require(staged.read_bytes() == data, f"Source changed, rebuild the development package: {name}")
    line = int(number)
    _require(line <= len(data.decode("utf-8-sig").splitlines()), f"Line outside source: {breakpoint}")
    return name, staged, line, sha256(data).hexdigest()


def _api(lib, name, result, *args):
    func = getattr(lib, name)
    func.restype, func.argtypes = result, args
    return func


def _checked(result):
    if not result:
        raise ct.WinError(ct.get_last_error())
    return result


class _Limits(ct.Structure):
    """JOBOBJECT_EXTENDED_LIMIT_INFORMATION, with the unused fields grouped."""
    _fields_ = [("times", ct.c_int64 * 2), ("flags", wt.DWORD),
                ("working_set", ct.c_size_t * 2), ("processes", wt.DWORD),
                ("affinity", ct.c_size_t), ("classes", wt.DWORD * 2),
                ("io", ct.c_uint64 * 6), ("memory", ct.c_size_t * 4)]


class _Job:
    """Own the adapter before sending any launch request. Its children inherit the job."""

    def __init__(self, stack, adapter):
        self.stack = stack
        self.kernel = kernel = ct.WinDLL("kernel32", use_last_error=True)
        self.close = _api(kernel, "CloseHandle", wt.BOOL, wt.HANDLE)
        self.wait = _api(kernel, "WaitForSingleObject", wt.DWORD, wt.HANDLE, wt.DWORD)
        create = _api(kernel, "CreateJobObjectW", wt.HANDLE, wt.LPVOID, wt.LPCWSTR)
        configure = _api(kernel, "SetInformationJobObject", wt.BOOL, wt.HANDLE, ct.c_int, wt.LPVOID, wt.DWORD)
        assign = _api(kernel, "AssignProcessToJobObject", wt.BOOL, wt.HANDLE, wt.HANDLE)
        self.handle = _checked(create(None, None))
        stack.callback(self.close, self.handle)
        limits = _Limits(flags=0x2000)  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        _checked(configure(self.handle, 9, ct.byref(limits), ct.sizeof(limits)))
        _checked(assign(self.handle, int(adapter._handle)))
        self.expired = False
        self.terminate = _api(kernel, "TerminateJobObject", wt.BOOL, wt.HANDLE, wt.UINT)

        def timeout():
            self.expired = True
            self.terminate(self.handle, 1)  # Unblock reads and writes even for a non-responsive adapter.

        timer = Timer(_TIMEOUT, timeout)
        timer.start()
        stack.callback(timer.join)
        stack.callback(timer.cancel)

    def _drain(self, process):
        # An invalid breakpoint may leave the target suspended. Wait for the
        # actual process to terminate before trying to remove its CoreCLR DLLs.
        if self.wait(process, 0) == 258:
            _checked(self.terminate(self.handle, 1))
            _require(self.wait(process, 5000) == 0, "Timed out waiting for application exit")

    def target(self, pid, program):
        kernel = self.kernel
        open_process = _api(kernel, "OpenProcess", wt.HANDLE, wt.DWORD, wt.BOOL, wt.DWORD)
        in_job = _api(kernel, "IsProcessInJob", wt.BOOL, wt.HANDLE, wt.HANDLE, ct.POINTER(wt.BOOL))
        image = _api(kernel, "QueryFullProcessImageNameW", wt.BOOL, wt.HANDLE, wt.DWORD,
                     wt.LPWSTR, ct.POINTER(wt.DWORD))
        # Keep the handle through shutdown, preventing reuse of the verified PID.
        process = _checked(open_process(0x101000, False, pid))  # SYNCHRONIZE | QUERY_LIMITED_INFORMATION
        self.stack.callback(self.close, process)
        member = wt.BOOL()
        _checked(in_job(process, self.handle, ct.byref(member)))
        path, size = ct.create_unicode_buffer(32768), wt.DWORD(32768)
        _checked(image(process, 0, path, ct.byref(size)))
        _require(member.value and Path(path.value) == program, "Wrong process reported by the debugger")
        self.stack.callback(self._drain, process)
        return process

    def finish(self, process, pid):
        user = ct.WinDLL("user32", use_last_error=True)
        find = _api(user, "FindWindowExW", wt.HWND, wt.HWND, wt.HWND, wt.LPCWSTR, wt.LPCWSTR)
        owner = _api(user, "GetWindowThreadProcessId", wt.DWORD, wt.HWND, ct.POINTER(wt.DWORD))
        post = _api(user, "PostMessageW", wt.BOOL, wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM)
        query = _api(user, "SendMessageTimeoutW", ct.c_ssize_t, wt.HWND, wt.UINT, wt.WPARAM,
                     wt.LPARAM, wt.UINT, wt.UINT, ct.POINTER(ct.c_size_t))
        # The entry point may stop before the host has created its window.
        while self.wait(process, 50) == 258:  # WAIT_TIMEOUT
            hwnd = None
            while hwnd := find(None, hwnd, "NovaLibraryD3D12", None):
                found = wt.DWORD()
                if owner(hwnd, ct.byref(found)) and found.value == pid:
                    # The development host publishes its present count through this read-only query.
                    count = ct.c_size_t()
                    if not query(hwnd, 0x8113, 2, 0, 2, 100, ct.byref(count)) or not count.value:
                        break
                    _require(owner(hwnd, ct.byref(found)) and found.value == pid, "Application window changed")
                    _checked(post(hwnd, 0x0010, 0, 0))  # Ask the host to drain normally via WM_CLOSE.
                    return "WM_CLOSE", count.value
        return "exited", None


class _Adapter:
    """One outstanding netcoredbg request, interleaved with asynchronous DAP events."""

    def __init__(self, proc):
        self.proc = proc
        self.seq = 0
        self.phase = "start"
        self.events = {}

    def _read(self):
        header = self.proc.stdout.readline(128)
        match = re.fullmatch(rb"Content-Length: *([0-9]{1,8})\r\n", header, re.I)
        _require(match and self.proc.stdout.readline(4) == b"\r\n", "Missing or invalid DAP header")
        size = int(match[1])
        _require(0 < size <= 8 * 1024 * 1024, "Invalid DAP response length")
        payload = self.proc.stdout.read(size)
        _require(len(payload) == size, f"Incomplete DAP response: expected {size} bytes, received {len(payload)}")
        message = json.loads(payload.decode("utf-8"))
        _require(isinstance(message, dict), "Invalid DAP message")
        body = message.get("body", {})
        if message.get("type") == "response":
            seq = message.get("request_seq")
            _require(type(seq) is int and seq == self.seq and message.get("command") == self.phase,
                     "Mismatched DAP response")
            _require(message.get("success") is True, message.get("message", "DAP request failed"))
            return body
        _require(message.get("type") == "event", "Unexpected DAP request")
        name = message["event"]
        if name == "module" and body["module"]["name"] == "Game.dll":
            self.events[name] = body["module"]
        elif name in ("initialized", "process", "breakpoint", "stopped", "continued", "exited", "terminated"):
            self.events[name] = body
        if name == "exited" and self.phase not in ("continue", "continued", "exited"):
            raise ValueError(f"Application exited before breakpoint (code {body.get('exitCode')})")
        if name == "stopped" and self.phase not in ("configurationDone", "stopped"):
            raise ValueError(f"Unexpected stop: {body.get('reason')}")
        return None

    def call(self, command, **arguments):
        self.phase = command
        self.seq += 1
        payload = json.dumps(dict(seq=self.seq, type="request", command=command, arguments=arguments),
                             ensure_ascii=False).encode("utf-8")
        self.proc.stdin.write(f"Content-Length: {len(payload)}\r\n\r\n".encode("ascii") + payload)
        self.proc.stdin.flush()
        while (response := self._read()) is None:
            pass
        return response

    def event(self, name):
        self.phase = name
        while name not in self.events:
            _require(self._read() is None, "Unsolicited DAP response")
        return self.events[name]

    def debug(self, job, program, source, line):
        self.call("initialize", adapterID="coreclr", clientID="nova", pathFormat="path",
                  linesStartAt1=True, columnsStartAt1=True, supportsRunInTerminalRequest=False)
        self.event("initialized")
        self.call("launch", name="Nova", type="coreclr", request="launch", program=str(program),
                  args=[], cwd=str(program.parent), stopAtEntry=False, justMyCode=True, console="internalConsole")
        document = dict(name=source.name, path=str(source))
        response = self.call("setBreakpoints", source=document, breakpoints=[dict(line=line)], sourceModified=False)
        pending, = response["breakpoints"]
        self.call("configurationDone")
        stop = self.event("stopped")
        _require(stop["reason"] == "breakpoint", f"Unexpected stop: {stop['reason']}")
        thread = stop["threadId"]
        pid = self.events["process"]["systemProcessId"]
        _require(type(pid) is int and 0 < pid <= 0xffffffff and type(thread) is int and thread > 0,
                 "Invalid DAP process or thread identifier")
        process = job.target(pid, program)
        # setBreakpoints normally replies "pending" until Game.dll is loaded.
        actual = self.events.get("breakpoint", {}).get("breakpoint", pending)
        hits = stop.get("hitBreakpointIds", [pending["id"]])
        _require(actual["verified"] is True and type(actual["id"]) is int and type(pending["id"]) is int
                 and actual["id"] == pending["id"] and isinstance(hits, list)
                 and all(type(hit) is int for hit in hits) and actual["id"] in hits,
                 "No verified breakpoint at the requested location")
        frames = self.call("stackTrace", threadId=thread, startFrame=0, levels=12)["stackFrames"]
        module = self.events["module"]
        _require(frames and type(module["id"]) in (str, int) and type(frames[0]["moduleId"]) is type(module["id"])
                 and frames[0]["moduleId"] == module["id"]
                 and Path(module["path"]) == program.with_name("Game.dll"), "Unexpected managed module")
        for location in (actual, frames[0]):
            path = location["source"]["path"]
            _require(Path(path) == source,
                     f"Unexpected source {path}, expected {source}. Check the build directory and Game.pdb.")
            _require(type(location["line"]) is int and location["line"] == line,
                     f"Expected {source}:{line}, stopped at {path}:{location['line']}. Choose an executable line.")
        # Remove the breakpoint before resuming a per-frame method.
        self.call("setBreakpoints", source=document, breakpoints=[], sourceModified=False)
        self.call("continue", threadId=thread)
        continued = self.event("continued")
        _require(type(continued["threadId"]) is int and continued["threadId"] == thread, "Different thread resumed")
        self.phase = "window shutdown"
        shutdown, presented = job.finish(process, pid)
        code = self.event("exited")["exitCode"]
        _require(type(code) is int and code == 0, f"Application exit code {code}")
        self.event("terminated")
        self.call("disconnect", terminateDebuggee=False)
        _require(job.wait(process, 3000) == 0, "Application still running after disconnect")
        return dict(processId=pid, threadId=thread, reason=stop["reason"], breakpoint=actual,
                    module=module, stackTrace=frames, continued=True, shutdown=shutdown,
                    presented=presented, exitCode=code)


def _cleanup(temp):
    # An adapter that exited during startup may still have a memory-mapped
    # runtime library being released by Windows. Keep retries local and bounded.
    deadline = monotonic() + 5
    while True:
        try:
            temp.cleanup()
            return
        except PermissionError:
            if monotonic() >= deadline:
                raise
            sleep(0.05)


def _scratch(stack, out, project, package, *, ascii_only=True):
    # gettempdir() may probe its candidates by writing a file. Check the
    # developer's explicit directories first, including their resolved parents.
    choices = [os.getenv(key) for key in ("TMPDIR", "TEMP", "TMP")]
    if not any(choices):
        choices.append(gettempdir())
    if out:
        choices.append(out.parent)
    for choice in dict.fromkeys(filter(None, choices)):
        root = Path(choice).resolve()
        if ascii_only and not str(root).isascii():
            continue
        if (any(root.is_relative_to(p) for p in (project, package))
                or any((p / name).is_file() for p in (root, *root.parents)
                       for name in ("nova.project.json", "sdk.json", "kit.json", "receipt.json"))):
            continue
        try:
            temp = TemporaryDirectory(prefix="nova-debug-", dir=root)
        except OSError:
            continue
        stack.callback(_cleanup, temp)
        return Path(temp.name)
    kind = "ASCII directory" if ascii_only else "directory"
    raise ValueError(f"Set TEMP to a writable {kind} outside SDKs, packages and projects, "
                     f"or choose --out under such an existing {kind}.")


def _copy_debugger(debugger, folder):
    # Only relocate the files used by the Windows netcoredbg distribution.
    folder.mkdir()
    for source in (debugger, *(debugger.parent / name for name in _ADAPTER_LIBRARIES)):
        if source.is_file():
            target = folder / source.name
            shutil.copyfile(source, target)
            _require(_digest(target) == _digest(source), f"Debugger file changed: {source}")
    return folder / debugger.name


def run(*, project: Path, package: Path, debugger: Path, breakpoint: str, out: Path | None) -> dict:
    """The caller verifies the development receipt, project inputs and output location."""
    _require(os.name == "nt", "Windows is required for debugging this package")
    project, package = project.resolve(strict=True), package.resolve(strict=True)
    debugger = debugger.resolve(strict=True)
    _require(debugger.is_file() and debugger.name.lower() == "netcoredbg.exe", "Expected netcoredbg.exe")
    program = package / "app" / "NovaGame.exe"
    _require(program.is_file() and program.resolve() == program, f"Invalid application: {program}")
    target = _source(project, package, breakpoint)
    name, source, line, digest = target
    if out is not None:
        out = out.resolve()
        _require(not out.exists() and not any(out.is_relative_to(root) for root in (project, package)),
                 "Choose a new output directory outside the project and package")
    raw = (package / "receipt.json").read_bytes()
    receipt = json.loads(raw)
    expected = receipt["files"]
    _require(receipt["inputs"]["project"].get(name.removeprefix("Scripts/")) == digest,
             f"The requested source does not match this development build: {name}")
    _require("Game.pdb" in expected, "Development package is missing Game.pdb")
    debugger_digest = _digest(debugger)
    with ExitStack() as work:
        # netcoredbg 3.2 cannot load its managed helper or CoreCLR from a
        # non-ASCII path. Preserve the original PDB document names in all cases.
        copied = not str(program).isascii()
        copied_debugger = not str(debugger).isascii()
        temp = _scratch(work, out, project, package, ascii_only=copied or copied_debugger)
        if copied_debugger:
            debugger = _copy_debugger(debugger, temp / "debugger")
        if copied:
            app = temp / "app"
            shutil.copytree(program.parent, app)
            actual = {p.relative_to(app).as_posix(): _digest(p) for p in app.rglob("*") if p.is_file()}
            _require(actual == expected, "Temporary debugger copy does not match the package receipt")
            program = app / program.name
        _require(_digest(debugger) == debugger_digest, "Debugger changed before launch")
        result = _launch(program, debugger, breakpoint, source, line, temp)
    _require(target == _source(project, package, breakpoint), "Source changed during debugging")
    result.update(source=name, line=line, sourceSha256=digest, debuggerSha256=debugger_digest,
                  temporaryCopy=copied, temporaryDebuggerCopy=copied_debugger,
                  receipt=sha256(raw).hexdigest(), buildId=receipt["buildId"],
                  assemblySha256=expected["Game.dll"], symbolsSha256=expected["Game.pdb"])
    if out is not None:
        out.mkdir(parents=True)
        with (out / "debug.json").open("x", encoding="utf-8") as stream:
            json.dump(result, stream, indent=2, ensure_ascii=False, allow_nan=False)
            stream.write("\n")
    return result


def _launch(program, debugger, breakpoint, source, line, temp):
    runtime = str(program.parent / "dotnet")
    env = dict(os.environ, DOTNET_ROOT=runtime, DOTNET_ROOT_X64=runtime,
               TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp))
    with TemporaryFile(dir=temp) as errors, subprocess.Popen(
            [debugger, "--interpreter=vscode"], cwd=debugger.parent, env=env,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=errors,
            creationflags=subprocess.CREATE_NO_WINDOW) as proc:
        adapter = _Adapter(proc)
        job = None
        try:
            with ExitStack() as stack:
                job = _Job(stack, proc)
                result = adapter.debug(job, program, source, line)
                proc.stdin.close()
                _require(proc.wait(timeout=5) == 0, "Debugger failed to exit cleanly")
        except (OSError, ValueError, KeyError, TypeError, AttributeError, subprocess.TimeoutExpired) as error:
            errors.seek(0)
            detail = errors.read(1024).decode("utf-8", errors="replace").strip()
            reason = f"timeout after {_TIMEOUT}s" if job and job.expired else str(error)
            raise ValueError(f"Debug {breakpoint} during {adapter.phase}: {reason} {detail}".rstrip()) from error
        finally:
            if proc.poll() is None:
                proc.kill()
    return result
