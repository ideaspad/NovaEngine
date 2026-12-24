"""Host-only Android APK builder, manifest, and probe driver contract regressions.

Honest host-only boundary:
  - Uses pure Python stdlib and synthetic ZIP/manifest/ELF fixtures on host only.
  - Never opens an ADB connection, never touches a physical Android device or emulator,
    and never claims live Android device execution.
"""
from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import json
import math
import os
from pathlib import Path
import re
import runpy
import stat
import subprocess
import tempfile
import unittest
from unittest import mock
import warnings
import xml.etree.ElementTree as ET
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
ANDROID_SHELL = ROOT / "shells/android"

for _p in (str(HERE), str(ANDROID_SHELL)):
    if _p not in sys.path:
        sys.path.insert(0, _p)

import build_apk
import verify

CLI_TIMEOUT_SEC = 15
ANDROID_NS = "{http://schemas.android.com/apk/res/android}"
FILE_ATTRIBUTE_REPARSE_POINT = 0x0400


def strict_json_loads(raw: str | bytes):
    """Strict JSON loader rejecting BOM, NUL, NaN, Infinity, -Infinity, and duplicate keys."""
    if isinstance(raw, bytes):
        if raw.startswith(b"\xef\xbb\xbf"):
            raise ValueError("UTF-8 BOM rejected in strict JSON")
        if b"\x00" in raw:
            raise ValueError("NUL byte rejected in strict JSON")
        text = raw.decode("utf-8")
    elif isinstance(raw, str):
        if raw.startswith("\ufeff"):
            raise ValueError("UTF-8 BOM rejected in strict JSON")
        if "\x00" in raw:
            raise ValueError("NUL character rejected in strict JSON")
        text = raw
    else:
        raise TypeError(f"Expected str or bytes for strict JSON, got {type(raw).__name__}")

    def _reject_constant(token: str):
        raise ValueError(f"Non-standard JSON constant rejected: {token!r}")

    def _strict_float(token: str) -> float:
        val = float(token)
        if not math.isfinite(val):
            raise ValueError(f"Non-finite JSON float rejected: {token!r}")
        return val

    def _no_dup_pairs(pairs: list[tuple[str, object]]) -> dict[str, object]:
        out: dict[str, object] = {}
        for key, value in pairs:
            if "\x00" in key:
                raise ValueError("NUL character rejected in JSON key")
            if isinstance(value, str) and "\x00" in value:
                raise ValueError("NUL character rejected in JSON string value")
            if key in out:
                raise ValueError(f"Duplicate JSON key rejected: {key!r}")
            out[key] = value
        return out

    return json.loads(
        text,
        parse_constant=_reject_constant,
        parse_float=_strict_float,
        object_pairs_hook=_no_dup_pairs,
    )


def _is_reparse_or_symlink(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    is_junc = getattr(path, "is_junction", None)
    if callable(is_junc):
        try:
            if is_junc():
                return True
        except OSError:
            return True
    try:
        st = os.lstat(path)
    except FileNotFoundError:
        return False
    except OSError:
        return True
    if stat.S_ISLNK(st.st_mode):
        return True
    if getattr(st, "st_file_attributes", 0) & FILE_ATTRIBUTE_REPARSE_POINT:
        return True
    if getattr(st, "st_reparse_tag", 0) != 0:
        return True
    return False


def _validate_out_of_tree_path(raw: str, env_var: str) -> Path:
    if not raw or "\x00" in raw or any(ord(ch) < 0x20 for ch in raw):
        raise ValueError(f"{env_var} contains empty or control characters: {raw!r}")
    if raw.startswith("\\\\?\\") or raw.startswith("\\\\.\\") or raw.startswith("//?/") or raw.startswith("//./"):
        raise ValueError(f"{env_var} must not use Windows device path prefix: {raw!r}")
    if raw.startswith("\\\\") or raw.startswith("//"):
        raise ValueError(f"{env_var} must not use UNC path: {raw!r}")
    # Reject NTFS Alternate Data Streams (any colon other than a leading Windows drive letter).
    colon_tail = raw[2:] if (len(raw) >= 2 and raw[1] == ":" and raw[0].isalpha()) else raw
    if ":" in colon_tail:
        raise ValueError(f"{env_var} must not contain ADS/colon segments: {raw!r}")

    raw_path = Path(raw)
    # Walk raw pre-normalized segments BEFORE collapsing `..` to catch `junc/../escape` traversal.
    prefix_parts: list[str] = []
    base = Path.cwd() if not raw_path.is_absolute() else None
    for part in raw_path.parts:
        prefix_parts.append(part)
        if part in ("", ".", ".."):
            continue
        probe = Path(*prefix_parts) if base is None else base.joinpath(*prefix_parts)
        if _is_reparse_or_symlink(probe):
            raise ValueError(f"{env_var} traverses symlink/NTFS junction: {probe}")

    lexical = Path(os.path.abspath(raw))
    resolved = lexical.resolve(strict=False)
    for candidate in (lexical, resolved):
        if candidate == candidate.parent:
            raise ValueError(f"{env_var} must not be filesystem root: {candidate}")
        cur = candidate
        while True:
            if _is_reparse_or_symlink(cur):
                raise ValueError(f"{env_var} has symlink/NTFS junction ancestor: {cur}")
            if cur == cur.parent:
                break
            cur = cur.parent

    roots = {ROOT.resolve()}
    if (ROOT.parent / ".git").exists():
        roots.add(ROOT.parent.resolve())
    roots.add(Path(os.path.abspath(str(ROOT))))
    for candidate in (lexical, resolved):
        for forbidden in roots:
            if candidate.is_relative_to(forbidden) or forbidden.is_relative_to(candidate):
                raise ValueError(f"{env_var} must point outside repository root {forbidden}: {candidate}")
    return resolved


def resolve_work_dir(env_var: str = "NOVA_ANDROID_BUILD_APK_TEST_OUT",
                     prefix: str = "nova-build-apk-") -> tuple[Path, tempfile.TemporaryDirectory[str] | None]:
    out_root = os.environ.get(env_var, "").strip()
    if out_root:
        work = _validate_out_of_tree_path(out_root, env_var)
        work.mkdir(parents=True, exist_ok=True)
        cleanup = tempfile.TemporaryDirectory(prefix=prefix, dir=str(work))
        return Path(cleanup.name), cleanup
    cleanup = tempfile.TemporaryDirectory(prefix=prefix)
    return Path(cleanup.name), cleanup


def _make_readelf_output(elf_class: str, machine: str, elf_type: str = "DYN",
                         needed: tuple[str, ...] = (
                             "libandroid.so", "liblog.so", "libEGL.so",
                             "libGLESv3.so", "libc.so", "libm.so",
                         )) -> str:
    lines = [
        "ELF Header:",
        f"  Class:                             {elf_class}",
        f"  Type:                              {elf_type} (Shared object file)",
        f"  Machine:                           {machine}",
        "",
        "Dynamic section:",
    ]
    for lib in needed:
        lines.append(f" 0x0000000000000001 (NEEDED)             Shared library: [{lib}]")
    return "\n".join(lines) + "\n"


def _write_synthetic_apk(apk_path: Path, staged_root: Path, *,
                         entries: dict[str, bytes] | None = None,
                         compress_type: int = zipfile.ZIP_STORED,
                         duplicate_entry: str | None = None) -> None:
    if entries is None:
        entries = {
            f"lib/arm64-v8a/{build_apk.LIB}": b"\x7fELF-synthetic-arm64",
            f"lib/armeabi-v7a/{build_apk.LIB}": b"\x7fELF-synthetic-armv7",
        }
    for rel, payload in entries.items():
        if rel.startswith("lib/"):
            staged = staged_root / rel
            staged.parent.mkdir(parents=True, exist_ok=True)
            staged.write_bytes(payload)
    with zipfile.ZipFile(apk_path, "w") as zf:
        for rel, payload in entries.items():
            zf.writestr(rel, payload, compress_type=compress_type)
        if duplicate_entry is not None:
            zf.writestr(duplicate_entry, b"dup", compress_type=compress_type)


class AndroidProbeTest(unittest.TestCase):
    def _temp_dir(self) -> Path:
        path, cleanup = resolve_work_dir()
        if cleanup is not None:
            self.addCleanup(cleanup.cleanup)
        return path

    def test_toolchain_roots(self):
        cases = (
            ({"ANDROID_HOME": "sdk", "JAVA_HOME": "jdk"}, "sdk/ndk/28.2.13676358"),
            ({"ANDROID_SDK_ROOT": "sdk", "ANDROID_NDK_ROOT": "ndk", "JAVA_HOME": "jdk"}, "ndk"),
            ({"ANDROID_HOME": "sdk", "ANDROID_NDK_HOME": "ndk", "ANDROID_NDK": "other",
              "JAVA_HOME": "jdk"}, "ndk"),
            ({"ANDROID_HOME": "  sdk  ", "ANDROID_NDK_HOME": "   ", "ANDROID_NDK": "ndk2",
              "JAVA_HOME": " jdk "}, "ndk2"),
        )
        for env, ndk in cases:
            with self.subTest(env=env), mock.patch.dict(os.environ, env, clear=True):
                config = runpy.run_path(build_apk.__file__)
                self.assertEqual(config["NDK"], Path(ndk).resolve())
                self.assertEqual(config["JAR"], Path("sdk/platforms/android-35/android.jar").resolve())
                self.assertEqual(config["D8"][0], Path("jdk/bin/java.exe").resolve())
                self.assertEqual(config["AAPT"], Path("sdk/build-tools/35.0.0/aapt2.exe").resolve())

        with mock.patch.dict(os.environ, {"NOVA_TOOLCHAIN_ROOT": "custom_host"}, clear=True):
            config = runpy.run_path(build_apk.__file__)
            self.assertEqual(config["HOST"], Path("custom_host").resolve())

    def test_output_is_outside_source_and_fresh(self):
        temp = self._temp_dir()
        with mock.patch("shutil.which", return_value="cmake.exe"):
            out = temp / "probe"
            builder = build_apk.Build(out)
            self.assertEqual(builder.out, out.resolve())
            self.assertEqual(builder.env.get("PYTHONDONTWRITEBYTECODE"), "1")
            self.assertEqual(Path(builder.env["TEMP"]), out.resolve() / "temp")
            self.assertEqual(Path(builder.env["TMP"]), out.resolve() / "temp")
            self.assertEqual(Path(builder.env["TMPDIR"]), out.resolve() / "temp")
            with self.assertRaises(FileExistsError):
                build_apk.Build(out)
            for folder in (
                build_apk.ROOT,
                build_apk.ROOT.parent,
                build_apk.ROOT / "tests/../shells/android/out",
            ):
                with self.subTest(folder=folder), self.assertRaises(ValueError):
                    build_apk.Build(folder)
                with self.subTest(verify_folder=folder), self.assertRaises(ValueError):
                    verify.validate_output_dir(folder)

        # Missing cmake.exe fails cleanly before running any build commands.
        with mock.patch("shutil.which", return_value=None):
            with self.assertRaisesRegex(RuntimeError, "cmake.exe missing"):
                build_apk.Build(temp / "no_cmake")

    def test_out_of_tree_test_temp_guard_rejects_in_tree_and_junction_overrides(self):
        temp = self._temp_dir()
        prev = os.environ.get("NOVA_ANDROID_BUILD_APK_TEST_OUT")
        try:
            for bad in (
                str(ROOT),
                str(ROOT / "tests/android/in_tree_forbidden"),
                str(ROOT.parent),
                str(temp.anchor),
                r"\\?\C:\nova-bad",
                r"\\server\share\out",
                str(temp / "ads_dir:stream"),
            ):
                with self.subTest(bad=bad):
                    os.environ["NOVA_ANDROID_BUILD_APK_TEST_OUT"] = bad
                    with self.assertRaises(ValueError):
                        resolve_work_dir()
            with self.subTest(bad="bad\\x00path"), self.assertRaises(ValueError):
                _validate_out_of_tree_path("bad\x00path", "NOVA_ANDROID_BUILD_APK_TEST_OUT")

            # NTFS junction ancestor (`junc/existing_sub/out`) and `junc/../escape` rejection on Windows.
            if os.name == "nt":
                ext_target = temp / "ext_target"
                (ext_target / "existing_sub").mkdir(parents=True)
                junc = temp / "junc"
                mk = subprocess.run(
                    ["cmd.exe", "/c", "mklink", "/J", str(junc), str(ext_target)],
                    capture_output=True,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                    check=False,
                    shell=False,
                    timeout=CLI_TIMEOUT_SEC,
                )
                self.assertEqual(mk.returncode, 0, mk.stdout + mk.stderr)
                try:
                    for jbad in (
                        str(junc),
                        str(junc / "existing_sub" / "out"),
                        str(junc) + "\\..\\escape",
                    ):
                        with self.subTest(junction_case=jbad):
                            os.environ["NOVA_ANDROID_BUILD_APK_TEST_OUT"] = jbad
                            with self.assertRaises(ValueError):
                                resolve_work_dir()
                finally:
                    try:
                        os.rmdir(junc)
                    except OSError:
                        pass
        finally:
            if prev is None:
                os.environ.pop("NOVA_ANDROID_BUILD_APK_TEST_OUT", None)
            else:
                os.environ["NOVA_ANDROID_BUILD_APK_TEST_OUT"] = prev

    def test_strict_json_loads_rejects_nan_infinity_duplicates_bom_and_nul(self):
        self.assertEqual(strict_json_loads('{"ok": 1, "arr": [1.5, true, null]}'), {"ok": 1, "arr": [1.5, True, None]})
        for label, bad_payload in (
            ("nan", '{"x": NaN}'),
            ("infinity", '{"x": Infinity}'),
            ("neg_infinity", '{"x": -Infinity}'),
            ("duplicate_key", '{"a": 1, "a": 2}'),
            ("nested_duplicate_key", '{"outer": {"k": 1, "k": 2}}'),
            ("str_bom", '\ufeff{"ok": 1}'),
            ("bytes_bom", b'\xef\xbb\xbf{"ok": 1}'),
            ("str_nul", '{"ok": "a\x00b"}'),
            ("bytes_nul", b'{"ok": 1}\x00'),
        ):
            with self.subTest(strict_json=label), self.assertRaises(ValueError):
                strict_json_loads(bad_payload)

    @mock.patch.object(verify, "sources", return_value={"shells/android/android_shell.cpp": {"bytes": 1, "sha256": "0" * 64}})
    @mock.patch.object(verify, "deploy", side_effect=AssertionError("unexpected ADB invocation"))
    @mock.patch.object(verify, "audit_apk", return_value={"bytes": 1})
    @mock.patch.object(verify, "host", return_value={"replay_equal": 140})
    @mock.patch.object(verify, "Build")
    def test_no_device_only_skips_deployment(self, build, host, audit, deploy, _sources):
        for switch, value, expected_reason in (
            ([], "1", "NOVA_ANDROID_NO_DEVICE=1"),
            (["--no-device"], "0", "--no-device"),
        ):
            with self.subTest(switch=switch):
                root = self._temp_dir()
                (root / "source.properties").write_text("Pkg.Revision = 1", encoding="utf-8")
                build.return_value.out = root
                build.return_value.run.return_value = "version"
                with mock.patch.dict(os.environ, NOVA_ANDROID_NO_DEVICE=value), \
                        mock.patch.object(sys, "argv", ["verify.py", "--output", str(root), *switch]), \
                        mock.patch.multiple(verify, NDK=root, TOOLS=root):
                    verify.main()
                report = strict_json_loads((root / "verification.json").read_text(encoding="utf-8"))
                self.assertEqual(report["devices"]["status"], "not_run")
                self.assertEqual(report["devices"]["runtime"], "unverified")
                self.assertEqual(report["devices"]["reason"], expected_reason)
                self.assertEqual(report["build_and_host"], "pass")
        for operation in (host, build.return_value.build, audit):
            self.assertEqual(operation.call_count, 2)
        deploy.assert_not_called()

    @mock.patch.object(verify, "sources", return_value={"shells/android/android_shell.cpp": {"bytes": 1, "sha256": "0" * 64}})
    @mock.patch.object(verify, "deploy", side_effect=AssertionError("unexpected ADB invocation"))
    @mock.patch.object(verify, "audit_apk", side_effect=AssertionError("unexpected APK audit"))
    @mock.patch.object(verify, "host", return_value={"replay_equal": 140})
    @mock.patch.object(verify, "Build")
    def test_host_only_skips_apk_and_detects_source_mutation_and_bad_env(
        self, build, host, _audit, _deploy, sources_mock
    ):
        # 1. --host-only skips build(), audit_apk(), and deploy() and records host_only="pass".
        root = self._temp_dir()
        build.return_value.out = root
        with mock.patch.dict(os.environ, {}, clear=True), \
                mock.patch.object(sys, "argv", ["verify.py", "--output", str(root), "--host-only"]):
            verify.main()
        report = strict_json_loads((root / "verification.json").read_text(encoding="utf-8"))
        self.assertEqual(report["host_only"], "pass")
        self.assertNotIn("devices", report)
        host.assert_called_once()
        build.return_value.build.assert_not_called()

        # 2. Invalid NOVA_ANDROID_NO_DEVICE fails closed via argparse error.
        for bad_val in ("2", "true", "yes"):
            with self.subTest(bad_val=bad_val):
                with mock.patch.dict(os.environ, {"NOVA_ANDROID_NO_DEVICE": bad_val}, clear=True), \
                        mock.patch.object(sys, "argv", ["verify.py", "--output", str(root), "--host-only"]):
                    with self.assertRaises(SystemExit) as ctx:
                        verify.main()
                self.assertEqual(ctx.exception.code, 2)

        # 3. Source mutation during verification is caught and recorded as error.
        root2 = self._temp_dir()
        build.return_value.out = root2
        sources_mock.side_effect = [
            {"a.cpp": {"bytes": 1, "sha256": "1" * 64}},
            {"a.cpp": {"bytes": 2, "sha256": "2" * 64}},
        ]
        with mock.patch.dict(os.environ, {}, clear=True), \
                mock.patch.object(sys, "argv", ["verify.py", "--output", str(root2), "--host-only"]):
            with self.assertRaisesRegex(ValueError, "source changed during verification"):
                verify.main()
        err_report = strict_json_loads((root2 / "verification.json").read_text(encoding="utf-8"))
        self.assertIn("source changed during verification", err_report["error"])

    def test_build_run_enforces_shell_false_logging_extra_env_and_error_handling(self):
        temp = self._temp_dir()
        out = temp / "run_check"
        with mock.patch("shutil.which", return_value="cmake.exe"):
            builder = build_apk.Build(out)

        captured = []

        def _fake_subprocess_run(argv, *, cwd, env, shell, stdout, stderr):
            captured.append((argv, cwd, dict(env), shell))
            stdout.write(b"synthetic-tool-output\n")
            return subprocess.CompletedProcess(argv, 0)

        with mock.patch.object(build_apk.subprocess, "run", side_effect=_fake_subprocess_run):
            text = builder.run("step1", "tool.exe", "--flag", extra_env={"NOVA_DEBUG_PASSWORD": "ephemeral"})
        self.assertEqual(text, "synthetic-tool-output\n")
        self.assertEqual(len(captured), 1)
        self.assertFalse(captured[0][3], "Build.run must always pass shell=False")
        self.assertEqual(captured[0][1], builder.out)
        self.assertEqual(captured[0][2]["NOVA_DEBUG_PASSWORD"], "ephemeral")
        self.assertNotIn("NOVA_DEBUG_PASSWORD", builder.env, "extra_env must not leak into persistent builder.env")
        journal = [strict_json_loads(line) for line in (builder.out / "commands.jsonl").read_text(encoding="utf-8").splitlines()]
        self.assertEqual(journal, [{"step": "step1", "argv": ["tool.exe", "--flag"], "exit": 0}])

        # Re-using the same log label refuses to clobber existing log ("xb").
        with mock.patch.object(build_apk.subprocess, "run", side_effect=_fake_subprocess_run):
            with self.assertRaises(FileExistsError):
                builder.run("step1", "tool.exe")

        # Non-zero exit raises RuntimeError with exit code and log tail.
        def _fake_fail(argv, *, cwd, env, shell, stdout, stderr):
            self.assertFalse(shell)
            stdout.write(b"fatal: bad input\n")
            return subprocess.CompletedProcess(argv, 7)

        with mock.patch.object(build_apk.subprocess, "run", side_effect=_fake_fail):
            with self.assertRaisesRegex(RuntimeError, r"(?s)exit 7.*fatal: bad input"):
                builder.run("step2", "tool.exe")

    def test_build_apk_script_security_contract_and_cli_help(self):
        src = (ANDROID_SHELL / "build_apk.py").read_text(encoding="utf-8")
        self.assertNotIn("shell=True", src)
        self.assertIn("shell=False", src)
        self.assertIn('PYTHONDONTWRITEBYTECODE="1"', src)
        self.assertIn("-storepass:env", src)
        self.assertIn("env:NOVA_DEBUG_PASSWORD", src)
        self.assertEqual(build_apk.ABIS, {"arm64-v8a": ("ELF64", "AArch64"), "armeabi-v7a": ("ELF32", "ARM")})

        # Verify CLI --help runs cleanly out-of-tree with shell=False and positive timeout.
        proc = subprocess.run(
            [sys.executable, "-B", str(ANDROID_SHELL / "build_apk.py"), "--help"],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            check=False,
            shell=False,
            timeout=CLI_TIMEOUT_SEC,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("--output", proc.stdout)
        self.assertIn("--application-id", proc.stdout)

    def test_android_manifest_xml_and_badging_negative_contracts(self):
        manifest_path = ANDROID_SHELL / "AndroidManifest.xml"
        tree = ET.parse(manifest_path)
        root = tree.getroot()
        self.assertEqual(root.attrib.get("package"), build_apk.JAVA_PACKAGE)

        uses_sdk = root.find("uses-sdk")
        self.assertIsNotNone(uses_sdk)
        self.assertEqual(uses_sdk.attrib.get(ANDROID_NS + "minSdkVersion"), "29")
        self.assertEqual(uses_sdk.attrib.get(ANDROID_NS + "targetSdkVersion"), "35")

        uses_feature = root.find("uses-feature")
        self.assertIsNotNone(uses_feature)
        self.assertEqual(uses_feature.attrib.get(ANDROID_NS + "glEsVersion"), "0x00030000")
        self.assertEqual(uses_feature.attrib.get(ANDROID_NS + "required"), "true")

        # Offline probe APK must declare zero permissions (especially no INTERNET).
        self.assertEqual(root.findall("uses-permission"), [])

        app = root.find("application")
        self.assertIsNotNone(app)
        self.assertEqual(app.attrib.get(ANDROID_NS + "allowBackup"), "false")
        self.assertEqual(app.attrib.get(ANDROID_NS + "extractNativeLibs"), "false")
        activity = app.find("activity")
        self.assertIsNotNone(activity)
        self.assertEqual(activity.attrib.get(ANDROID_NS + "name"), ".NovaActivity")
        self.assertEqual(activity.attrib.get(ANDROID_NS + "exported"), "true")

        # audit_badging positive & negative matrix.
        app_id = "com.novaengine.probe.hosttest"
        good_badging = (
            f"package: name='{app_id}' versionCode='1'\n"
            "minSdkVersion:'29'\n"
            "targetSdkVersion:'35'\n"
            f"launchable-activity: name='{build_apk.ACTIVITY}'\n"
            "uses-gl-es:'0x30000'\n"
        )
        verify.audit_badging(good_badging, app_id)

        bad_mutations = (
            ("wrong_min_sdk", good_badging.replace("minSdkVersion:'29'", "minSdkVersion:'28'")),
            ("wrong_target_sdk", good_badging.replace("targetSdkVersion:'35'", "targetSdkVersion:'34'")),
            ("wrong_gles", good_badging.replace("uses-gl-es:'0x30000'", "uses-gl-es:'0x20000'")),
            ("missing_activity", good_badging.replace(build_apk.ACTIVITY, "com.other.Main")),
            ("internet_permission", good_badging + "uses-permission: name='android.permission.INTERNET'\n"),
            ("wrong_app_id", good_badging.replace(app_id, build_apk.JAVA_PACKAGE)),
        )
        for label, bad in bad_mutations:
            with self.subTest(badging=label), self.assertRaises(ValueError):
                verify.audit_badging(bad, app_id)

    def test_audit_abi_synthetic_apk_positive_and_negative_contracts(self):
        # 1. Valid synthetic dual-ABI APK passes audit_abi (host-only mocked llvm-readelf).
        root = self._temp_dir()
        apk = root / "valid.apk"
        _write_synthetic_apk(apk, root)

        fake_b = mock.Mock()
        fake_b.out = root

        def _good_readelf(label, *_args):
            if label.endswith("arm64-v8a"):
                return _make_readelf_output("ELF64", "AArch64")
            return _make_readelf_output("ELF32", "ARM")

        fake_b.run.side_effect = _good_readelf
        info = verify.audit_abi(fake_b, apk, "ok")
        self.assertEqual(set(info.keys()), {"arm64-v8a", "armeabi-v7a"})
        self.assertEqual(info["arm64-v8a"]["Machine"], "AArch64")
        self.assertEqual(info["armeabi-v7a"]["Machine"], "ARM")

        # 2. Duplicate ZIP entry rejected.
        dup_apk = root / "dup.apk"
        with warnings.catch_warnings():
            warnings.simplefilter("ignore", UserWarning)
            _write_synthetic_apk(dup_apk, root, duplicate_entry=f"lib/arm64-v8a/{build_apk.LIB}")
        with self.assertRaisesRegex(ValueError, "duplicate APK files"):
            verify.audit_abi(fake_b, dup_apk, "dup")

        # 3. Missing ABI rejected.
        one_abi_apk = root / "one_abi.apk"
        _write_synthetic_apk(one_abi_apk, root, entries={f"lib/arm64-v8a/{build_apk.LIB}": b"\x7fELF"})
        with self.assertRaisesRegex(ValueError, "unexpected APK library set"):
            verify.audit_abi(fake_b, one_abi_apk, "one_abi")

        # 4. Compressed native .so rejected (violates extractNativeLibs=false alignment).
        deflated_apk = root / "deflated.apk"
        _write_synthetic_apk(deflated_apk, root, compress_type=zipfile.ZIP_DEFLATED)
        with self.assertRaisesRegex(ValueError, "compressed native payload"):
            verify.audit_abi(fake_b, deflated_apk, "deflated")

        # 5. Wrong ELF architecture (AArch64 inside armeabi-v7a) raises WrongAbi.
        fake_b.run.side_effect = lambda *_args: _make_readelf_output("ELF64", "AArch64")
        with self.assertRaises(verify.WrongAbi):
            verify.audit_abi(fake_b, apk, "wrong_arch")

        # 6. Forbidden C++ STL runtime in DT_NEEDED rejected.
        for bad_so in ("libc++_shared.so", "libstdc++.so.6"):
            with self.subTest(forbidden=bad_so):
                fake_b.run.side_effect = lambda label, *_args, so=bad_so: _make_readelf_output(
                    "ELF64" if label.endswith("arm64-v8a") else "ELF32",
                    "AArch64" if label.endswith("arm64-v8a") else "ARM",
                    needed=("libandroid.so", "liblog.so", "libEGL.so", "libGLESv3.so", "libc.so", so),
                )
                with self.assertRaisesRegex(ValueError, "forbidden C\\+\\+ runtime"):
                    verify.audit_abi(fake_b, apk, "bad_stl_" + bad_so.replace("+", "p"))

        # 7. Missing required GLES3 library or unexpected extra dependency or non-DYN ELF type rejected.
        bad_elf_cases = (
            ("missing_gles3", "DYN", ("libandroid.so", "liblog.so", "libEGL.so", "libc.so")),
            ("extra_aaudio", "DYN", ("libandroid.so", "liblog.so", "libEGL.so", "libGLESv3.so", "libc.so", "libaaudio.so")),
            ("exec_type", "EXEC", ("libandroid.so", "liblog.so", "libEGL.so", "libGLESv3.so", "libc.so")),
        )
        for label, elf_type, needed in bad_elf_cases:
            with self.subTest(elf_case=label):
                fake_b.run.side_effect = lambda step, *_args, et=elf_type, nd=needed: _make_readelf_output(
                    "ELF64" if step.endswith("arm64-v8a") else "ELF32",
                    "AArch64" if step.endswith("arm64-v8a") else "ARM",
                    elf_type=et,
                    needed=nd,
                )
                with self.assertRaisesRegex(ValueError, "invalid ELF dependencies"):
                    verify.audit_abi(fake_b, apk, label)

        # 8. APK payload differing from staged lib/<abi>/.so rejected.
        fake_b.run.side_effect = _good_readelf
        (root / "lib/arm64-v8a" / build_apk.LIB).write_bytes(b"tampered-staged-bytes")
        with self.assertRaisesRegex(ValueError, "changed APK library"):
            verify.audit_abi(fake_b, apk, "tampered")

    def test_isolated_application_id_and_verify_helpers_edges(self):
        # Valid isolated IDs.
        generated = build_apk.isolated_application_id()
        self.assertRegex(generated, r"^com\.novaengine\.probe\.r[0-9a-f]{16}$")
        self.assertEqual(
            build_apk.isolated_application_id("com.novaengine.probe.a_123"),
            "com.novaengine.probe.a_123",
        )
        # Invalid isolated IDs rejected.
        for bad_id in (
            build_apk.JAVA_PACKAGE,
            "com.novaengine.probe.Upper",
            "com.novaengine.probe.0digit",
            "com.novaengine.probe." + "a" * 49,
            "com.novaengine.probe.bad;rm",
            123,
        ):
            with self.subTest(bad_id=bad_id), self.assertRaises(ValueError):
                build_apk.isolated_application_id(bad_id)

        # Build rejects invalid non-default application_id before creating output dir.
        out = self._temp_dir() / "never_created"
        with self.assertRaises(ValueError):
            build_apk.Build(out, application_id="com.evil.app")
        self.assertFalse(out.exists())

        # verify.replay rejects corrupted/truncated replay logs.
        with self.assertRaisesRegex(ValueError, "unexpected probe replay"):
            verify.replay("T 1 1 160 96 0 1\n")

        # verify.find_active_hold_down rejects premature exit or release before KEYCODE_HOME.
        exited_proc = mock.Mock()
        exited_proc.poll.return_value = 1
        exited_proc.returncode = 1
        with self.assertRaisesRegex(RuntimeError, "before touch down was observed"):
            verify.find_active_hold_down([], 0, hold_proc=exited_proc)

        released_lines = [
            "I NovaShell: touch_event action=down accepted=1",
            "I NovaShell: touch_event action=up accepted=1",
        ]
        with self.assertRaisesRegex(RuntimeError, "released before KEYCODE_HOME"):
            verify.find_active_hold_down(released_lines, 0)

        # verify.parse_meminfo parses synthetic dumpsys meminfo output deterministically.
        sample_mem = (
            "  Native Heap    4096   3000    0   0   8192   6000   2192\n"
            "  Dalvik Heap    1024    800    0   0   2048   1500    548\n"
            "        TOTAL PSS:   12345            TOTAL RSS:   23456      TOTAL SWAP PSS:      0\n"
        )
        parsed = verify.parse_meminfo(sample_mem)
        self.assertEqual(parsed["total_pss_kb"], 12345)
        self.assertEqual(parsed["total_rss_kb"], 23456)
        self.assertEqual(parsed["native_heap_pss_kb"], 4096)
        self.assertEqual(parsed["dalvik_heap_pss_kb"], 1024)

    def test_deploy_android_serial_filtering(self):
        multi_listing = (
            "List of devices attached\n"
            "4875af18               device product:alioth model:M2012K11AC transport_id:1\n"
            "4be26c9c               device product:raphael model:Redmi_K20_Pro transport_id:2\n"
            "offline01              offline transport_id:3\n"
        )
        empty_listing = "List of devices attached\n\n"

        # 1. Unset or blank ANDROID_SERIAL preserves all ready devices.
        for env in ({}, {"ANDROID_SERIAL": "   "}):
            with self.subTest(env=env), mock.patch.dict(os.environ, env, clear=True):
                targets, requested = verify.select_target_devices(["4875af18", "4be26c9c"])
                self.assertEqual(targets, ["4875af18", "4be26c9c"])
                self.assertEqual(requested, "")

                empty_build = mock.Mock()
                empty_build.run.return_value = empty_listing
                report = verify.deploy(empty_build)
                self.assertEqual(report["adb_devices"], 0)
                self.assertEqual(report["runtime"], "unverified")
                self.assertNotIn("android_serial", report)

        # 2. Unset ANDROID_SERIAL with multiple devices targets devices in adb order (starts with first ready).
        class _StopAfterProps(Exception):
            pass

        seen_unset = []
        unset_build = mock.Mock()

        def _fake_run_unset(step, *args):
            if step == "adb-devices":
                return multi_listing
            seen_unset.append((step, args))
            raise _StopAfterProps()

        unset_build.run.side_effect = _fake_run_unset
        with mock.patch.dict(os.environ, {}, clear=True):
            with self.assertRaises(_StopAfterProps):
                verify.deploy(unset_build)
        self.assertEqual(len(seen_unset), 1)
        self.assertEqual(seen_unset[0][0], "device-props-0")
        self.assertEqual(seen_unset[0][1][1:3], ("-s", "4875af18"))

        # 3. Set ANDROID_SERIAL targets ONLY that serial and skips sibling devices.
        seen_filtered = []
        filtered_build = mock.Mock()

        def _fake_run_filtered(step, *args):
            if step == "adb-devices":
                return multi_listing
            seen_filtered.append((step, args))
            raise _StopAfterProps()

        filtered_build.run.side_effect = _fake_run_filtered
        with mock.patch.dict(os.environ, {"ANDROID_SERIAL": " 4be26c9c "}, clear=True):
            targets, requested = verify.select_target_devices(["4875af18", "4be26c9c"])
            self.assertEqual(targets, ["4be26c9c"])
            self.assertEqual(requested, "4be26c9c")
            with self.assertRaises(_StopAfterProps):
                verify.deploy(filtered_build)
        self.assertEqual(len(seen_filtered), 1)
        self.assertEqual(seen_filtered[0][0], "device-props-0")
        self.assertEqual(seen_filtered[0][1][1:3], ("-s", "4be26c9c"))

        # 4. Missing, offline, or no-device ANDROID_SERIAL fails cleanly without running adb -s.
        for serial, listing, expected_hint in (
            ("missing99", multi_listing, "4875af18, 4be26c9c"),
            ("offline01", multi_listing, "4875af18, 4be26c9c"),
            ("4be26c9c", empty_listing, "(none)"),
        ):
            with self.subTest(serial=serial, expected_hint=expected_hint):
                err_build = mock.Mock()
                err_build.run.return_value = listing
                with mock.patch.dict(os.environ, {"ANDROID_SERIAL": serial}, clear=True):
                    with self.assertRaises(RuntimeError) as ctx:
                        verify.deploy(err_build)
                self.assertIn(serial, str(ctx.exception))
                self.assertIn(expected_hint, str(ctx.exception))
                self.assertEqual(err_build.run.call_count, 1)


if __name__ == "__main__":
    unittest.main()
