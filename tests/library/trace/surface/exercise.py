"""Run and compare the Windows D3D12 and desktop Chrome WebGL2 resize consumers."""

import argparse
import hashlib
from pathlib import Path
import re
import secrets
import struct
import subprocess
import time
import zlib

import build
import web
from run_isolated import ROOT, digest, read, require, write
from updates.deployment import decode, match


def fixtures(data, target, run):
    summary = read(data / "summary.json")
    require(digest(data / "argv.json") == summary["argv"], "changed arguments")
    groups = read(data / "argv.json")
    args = ["--trace", run]
    files = {}
    for source in ("A", "M"):
        key = f"d/{target}/{source}"
        delivery = read(data / "out" / key / "delivery.json")
        match(delivery, target=target, abi=1, profile="development")
        expected = ["delivery.json", "catalog.json", "startup.pack", "onDemand.pack", "sources.json"]
        require(sorted(p.name for p in (data / "out" / key).iterdir()) == sorted(expected), key)
        for name in expected:
            path = f"{key}/{name}"
            files[path] = digest(data / "out" / path)
            require(files[path] == summary["files"][path], path)
        require(groups[key] == [key, target, "development", "1", delivery["compatibility"],
                                files[key + "/delivery.json"]], key)
        args.extend(groups[key])
    return args, files


def native(build, data, out, run):
    exe = build / "nova_surface.exe"
    args, files = fixtures(data, "windows", run)
    command = [str(exe), *args]
    cwd = data / "out"
    host = dict(run=run, target="windows", profile="dev", exe=digest(exe), fixtures=digest(data / "summary.json"),
                cwd=str(cwd), argv=command, files=files, started=time.time(), hardware=False, ok=False)
    try:
        with (out / "stdout.log").open("xb") as stdout, (out / "stderr.log").open("xb") as stderr:
            process = subprocess.Popen(command, cwd=cwd, stdin=subprocess.DEVNULL, stdout=stdout, stderr=stderr)
            host["pid"] = process.pid
            try:
                host["exit"] = process.wait(timeout=120)
            except subprocess.TimeoutExpired:
                process.kill()
                host["exit"] = process.wait()
                raise
        host.update(ended=time.time(), stdout=digest(out / "stdout.log"), stderr=digest(out / "stderr.log"),
                    exeAfter=digest(exe))
        require(host["exit"] == 0, f"Windows exit {host['exit']}")
        require(host["exeAfter"] == host["exe"] and host["fixtures"] == digest(data / "summary.json")
                and (args, files) == fixtures(data, "windows", run), "native inputs changed")
        log = (out / "stderr.log").read_text(encoding="utf-8")
        adapter = re.search(r"^adapter vendor=0x([0-9a-f]+) device=0x([0-9a-f]+)$", log, re.M)
        require(adapter and int(adapter[1], 16) not in (0, 0x1414) and int(adapter[2], 16), "expected hardware D3D12")
        host.update(vendor=adapter[1], device=adapter[2], hardware=True, ok=True)
        return host
    finally:
        write(out / "host.json", host)


def png(width, height, rgba):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    stride = width * 4
    raw = b"".join(b"\0" + rgba[i:i + stride] for i in range(0, len(rgba), stride))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def check(out, data, host):
    target = host["target"]
    match(host, ok=True, hardware=True, exit=0, stdout=digest(out / "stdout.log"),
          stderr=digest(out / "stderr.log"), fixtures=digest(data / "summary.json"))
    diagnostics = out / ("diagnostics.log" if target == "web" else "stderr.log")
    log = diagnostics.read_text(encoding="utf-8")
    require(re.fullmatch(r"adapter vendor=0x[0-9a-f]+ device=0x[0-9a-f]+\n"
                         r"statistics ticks=[1-9][0-9]* games=4 submitted=7 presented=7\n", log), log)
    args, files = fixtures(data, target, host["run"])
    match(host, files=files, argv=args if target == "web" else [host["argv"][0], *args])
    path = data / "out" / "d" / target / "A" / "delivery.json"
    source = read(path)
    rows = [decode(line) for line in (out / "stdout.log").read_bytes().splitlines()]
    require(len(rows) == len(web.SIZES), "expected three presentations with readback")
    previous = 0
    for i, (row, (width, height)) in enumerate(zip(rows, web.SIZES)):
        x0, y0 = (64, 48) if i == 1 else (0, 0)
        clip = [64, 48, 32, 16] if i == 1 else [0, 0, 64, 32]
        match(row, stage=i, run=host["run"], width=width, height=height, target=1, generation=i + 1,
              clip=clip, device=rows[0]["device"], epoch=rows[0]["epoch"], mount=1, runtime=rows[0]["runtime"],
              first=1, frame=i + 2, submission=3 * (i + 1), roots=["c300000000000021", "c300000000000022"],
              guid="c300000000000012", slice=7, buildId=source["buildId"], revision=source["contentRevision"],
              delivery=digest(path), sourceMap=source["sourceMap"]["sha256"])
        require(type(row["runtime"]) is list and len(row["runtime"]) == 2
                and all(type(n) is int and 0 < n < 1 << 64 for n in
                        (*row["runtime"], row["device"], row["epoch"], row["token"]))
                and previous < row["token"], "invalid runtime, device or fence")
        previous = row["token"]
        expected = b"".join(b"\xff\0\0\xff" if x0 <= x < x0 + 32 and y0 <= y < y0 + 16 else b"\0\0\0\xff"
                            for y in range(height) for x in range(width))
        rgba = row.pop("rgba")
        require(rgba == expected.hex(), f"wrong raw pixels {target}/{i}")
        raw = bytes.fromhex(rgba)
        image = out / f"{i}.png"
        with image.open("xb") as stream:
            stream.write(png(width, height, raw))
        row.update(rgbaSha256=hashlib.sha256(raw).hexdigest(), png=digest(image))
    require(rows[0]["png"] == rows[2]["png"] != rows[1]["png"], "resize and return")
    write(out / "frames.json", rows)
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("windows-build", "web-build", "data", "chrome", "out"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--port", type=int, default=0)
    args = parser.parse_args()
    out = args.out.resolve()
    win, wasm, data, chrome = (p.resolve(strict=True) for p in
                               (args.windows_build, args.web_build, args.data, args.chrome))
    require(not any(out.is_relative_to(p) for p in (ROOT, win, wasm, data)) and 0 <= args.port <= 65535,
            "select an unused external output and a loopback port")
    out.mkdir(parents=True)
    script = Path(__file__).resolve()
    inputs = {"windows": build.verify("windows", win), "web": build.verify("web", wasm)}
    summary = dict(schema="nova-surface-1", windowsBuild=str(win), webBuild=str(wasm), data=str(data),
                   runner=digest(script), builds=inputs, hosts={}, frames={}, ok=False)
    runs = set()
    try:
        for target in ("windows", "web"):
            run = secrets.token_hex(8)
            require(int(run, 16) != 0 and run not in runs, "invalid run identity")
            runs.add(run)
            case = out / target
            case.mkdir()
            if target == "windows":
                host = native(win, data, case, run)
            else:
                host = web.run(wasm, data, case, chrome, args.port, run)
            require(build.verify(target, win if target == "windows" else wasm) == inputs[target],
                    "build changed during capture")
            summary["hosts"][target] = digest(case / "host.json")
            summary["frames"][target] = check(case, data, host)
        for a, b in zip(summary["frames"]["windows"], summary["frames"]["web"]):
            match(b, rgbaSha256=a["rgbaSha256"], png=a["png"], clip=a["clip"], roots=a["roots"], guid=a["guid"])
        require(digest(script) == summary["runner"], "runner changed")
        summary["ok"] = True
    finally:
        write(out / "summary.json", summary)
    print("Verified 3 resize stages on both platforms", out)


if __name__ == "__main__":
    main()
