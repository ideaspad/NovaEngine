"""Only offline evidence and intentionally bad input. No game, device, or network required."""
from pathlib import Path
import json
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_reader
from collect import decode, pin, summary, verify, write


class Measurement(unittest.TestCase):
    def setUp(self):
        self.base = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.interval = self.base / 'interval.json'
        self.stream = self.base / 'counters.jsonl'
        self.cap = self.base / 'capture.json'
        self.health = self.base / 'health.json'
        self.report = self.base / 'report.json'
        write(self.interval, dict(pid=17, exe='Starfall.exe', exePin='ab', beginNs=300000000, endNs=800000000))
        self.rows = [dict(pid=17, exe='Starfall.exe', startUtc='2027-01-01T10:01:02Z', frequency=1000, opened=20)]
        for i, t in enumerate((50, 280, 510, 760, 1010, 1300)):
            values = {'heap.total_allocated': i*1000, 'pause.time': .001*i, 'last_collection.memory.committed_size': 600}
            for gen in ('gen0', 'gen1', 'gen2'):
                values['collections/gc.heap.generation=' + gen] = i
            for gen in ('gen0', 'gen1', 'gen2', 'poh', 'loh'):
                values['last_collection.heap.size/gc.heap.generation=' + gen] = 100
            self.rows.append(dict(begin=t, end=t+5, values={'dotnet.gc.' + k: v for k, v in values.items()}))
        self.rows.append(dict(closed=1450, lost=0, boundary=840))
        self.store()
        write(self.report, summary(self.base))
        self.expected = pin(self.report)
        health = dict(pid=17, startUtc=self.rows[0]['startUtc'], profile='pack')
        write(self.health, health)
        self.capture = dict(schema='nova.play.player.v1', ok=True, exitCode=0, profile='pack', pid=17, exePin='ab',
                            argv=['Starfall.exe'], health=health, healthFile='health.json', healthPin=pin(self.health),
                            start=.01, closeTime=1.5, steps=[dict(start=.35, time=.39), dict(start=.71, time=.75)])
        write(self.cap, self.capture)

    def store(self):
        self.stream.write_text(''.join(json.dumps(row) + '\n' for row in self.rows), encoding='utf8')

    def test_bracketing_and_units(self):
        s = verify(self.base, self.expected, self.cap, pin(self.cap))
        self.assertEqual((s['first'], s['last'], s['samples']), (1, 4, 4))
        self.assertEqual((s['allocatedBytes'], s['pauseMs']), (3000, 3.0))
        self.assertEqual((s['leadMs'], s['tailMs'], s['largestIntervalMs']), (20, 215, 250))
        self.assertEqual(s['maxObservedLastGcHeapBytes'], 500)

    def test_incomplete_stream(self):
        for index, field, value in ((-1, 'lost', 1), (0, 'pid', 99), (1, 'end', 9999), (-1, 'boundary', 750)):
            row = self.rows[index]
            with self.subTest(field=field):
                before, row[field] = row[field], value
                self.store()
                with self.assertRaises(ValueError):
                    summary(self.base)
                row[field] = before
        del self.rows[-3:-1]
        self.store()
        with self.assertRaisesRegex(ValueError, 'coverage'):
            summary(self.base)

    def test_regression_or_nonfinite(self):
        for x in (-1, False, 0, float('inf'), float('nan')):
            with self.subTest(value=x):
                self.rows[4]['values']['dotnet.gc.heap.total_allocated'] = x
                self.store()
                with self.assertRaises(ValueError):
                    summary(self.base)

    def test_binds_raw_bytes(self):
        for path in (self.stream, self.interval, self.report):
            original = path.read_bytes()
            path.write_bytes(b' ' + original)
            with self.subTest(path=path.name), self.assertRaises(ValueError):
                verify(self.base, self.expected)
            path.write_bytes(original)
            verify(self.base, self.expected)

    def test_requires_matching_recording(self):
        for changes in (dict(pid=999), dict(ok=False), dict(argv=['other']), dict(steps=[]),
                        dict(steps=[dict(start=.65, time=.85)]), dict(healthPin='other')):
            self.cap.write_text(json.dumps(self.capture | changes), encoding='utf8')
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                verify(self.base, self.expected, self.cap, pin(self.cap))

    def test_preview_requires_explicit_profile_and_matching_originals(self):
        with self.assertRaisesRegex(ValueError, 'bad player run'):
            verify(self.base, self.expected, self.cap, pin(self.cap), profile='preview')
        self.capture.update(schema='nova.play.realtime-preview.v1', profile='preview')
        self.cap.write_text(json.dumps(self.capture), encoding='utf8')
        with self.assertRaisesRegex(ValueError, 'wrong player'):
            verify(self.base, self.expected, self.cap, pin(self.cap), profile='preview')
        self.capture['health']['profile'] = 'preview'
        self.health.write_text(json.dumps(self.capture['health']), encoding='utf8')
        self.capture['healthPin'] = pin(self.health)
        self.cap.write_text(json.dumps(self.capture), encoding='utf8')
        args = self.base, self.expected, self.cap, pin(self.cap)
        self.assertEqual(verify(*args, profile='preview'), summary(self.base))
        with self.assertRaisesRegex(ValueError, 'bad player run'):
            verify(*args)
        self.health.write_bytes(b' ' + self.health.read_bytes())
        with self.assertRaisesRegex(ValueError, 'changed health'):
            verify(*args, profile='preview')

    def test_rejects_mixed_or_unbound_profiles(self):
        for key, value in (('schema', 'nova.play.realtime-preview.v1'), ('profile', 'preview')):
            self.cap.write_text(json.dumps(self.capture | {key: value}), encoding='utf8')
            for profile in ('pack', 'preview'):
                with self.subTest(key=key, profile=profile), self.assertRaisesRegex(ValueError, 'bad player run'):
                    verify(self.base, self.expected, self.cap, pin(self.cap), profile=profile)
        with self.assertRaisesRegex(ValueError, 'missing capture'):
            verify(self.base, self.expected, profile='preview')
        with self.assertRaisesRegex(ValueError, 'unknown profile'):
            verify(self.base, self.expected, profile='unknown')

    def test_duplicate_keys(self):
        with self.assertRaises(ValueError):
            decode('{"pid":17,"pid":17}')

    def test_rejects_wrong_tool_before_compiling(self):
        with self.assertRaisesRegex(ValueError, 'dotnet-counters'):
            build_reader.build(self.base/'missing', self.interval, self.base/'unused')
