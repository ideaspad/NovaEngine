"""Run the actual Emscripten Canvas2D host in an isolated headless Chrome profile."""
import argparse
import html
import json
import re
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
parser = argparse.ArgumentParser()
parser.add_argument("--out", type=Path, required=True)
parser.add_argument("--chrome", type=Path, required=True)
probe = parser.add_mutually_exclusive_group()
probe.add_argument("--capabilities", action="store_true", help="record the actual Canvas TextMetrics methods")
probe.add_argument("--ui", type=Path, help="run a CMake-built font_runs_ui.js instead of the standalone probe")
args = parser.parse_args()
out = args.out.resolve()
if root == out or root in out.parents:
    parser.error("use an external output directory")
out.mkdir(parents=True, exist_ok=True)
if args.capabilities:
    shutil.copyfile(Path(__file__).with_name("canvas_capabilities.js"), out/"run.js")
elif args.ui:
    shutil.copyfile(args.ui, out/"run.js")
else:
    compiler = shutil.which("em++")
    if not compiler:
        parser.error("configure Emscripten in PATH")
    subprocess.run([
        compiler, "-std=c++20", "-O2", "-fno-rtti", "-fno-exceptions", "-Wall", "-Wextra", "-Werror",
        "-DNOVA_SHIPPING=1", "-Iengine/ui", "-Iengine/foundation", "-Iengine/rendering/rhi",
        "tests/font_runs/web.cpp", "engine/ui/glyph_atlas.cpp", "engine/ui/web_canvas_glyph.cpp",
        "-sSINGLE_FILE=1", "-sENVIRONMENT=web", "-sWASM_ASYNC_COMPILATION=0", "-o", str(out/"run.js")
    ], cwd=root, check=True)
page = out/"index.html"
page.write_text('<!doctype html><meta charset="utf-8"><body><pre id="result"></pre>'
                '<script>var Module={print:s=>document.getElementById("result").append(s+"\\n")}</script>'
                '<script src="run.js"></script>', encoding="utf8")
profile = tempfile.mkdtemp(prefix="chrome-", dir=out)
run = subprocess.run([args.chrome, "--headless", "--disable-gpu", "--no-first-run", "--disable-extensions",
                      "--disable-background-networking", "--user-data-dir=" + profile, "--dump-dom", page.as_uri()],
                     capture_output=True, timeout=120)
(out/"stderr.log").write_bytes(run.stderr)
(out/"dom.html").write_bytes(run.stdout)
sys.stdout.buffer.write(run.stdout + b"\n")
if run.returncode:
    raise SystemExit(run.returncode)
if args.capabilities:
    match = re.search(r'<pre id="result">(.*?)</pre>', run.stdout.decode("utf8"), re.DOTALL)
    if not match:
        raise SystemExit("missing browser observations")
    data = json.loads(html.unescape(match.group(1)))
    if len(data["samples"]) != 8 or any(row["width"] <= 0 for row in data["samples"]):
        raise SystemExit("incomplete Canvas measurements")
    if data.get("dom") is not None:
        rows = data["dom"]
        if len(rows) != 24 or any(not r["hits"] or not r["spans"] or r["invalidHits"] for r in rows):
            raise SystemExit("missing DOM observations or caret outside grapheme boundaries")
        for row in rows:
            source = row["text"].encode("utf8")
            units = row["text"].encode("utf-16-le")
            i = j = 0
            for span in row["spans"]:
                start, end = span["units"]
                left, right = span["bytes"]
                if (start != i or left != j or end <= start or right <= left or
                        units[2*start:2*end].decode("utf-16-le") != source[left:right].decode("utf8")):
                    raise SystemExit("invalid UTF-16 / UTF-8 grapheme span")
                i, j = end, right
            if (2*i, j) != (len(units), len(source)):
                raise SystemExit("incomplete grapheme spans")
    # Method absence is part of the evidence. A successful probe only means it ran.
    (out/"capabilities.json").write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf8")
else:
    expected = b"NOVA_FONT_UI_PASS" if args.ui else b"NOVA_CANVAS_PASS"
    if expected not in run.stdout:
        raise SystemExit(1)
