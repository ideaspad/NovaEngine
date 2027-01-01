"""PLKIT-02. Replay netcoredbg's DAP messages without Windows, a debugger or a game."""
from contextlib import ExitStack
from hashlib import sha256
from io import BytesIO
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[3]
with patch.object(sys, "path", [str(ROOT / "tools/cli/install"), *sys.path]):
    import debug_session


SCRIPT = "Features/试验 文件.cs"
POINT = f"Scripts/{SCRIPT}:2"


def packet(**message):
    data = json.dumps(message, ensure_ascii=False).encode("utf-8")
    return f"Content-Length: {len(data)}\r\n\r\n".encode("ascii") + data


def response(seq, command, **body):
    return packet(type="response", request_seq=seq, command=command, success=True, body=body)


def event(name, **body):
    return packet(type="event", event=name, body=body)


def transcript(program, source, *, bound=None, frame=None, module=None, hit=None, resumed=42, code=0):
    location = dict(source=dict(path=str(source)), line=2)
    actual = dict(location, id=1, verified=True) | (bound or {})
    top = dict(location, moduleId="game", name="Trial.Change") | (frame or {})
    game = dict(name="Game.dll", path=str(program.with_name("Game.dll")), id="game") | (module or {})
    stop = dict(reason="breakpoint", threadId=42)
    if hit is not None:  # netcoredbg may omit the optional hit list.
        stop["hitBreakpointIds"] = [hit]
    return b"".join((
        response(1, "initialize"), event("initialized"), response(2, "launch"),
        response(3, "setBreakpoints", breakpoints=[dict(id=1, verified=False)]),
        event("process", systemProcessId=31), response(4, "configurationDone"),
        event("module", module=game), event("breakpoint", reason="changed", breakpoint=actual),
        event("module", module=dict(name="System.Runtime.dll")),
        event("stopped", **stop),
        response(5, "stackTrace", stackFrames=[top]), response(6, "setBreakpoints", breakpoints=[]),
        event("continued", threadId=resumed), response(7, "continue"),
        event("exited", exitCode=code), event("terminated"), response(8, "disconnect"),
    ))


class DebugSession(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.root.is_relative_to(ROOT), "use an external temporary directory")
        self.project, self.package = self.root / "工程 一", self.root / "开发 包"
        self.debugger, self.out = self.root / "工具/netcoredbg.exe", self.root / "调试 结果"
        self.original = self.project / "Scripts" / SCRIPT
        self.staged = self.package / "src/project" / SCRIPT
        self.source = "// 入口\r\nTrial.Change();\r\n".encode("utf-8-sig")
        for path, data in ((self.original, self.source), (self.staged, self.source), (self.debugger, b"dbg")):
            path.parent.mkdir(parents=True)
            path.write_bytes(data)
        app = self.package / "app"
        app.mkdir()
        files = {}
        for name in ("NovaGame.exe", "Game.dll", "Game.pdb"):
            data = name.encode("ascii")
            (app / name).write_bytes(data)
            files[name] = sha256(data).hexdigest()
        inputs = dict(project={SCRIPT: sha256(self.source).hexdigest()})
        receipt = dict(files=files, inputs=inputs, buildId="b" * 64)
        (self.package / "receipt.json").write_text(json.dumps(receipt), encoding="utf-8")

        # Keep the native process boundary and the host's choice of ASCII temp root out of this test.
        host = SimpleNamespace(name="nt", environ={}, getenv=lambda key: None)
        self.enterContext(patch.object(debug_session, "os", host))
        self.enterContext(patch.object(debug_session.subprocess, "CREATE_NO_WINDOW", 0x08000000, create=True))
        self.popen = self.enterContext(patch.object(debug_session.subprocess, "Popen"))
        self.proc = self.popen.return_value.__enter__.return_value
        self.proc.wait.return_value = self.proc.poll.return_value = 0
        self.job = self.enterContext(patch.object(debug_session, "_Job")).return_value
        self.job.expired = False
        self.job.wait.return_value = 0
        self.job.finish.return_value = ("WM_CLOSE", 3)

    def replay(self, messages=None, point=POINT, **changes):
        with (TemporaryDirectory(dir=self.root) as scratch,
              patch.object(debug_session, "_scratch", return_value=Path(scratch))):
            self.program = Path(scratch) / "app/NovaGame.exe"
            if messages is None:
                messages = transcript(self.program, self.staged, **changes)
            self.proc.stdout = BytesIO(messages)
            return debug_session.run(project=self.project, package=self.package, debugger=self.debugger,
                                     breakpoint=point, out=self.out)

    def test_pending_breakpoint_resolves_to_original_document_and_resumes_once(self):
        result = self.replay()
        self.assertEqual(json.loads((self.out / "debug.json").read_bytes()), result)
        self.assertEqual(result["sourceSha256"], sha256(self.source).hexdigest())
        self.assertTrue(result["temporaryCopy"] and result["temporaryDebuggerCopy"])
        self.assertEqual(result["stackTrace"][0]["source"]["path"], str(self.staged))
        self.job.target.assert_called_once_with(31, self.program)
        self.assertEqual(self.popen.call_args.kwargs["creationflags"], debug_session.subprocess.CREATE_NO_WINDOW)
        requests = []
        for call in self.proc.stdin.write.call_args_list:
            header, data = call.args[0].split(b"\r\n\r\n")
            self.assertEqual(header, f"Content-Length: {len(data)}".encode("ascii"))
            requests.append(json.loads(data))
        self.assertEqual([r["command"] for r in requests], [
            "initialize", "launch", "setBreakpoints", "configurationDone", "stackTrace",
            "setBreakpoints", "continue", "disconnect"])
        init, launch, set_bp, _, stack, clear, resume, _ = [r["arguments"] for r in requests]
        self.assertTrue(init["linesStartAt1"])
        self.assertFalse(init["supportsRunInTerminalRequest"])
        self.assertEqual(launch["program"], str(self.program))
        self.assertEqual(set_bp["source"]["path"], str(self.staged))
        self.assertEqual(set_bp["breakpoints"], [{"line": 2}])
        self.assertEqual(clear["breakpoints"], [])
        self.assertEqual((stack["threadId"], resume["threadId"]), (42, 42))

    def test_rejects_invalid_or_stale_source_before_launch_then_recovers(self):
        for point, error in (("Scripts/../Game.cs:2", "project-relative"), ("Scripts/Game.cs:0", "project-relative"),
                             (f"Scripts/{SCRIPT}:3", "Line outside")):
            with self.subTest(point=point), self.assertRaisesRegex(ValueError, error):
                self.replay(point=point)
        self.original.write_bytes(b"// changed\nTrial.Change();")
        with self.assertRaisesRegex(ValueError, "Source changed"):
            self.replay()
        self.staged.write_bytes(self.original.read_bytes())
        with self.assertRaisesRegex(ValueError, "does not match this development build"):
            self.replay()
        self.popen.assert_not_called()
        self.assertFalse(self.out.exists())
        self.original.write_bytes(self.source)
        self.staged.write_bytes(self.source)
        self.assertEqual(self.replay(point=POINT.replace("/", "\\"))["line"], 2)

    def test_scratch_skips_project_install_and_package_trees_then_cleans_up(self):
        for marker in ("sdk.json", "kit.json", "receipt.json", "nova.project.json"):
            temp = self.root / marker.removesuffix(".json") / "tmp"
            temp.mkdir(parents=True)
            (temp.parent / marker).touch()
            with self.subTest(marker=marker), patch.object(debug_session, "gettempdir", return_value=str(temp)):
                with ExitStack() as stack:
                    with self.assertRaisesRegex(ValueError, "Set TEMP"):
                        debug_session._scratch(stack, None, self.project, self.package, ascii_only=False)
                    work = debug_session._scratch(stack, self.out, self.project, self.package, ascii_only=False)
                    self.assertEqual(work.parent, self.root)
                    self.assertTrue(work.is_dir())
                self.assertFalse(work.exists())

    def test_rejects_wrong_binding_stack_module_and_completion(self):
        other = dict(path=str(self.root / "另一工程/src/project" / SCRIPT))
        for changes, reason in (
            (dict(bound=dict(verified=False)), "No verified breakpoint"),
            (dict(bound=dict(id=True)), "No verified breakpoint"),
            (dict(hit=True), "No verified breakpoint"),
            (dict(hit=2), "No verified breakpoint"),
            (dict(bound=dict(line=1)), "Choose an executable line"),
            (dict(bound=dict(source=other)), "Unexpected source"),
            (dict(frame=dict(line=1)), "Choose an executable line"),
            (dict(frame=dict(source=other)), "Unexpected source"),
            (dict(frame=dict(moduleId="other")), "Unexpected managed module"),
            (dict(module=dict(path="other/Game.dll")), "Unexpected managed module"),
            (dict(resumed=43), "Different thread resumed"),
            (dict(code=False), "Application exit code False"),
            (dict(code=1), "Application exit code 1"),
        ):
            with self.subTest(changes=changes):
                with self.assertRaisesRegex(ValueError, reason):
                    self.replay(**changes)
                self.assertFalse(self.out.exists())
        self.assertEqual(self.replay(hit=1)["exitCode"], 0)

    def test_startup_failure_and_timeout_report_phase_and_allow_retry(self):
        initialized = response(1, "initialize")
        body = initialized.split(b"\r\n\r\n")[1]
        short = f"Content-Length: {len(body) + 1}\r\n\r\n".encode("ascii") + body
        for messages, error in (
            (short, "initialize: Incomplete DAP response"),
            (response(True, "initialize"), "initialize: Mismatched DAP response"),
            (response(2, "initialize"), "initialize: Mismatched DAP response"),
            (initialized + event("exited", exitCode=4), "initialized: Application exited before breakpoint"),
        ):
            with self.subTest(error=error), self.assertRaisesRegex(ValueError, error):
                self.replay(messages)
        self.job.expired = True
        self.proc.poll.return_value = None
        with self.assertRaisesRegex(ValueError, "during initialized: timeout"):
            self.replay(initialized)
        self.proc.kill.assert_called_once()
        self.assertFalse(self.out.exists())
        self.job.expired = False
        self.proc.poll.return_value = 0
        self.assertTrue(self.replay()["continued"])


if __name__ == "__main__":
    unittest.main()
