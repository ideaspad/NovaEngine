"""Synthetic SurfaceFlinger windows exercise the parser, never performance evidence."""
import hashlib
import json
from pathlib import Path
import tempfile
import unittest

if __package__:
    from . import game_endurance as endurance
else:
    import game_endurance as endurance


def window(second, pts, pss=0):
    rows = "".join(f"10 {v * 1000000} 20\n" for v in pts)
    return (f"NOVA_WINDOW {second}\n16666666\n" + rows +
            f"NOVA_MEMORY\nTOTAL PSS: {pss}\nJava Heap: 0\nNative Heap: 700\nGraphics: 800\n"
            "temperature: 287\nThermal Status: 0\n")


class EnduranceTests(unittest.TestCase):
    def test_duplicate_and_prewarm_frames_excluded(self):
        raw = (window(0, [9, 10], 200) + window(1, [9, 10, 510, 1010], 210) +
               window(2, [510, 1010, 1510, 2010], 230) + "NOVA_END\n")
        data = endurance.read_sampling(raw, 2)
        self.assertEqual(data["actualPresentIntervals"], 4)
        self.assertEqual(data["p99Ms"], 500)
        self.assertEqual(data["sampledSpanFraction"], 1)
        self.assertEqual(data["telemetry"]["pssKiB"]["delta"], 30)
        self.assertEqual(data["telemetry"]["javaKiB"]["first"], 0)
        self.assertEqual(data["telemetry"]["batteryC"]["max"], 28.7)
        self.assertIsNone(data["gpuMs"])
        paired = dict(data, mode="timing", game="same", serial="one", model="example", fingerprint="abc",
                      input=[[3, 4]], warmupS=30, requestedS=120)
        left, right = dict(paired, backend="GLES3"), dict(paired, backend="Vulkan")
        self.assertEqual(endurance.compare(left, right)["p95Ms"], 0)
        for change in (dict(game="changed"), dict(serial="two"), dict(input=[[0, 0]]), dict(windowGaps=1),
                       dict(telemetry={"graphicsKiB": None}), dict(refreshPeriodNs=8333333)):
            with self.assertRaises(RuntimeError):
                endurance.compare(left, {**right, **change})

    def test_missing_windows_never_fabricate_frames(self):
        raw = window(0, [9, 10]) + window(2, [1010, 2010]) + "NOVA_END"
        data = endurance.read_sampling(raw, 2)
        self.assertEqual(data["windowGaps"], 1)
        self.assertEqual(data["actualPresentIntervals"], 1)
        self.assertEqual(data["sampledSpanFraction"], 0.5)
        self.assertIsNone(endurance.memory_sample("Java Heap: 12")["graphicsKiB"])

    def test_truncation_stall_and_refresh_changes_rejected(self):
        warm = window(0, [10, 20])
        tail = window(2, [20, 2020])
        for text in (warm, warm + tail, warm + warm + "NOVA_END", warm + window(1, [20, 19]) + "NOVA_END",
                     warm + tail.replace("16666666", "8333333") + "NOVA_END",
                     warm + tail.replace("2020000000", "9223372036854775807") + "NOVA_END"):
            with self.assertRaises(RuntimeError):
                endurance.read_sampling(text, 2)

    def test_presentation_workload_only_normalizes_verified_backend_labels(self):
        def sha(obj, suffix=b""):
            return hashlib.sha256(json.dumps(obj, sort_keys=True, separators=(",", ":")).encode() + suffix).hexdigest()

        with tempfile.TemporaryDirectory() as temp:
            base = Path(temp)
            name = "content/presentation/presentation_manifest.json"
            (base / name).parent.mkdir(parents=True)

            def project(backend, extra=1, drift=None):
                index = dict(profile="android_" + backend.lower(), roots=[], buildId="a", qualityTier=0,
                             minReaderVersion=1, catalogProtocolVersion=1, future=extra)
                catalog = dict(profile=index["profile"], roots=[], buildId="a", qualityTier=0, minReaderVersion=1,
                               protocolVersion=1, manifestPath=name)
                content = {}
                for n, role in enumerate(("catalog", "payload")):
                    label = role + ".bin"
                    index[role] = dict(path=label, sha256=str(n) * 64, bytes=32)
                    path = "content/presentation/" + label
                    catalog[role + "Path"] = path
                    catalog[role + "Bytes"] = 32
                    content[path] = catalog[role + "Sha256"] = index[role]["sha256"]
                content[name] = catalog["manifestSha256"] = sha(index, b"\n")
                (base / name).write_bytes(json.dumps(index, sort_keys=True, separators=(",", ":")).encode() + b"\n")
                profile = dict(target="android", gpuBackend=backend, compute={"enabled": False})
                profile["summarySha256"] = sha(profile)
                if drift:
                    drift(catalog, profile, content)
                bootstrap = dict(presentationCatalog=catalog, presentationProfile=profile)
                endurance._presentation_workload(base, backend, bootstrap, content)
                return bootstrap, content

            first = project("GLES3")
            self.assertEqual(first, project("Vulkan"))
            self.assertNotEqual(first, project("Vulkan", extra=2))
            for drift in (lambda c, p, f: c.update(profile="android_gles3"),
                          lambda c, p, f: p.update(gpuBackend="GLES3"),
                          lambda c, p, f: p.update(summarySha256="a" * 64),
                          lambda c, p, f: c.update(manifestSha256="a" * 64),
                          lambda c, p, f: c.update(qualityTier=1),
                          lambda c, p, f: f.update({c["payloadPath"]: "a" * 64})):
                with self.assertRaises(RuntimeError):
                    project("Vulkan", drift=drift)

    def test_signed_export_identity(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            raw = json.dumps(dict(buildId="b", target="android", capabilityTable={"gpuBackend": "GLES3"},
                                  logicContentDigest="0" * 64)).encode()
            manifest = root / "build-manifest.json"
            manifest.write_bytes(raw)
            audit = dict(buildId="b", backend="GLES3", manifestSha256=hashlib.sha256(raw).hexdigest(),
                         archives={"game.apk": "abc"}, nativePackageSha256="123", shellSha256="234")
            (root / "audit.json").write_text(json.dumps(audit), encoding="utf8")
            self.assertEqual(endurance.identity(root / "game.apk", manifest)["build"], "b")
            manifest.write_bytes(raw + b" ")
            with self.assertRaises(RuntimeError):
                endurance.identity(root / "game.apk", manifest)

    def test_workload_keeps_real_content_across_profile_specific_pak_headers(self):
        def emit(root, backend, pixels):
            def sha(data):
                return hashlib.sha256(data).hexdigest()

            def file(name, data):
                raw = data if isinstance(data, bytes) else json.dumps(data).encode()
                (root / name).write_bytes(raw)
                artifacts.append(dict(path=name, role="logic_content", sizeBytes=len(raw), sha256=sha(raw)))
                return sha(raw)

            artifacts = []
            profile = "android_" + backend.lower()
            assets = [dict(guid="image", sha256=file("image.bin", pixels))]
            index = dict(profile=profile, assets=[dict(assets[0], key=sha(profile.encode()))])
            cooked = dict(manifestPath="index.json", manifestSha256=file("index.json", index), profile=profile)
            prewarm = dict(backendType=backend, path=f"{backend}/pso", sha256=sha(backend.encode()))
            bootstrap = dict(buildId=backend, prewarmManifest=prewarm, cookedBundle=cooked)
            package = dict(root="bootstrap.pak", sha256=file("bootstrap.pak", bootstrap))
            game = sha(json.dumps(artifacts).encode())
            meta = dict(gameId="game", target="android", profile="mobile", runtimeMode="2d", scriptBackend="aot",
                        apiSchemaSha256="api", schemaHash="schema", staticProgramManifest={}, buildId=backend,
                        subpackages={"bootstrap": package}, logicContentDigest=game, prewarmManifest=prewarm,
                        capabilityTable=dict(gpuBackend=backend), artifacts=artifacts,
                        cookedBundle=dict(cooked, assets=assets, cacheHitCount=0, rebuiltCount=1))
            manifest = root / "build-manifest.json"
            manifest.write_text(json.dumps(meta), encoding="utf8")
            return dict(backend=backend, build=backend, manifest=sha(manifest.read_bytes()), game=game), manifest

        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            first, path = emit(root, "GLES3", b"same")
            left = endurance.verified_workload(first, path)
            second, path = emit(root, "Vulkan", b"same")
            self.assertNotEqual(first["game"], second["game"])
            self.assertEqual(left, endurance.verified_workload(second, path))
            (root / "image.bin").write_bytes(b"drift")
            with self.assertRaises(RuntimeError):
                endurance.verified_workload(second, path)
            changed, path = emit(root, "Vulkan", b"different")
            self.assertNotEqual(left, endurance.verified_workload(changed, path))
