"""Unit fixtures for the S3 adapter, plus independent archived-pixel verification.

Run without arguments for unit tests. Use --report NEW.html --roots ROOT [...]
to check the exported imagery and event links against actual sealed files.
"""

import argparse
from base64 import b64decode
from collections import Counter
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import re
import sys
import tempfile
import unittest
import zlib


SPEC = importlib.util.spec_from_file_location("s3_show", Path(__file__).with_name("show.py"))
show = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(show)


def check(ok, message):
    if not ok:
        raise ValueError(message)


def verify(report, roots):
    """Use input hashes for lookup. No input path comes from the viewer."""
    raw = report.read_bytes()
    page = raw.decode("utf-8")
    public = page.split('id="data">', 1)[1].split("</script>", 1)[0]
    check(not re.search(r"[A-Za-z]:[\\/]|https?://", public), "local path or external URL")
    sessions = json.loads(public)
    embedded = dict(re.findall(r'id="ppm-([a-f0-9]{64})">([A-Za-z0-9+/=]+)</script>', page))
    records = {}
    for case in show.locate(roots):
        result = (case/"result.json").read_bytes()
        inventory = json.loads(result)["files"]
        for filename, digest in inventory.items():
            if filename.endswith("/observed.json"):
                check(re.fullmatch(r"(client|\d+x\d+)/observed\.json", filename), "invalid viewport folder")
                key = (sha256(result).hexdigest(), digest)
                check(key not in records, "repeated input files")
                records[key] = case/filename
    checked, types = set(), Counter()
    for session in sessions:
        pins = session["fields"]
        source = records.pop((pins["result.json"], pins["observed.json"]))
        data = source.read_bytes()
        check(sha256(data).hexdigest() == pins["observed.json"], "wrong observation digest")
        original = json.loads(data)
        check(session["pid"] == original["start"]["pid"], "unrelated process")
        for item in session["frames"]:
            number = item["step"]["number"]
            event = original["frames"][number-1]
            check(event["number"] == number and item["receipt"] == event["receipt"]
                  and event["screen"] == item["step"]["screen"]
                  and event["sha256"] == item["step"]["gpuSha256"], "wrong GPU or desktop identity")
            key = item["screen"]
            stored = zlib.decompress(b64decode(embedded[key], validate=True))
            check(sha256(stored).hexdigest() == key, "bad embedded binary")
            checked.add(key)
            types[item["status"]] += 1
            if item["status"] == "readback":
                check(event["filename"] == f"{number:04}.rgba" and event.get("status") not in ("failed", "rejected")
                      and item["size"] == original["canvas"], "unexpected full-size view")
                src = (source.parent/event["filename"]).read_bytes()
                w, h = original["canvas"]
                header = f"P6\n{w} {h}\n255\n".encode()
                check(sha256(src).hexdigest() == event["sha256"] and stored.startswith(header)
                      and all(stored[len(header)+c::3] == src[c::4] for c in range(3)),
                      "full-size RGB differs from raw channels")
            else:
                check(item["status"] == event.get("status", "presented")
                      and item["size"] == original["size"] and key == event["screen"]
                      and item["name"] == event["name"] and item.get("visible") == event.get("visible")
                      and item["file"] == event["file"] and re.fullmatch("[a-zA-Z0-9-]+[.]ppm", item["file"])
                      and (source.parent/event["file"]).read_bytes() == stored, "wrong client screenshot")
                if "agent" in item:
                    pick = item["agent"]["实例"]
                    obj, = [v for v in event["view"]["items"] if v["id"] == pick]
                    check(obj["file"] == item["agent"]["源文件"] and obj["path"] == item["agent"]["字段位置"],
                          "Agent target differs")
    check(not records and checked == set(embedded), "omitted run or unreferenced pixel payload")
    return dict(ok=True, sha256=sha256(raw).hexdigest(), runs=len(sessions), verified=types.total(), states=types)


class ShowTests(unittest.TestCase):
    def test_sampling_grid_uses_both_offsets(self):
        rgba = bytes(range(64))
        self.assertEqual(show.ppm(rgba, [4, 4], 2, [1, 1]),
                         b"P6\n2 2\n255\n"+bytes([20,21,22,28,29,30,52,53,54,60,61,62]))
        with self.assertRaisesRegex(ValueError, "layout"):
            show.ppm(rgba, [4, 4], 2, [2, 0])

    def test_gpu_success_and_withheld_screen_are_distinct(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)/"client"
            folder.mkdir()
            gpu = bytes([20, 22, 24, 255])
            screen = b"P6\n1 1\n255\n\x02\x03\x01"
            shot = dict(name="withheld", file="withheld.ppm", number=2, filename="0002.rgba",
                        status="failed", op="withhold", reject=False, visible="previous",
                        screen=sha256(screen).hexdigest(), sha256=sha256(gpu).hexdigest())
            last = dict(name="previous", screen=shot["screen"])
            start = dict(width=1, height=1, logicalWidth=1, logicalHeight=1, divisor=1, phaseX=0, phaseY=0)
            pins = {"client/withheld.ppm":shot["screen"], "client/0002.rgba":shot["sha256"]}
            (folder/"withheld.ppm").write_bytes(screen)
            (folder/"0002.rgba").write_bytes(gpu)
            def compare():
                return show.check_pixels(folder, {"files": pins}, shot, start, last)
            self.assertEqual(compare(), (screen, gpu))
            shot["visible"] = "wrong"
            with self.assertRaisesRegex(ValueError, "previous"):
                compare()
            shot.update(visible="previous", status="presented", op="reload")
            with self.assertRaisesRegex(ValueError, "sampling mismatch"):
                compare()
            (folder/"0002.rgba").write_bytes(bytes(4))
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                compare()

    def test_unselected_steps_are_still_checked(self):
        event = dict(ok=True, number=3, sample=False, reject=False, rows=[0]*10, lastTicket=5,
                     receipt=dict(submitted=1, presented=1, readback=1, completion=5, records=1))
        self.assertEqual(show.check_step(event, 3, 4), 5)
        event["receipt"]["readback"] = 0
        with self.assertRaisesRegex(ValueError, "incomplete"):
            show.check_step(event, 3, 4)

    def test_reject_missing_or_ambiguous_case_roots(self):
        with tempfile.TemporaryDirectory() as tmp:
            parent = Path(tmp)
            for key in show.CASES:
                (parent/key).mkdir()
            self.assertEqual([p.name for p in show.locate([parent])], list(show.CASES))
            with self.assertRaisesRegex(ValueError, "duplicate"):
                show.locate([parent, parent])
            with self.assertRaisesRegex(ValueError, "missing cases"):
                (parent/show.CASES[0]).rmdir()
                show.locate([parent])

    def test_screen_count_and_placement_values_are_observations(self):
        view = dict(screen="Hangar", generation=3, instance=4, advances=8, request=None,
                    items=[dict(placement="72", speed=60, dx=30)])
        row = show.flight(dict(name="half-second", view=view, confirmation={}))
        self.assertIn("1 架", row["title"])
        self.assertIn("30 px", row["facts"]["放置 72"])


if __name__ == "__main__":
    if "--report" in sys.argv[1:]:
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("--report", type=Path, required=True)
        parser.add_argument("--roots", type=Path, nargs="+", required=True)
        args = parser.parse_args()
        print(json.dumps(verify(args.report, args.roots)))
    else:
        unittest.main()
