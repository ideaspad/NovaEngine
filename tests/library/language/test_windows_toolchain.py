"""Exercise the Windows consumer command and loader checks without requiring MSVC."""

from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lifetime import run_lifetime as lifetime


class WindowsConsumerTests(unittest.TestCase):
    def test_link_command_handles_quoted_msvc_and_rejects_ambiguous_logs(self):
        target = "nova_lifetime_host"
        quoted = r'cmake -E vs_link_exe -- "C:\Program Files\MSVC\link.exe" /out:nova_lifetime_host.exe'
        plain = "link.exe /out:nova_lifetime_host.exe"
        noise = "blink.exe /out:nova_lifetime_host.exe\nlink.exe /out:nova_lifetime_native.exe"
        for command in (quoted, plain):
            usage = lifetime.normalized(noise + "\n" + command)
            self.assertEqual(lifetime.link_command(usage, target), lifetime.normalized(command))
        for invalid in (noise, quoted + "\n" + plain):
            with self.assertRaisesRegex(RuntimeError, "expected one link invocation"):
                lifetime.link_command(lifetime.normalized(invalid), target)

    def test_generator_and_regression_use_the_same_installation(self):
        for explicit in (False, True):
            with self.subTest(explicit=explicit), TemporaryDirectory() as temp:
                work = Path(temp)
                vs = work / "开发 工具" if explicit else None
                with patch("embed.run_isolated.toolchain", return_value={}) as select:
                    run = lifetime.HostBuild(work, vs_root=vs)
                select.assert_called_once_with(work, vs)
                expected = (("-G", "Ninja Multi-Config") if explicit
                            else ("-G", "Visual Studio 17 2022", "-A", "x64"))
                self.assertEqual(run.generator, expected)

                # The nested LBLANG-02 run must use the same compiler as LBLANG-03.
                folder = work / "regression"
                folder.mkdir()
                prefixes = {name: work / name for name in lifetime.PACKAGES}
                packages = {name: {} for name in prefixes}
                lifetime.write_json(folder / "packages.json", packages)
                summary = {"processes": 21, "successes": 11, "rejections": 10}
                lifetime.write_json(folder / "summary.json", summary)
                with patch.object(subprocess, "run", return_value=subprocess.CompletedProcess([], 0)) as launch:
                    self.assertEqual(lifetime.regression(run, prefixes, packages), summary)
                args = launch.call_args.args[0]
                self.assertEqual(args.count("--vs-root"), int(explicit))
                if explicit:
                    self.assertEqual(args[args.index("--vs-root") + 1], str(vs))

    def test_loader_requires_the_exact_unicode_paths(self):
        with TemporaryDirectory() as temp:
            trace = Path(temp) / "normal.trace"
            runtime = r"C:\工具 目录\coreclr.dll"
            config = r"C:\中文 目录\Game.runtimeconfig.json"
            assembly = r"C:\中文 目录\Game.dll"
            for field, error in ((None, None), (config, "wrong runtime configuration"),
                                 (assembly, "wrong game assembly")):
                with self.subTest(field=field):
                    data = (f"Loaded library from {runtime}\nInitialized context for config: {config}\n"
                            f"  Component main assembly path: {assembly}\n")
                    if field:
                        data = data.replace(field, field.replace("中文", "??"))
                    trace.write_text(data, encoding="utf-8")
                    args = (trace, {"coreclr": runtime}, ["host", "fxr", config, assembly], 0)
                    if error:
                        with self.assertRaisesRegex(RuntimeError, error):
                            lifetime.validate_trace(*args)
                    else:
                        lifetime.validate_trace(*args)


if __name__ == "__main__":
    unittest.main()
