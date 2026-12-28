"""Read back portable TEST-010-13 archives without installing an SDK or executing an app."""
from hashlib import sha256
from itertools import product
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from zipfile import ZipFile

import check_deployment
from check_matrix import archive, group


TARGETS = {"web": ("index.html", "webgl2"), "windows": ("NovaGame.exe", "d3d12")}
KEY = "web/development/native"


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":")).encode()


def digest(text):
    return sha256(text.encode()).hexdigest()


def deploy(root, targets=TARGETS):
    """Use the real archive writer, then discard the build trees before readback."""
    project = {name: digest(name) for name in ("Game.cs", "native.cpp", "project.cpp", "project.h")}
    assets = {v: {"c300000000000012": ["game:gear/blade", "b500000000000001", digest(v)]} for v in "pq"}
    rows, packages = [], []
    with tempfile.TemporaryDirectory() as build:
        for target, profile, language in product(targets, ("development", "shipping"), ("native", "managed")):
            entry, backend = TARGETS[target]
            folder = Path(build) / target / profile / language
            (folder / "app").mkdir(parents=True)
            data = f"{target}/{profile}/{language}".encode()
            (folder / "app" / entry).write_bytes(data)
            files = {entry: sha256(data).hexdigest()}
            content = {v: dict(buildId=digest(profile), compatibility=digest(target),
                               contentRevision=digest(v), delivery=digest(target + profile + v)) for v in "pq"}
            kit, sdk = digest("kit-" + target), digest("sdk-" + target)
            tools = {"cmake": digest("cmake-" + target)}
            variant = dict(target=target, profile=profile, language=language)
            inputs = dict(**variant, abi=1, project=project, content=content, kit=kit, tools=tools,
                          languageBuildId=sdk, sdkSha256=digest(target),
                          sources={"project/" + k: v for k, v in project.items()})
            build_id = sha256(canonical(inputs)).hexdigest()
            receipt = canonical(dict(**variant, schema="nova.platform.app.v1", files=files, linked=True,
                                     backend=backend, entry=entry, buildId=build_id, inputs=inputs,
                                     sdkBuildId=sdk, languageBuildId=sdk, content=content)) + b"\n"
            (folder / "receipt.json").write_bytes(receipt)
            pin = sha256(receipt).hexdigest()
            packages.append((folder, pin))
            rows.append(dict(**variant, kit=kit, receipt=pin, files=files, assets=assets,
                             buildId=build_id, content=content, tools=tools))
        matrix = dict(schema="nova.platform.matrix.v1", project=project, execution="not_run",
                      builds=group(rows, targets))
        matrix["archives"] = archive(matrix, packages, root / "packages")
    return matrix


def write(path, matrix):
    data = canonical(matrix) + b"\n"
    path.write_bytes(data)
    return sha256(data).hexdigest()


def snapshot(root):
    return {p.relative_to(root): p.read_bytes() if p.is_file() else None for p in root.rglob("*")}


class DeploymentTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.path = self.root / "matrix.json"
        self.packages = self.root / "packages"

    def reject(self, matrix, reason=None, **kwargs):
        pin = write(self.path, matrix)
        before = snapshot(self.root)
        with self.assertRaises(ValueError) as error:
            check_deployment.check(self.path, pin, **kwargs)
        if reason:
            self.assertIn(reason, str(error.exception))
        self.assertEqual(snapshot(self.root), before)

    def test_two_targets_and_separate_pin(self):
        matrix = deploy(self.root)
        pin = write(self.path, matrix)
        before = snapshot(self.root)
        result = check_deployment.check(self.path, pin)
        self.assertEqual(result["execution"], "not_run")
        self.assertEqual(result["targets"], ["web", "windows"])
        self.assertEqual(result["matrix"], pin)
        self.assertEqual((result["archives"], result["files"]), (8, 8))
        self.assertEqual(result["bytes"], sum(p.stat().st_size for p in self.packages.iterdir()))
        for bad in (pin.upper(), "0" * 64, pin[:-1]):
            with self.subTest(pin=bad), self.assertRaises(ValueError):
                check_deployment.check(self.path, bad)
        self.assertEqual(snapshot(self.root), before)
        self.path.write_bytes(self.path.read_bytes() + b" ")
        with self.assertRaises(ValueError):
            check_deployment.check(self.path, pin)

    def test_duplicate_json_key_even_with_new_pin(self):
        matrix = deploy(self.root)
        data = b'{"execution":"passed",' + canonical(matrix)[1:]
        self.path.write_bytes(data)
        with self.assertRaisesRegex(ValueError, "duplicate JSON key"):
            check_deployment.check(self.path, sha256(data).hexdigest())

    def test_single_target_relocated_standalone_cli(self):
        matrix = deploy(self.root, ("web",))
        self.reject(matrix)
        self.reject(matrix, targets=("windows",))
        relocated = self.packages.rename(self.root / "moved")
        pin = write(self.path, matrix)
        result = check_deployment.check(self.path, pin, relocated, targets=("web",))
        self.assertEqual((result["targets"], result["archives"]), (["web"], 4))
        script = self.root / "check_deployment.py"
        script.write_bytes(Path(check_deployment.__file__).read_bytes())
        command = [sys.executable, "-I", "-B", str(script), "--matrix", str(self.path),
                   "--pin", pin, "--packages", str(relocated)]
        before = snapshot(self.root)
        ok = subprocess.run(command + ["--target", "web"], cwd=self.root, capture_output=True, timeout=60)
        self.assertEqual(ok.returncode, 0, ok.stderr)
        self.assertEqual(json.loads(ok.stdout), result)
        bad = subprocess.run(command, cwd=self.root, capture_output=True, timeout=60)
        self.assertNotEqual(bad.returncode, 0)
        self.assertIn(b"missing or unexpected variants", bad.stderr)
        self.assertEqual(snapshot(self.root), before)

    def test_partial_mixed_and_extra_deployments(self):
        matrix = deploy(self.root)
        for targets in ((), ("web", "web"), ("web", "other"), ("windows",)):
            with self.subTest(targets=targets):
                self.reject(matrix, targets=targets)
        for table in ("builds", "archives"):
            rows = matrix[table]
            with self.subTest(missing=table):
                self.reject(matrix | {table: {k: v for k, v in rows.items() if k != KEY}})
            with self.subTest(extra=table):
                self.reject(matrix | {table: rows | {"web/shipping/test": rows[KEY]}})
        for table, update, reason in (
            ("builds", {"kit": digest("other")}, "different kits"),
            ("builds", {"target": "windows"}, "wrong variant"),
            ("archives", {"size": True}, "invalid archive descriptor"),
            ("archives", {"file": "../moved.zip"}, "invalid archive descriptor"),
            ("archives", {"sha256": digest("other")}, "wrong digest"),
        ):
            with self.subTest(update=update):
                rows = matrix[table]
                self.reject(matrix | {table: rows | {KEY: rows[KEY] | update}}, reason)
        self.reject(matrix | {"project": matrix["project"] | {"Game.cs": digest("other")}}, "changed project")
        self.reject(matrix | {"execution": "passed"}, "expected a desktop build matrix")

    def test_missing_swapped_and_extra_archives(self):
        matrix = deploy(self.root)
        first = self.packages / matrix["archives"][KEY]["file"]
        moved = first.rename(self.root / "outside.zip")
        self.reject(matrix)
        first.write_bytes((self.packages / "web-shipping-native.zip").read_bytes())
        self.reject(matrix)
        first.write_bytes(moved.read_bytes())
        (self.packages / "extra.zip").write_bytes(b"")
        self.reject(matrix)

    def test_changed_zip_with_new_digest(self):
        matrix = deploy(self.root)
        meta = matrix["archives"][KEY]
        path = self.packages / meta["file"]
        original = path.read_bytes()
        for case, reason in (
            ("duplicate", "unexpected ZIP members"), ("private", "unexpected ZIP members"),
            ("missing", "unexpected ZIP members"), ("symlink", "not a regular ZIP member"),
            ("byte", "changed member app/index.html"), ("receipt", "changed member receipt.json"),
            ("buildId", "wrong build identity"), ("linked", "expected a linked application"),
            ("sdkBuildId", "wrong language SDK"), ("entry", "wrong target entry"),
        ):
            with self.subTest(case=case):
                path.write_bytes(original)
                with ZipFile(path) as package:
                    app, control = package.infolist()
                    data = package.read(app)
                    receipt = json.loads(package.read(control))
                row = dict(matrix["builds"][KEY])
                if case == "symlink":
                    app.external_attr = 0o120777 << 16
                elif case == "buildId":
                    row["buildId"] = receipt["buildId"] = digest("other")
                elif case == "linked":
                    receipt["linked"] = 1
                elif case == "sdkBuildId":
                    receipt["sdkBuildId"] = digest("other")
                elif case == "entry":
                    receipt["entry"] = "NovaGame.exe"
                raw = canonical(receipt) + b"\n"
                row["receipt"] = sha256(raw).hexdigest()
                with ZipFile(path, "w") as package:
                    if case != "missing":
                        package.writestr(app, data[:-1] + b"!" if case == "byte" else data)
                    if case == "duplicate":
                        with self.assertWarns(UserWarning):
                            package.writestr(app.filename, data)
                    if case == "private":
                        package.writestr("private.map", b"debug")
                    package.writestr(control, raw + b" " if case == "receipt" else raw)
                meta.update(size=path.stat().st_size, sha256=sha256(path.read_bytes()).hexdigest())
                self.reject(matrix | {"builds": matrix["builds"] | {KEY: row}}, reason)


if __name__ == "__main__":
    unittest.main()
