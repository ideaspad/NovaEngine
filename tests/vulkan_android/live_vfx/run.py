"""Run only the standalone live burst probe in a unique device-side scratch directory."""
import argparse
from hashlib import sha256
from pathlib import Path
import subprocess
import uuid


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    out = args.output.resolve()
    if out.is_relative_to(Path(__file__).resolve().parents[3]):
        parser.error("use an isolated output outside the source tree")
    binary = args.binary.resolve(strict=True)
    if binary.name != "nova_live_burst":
        parser.error("expected the nova_live_burst executable")
    out.mkdir(parents=True, exist_ok=False)
    scratch = "/data/local/tmp/nova_burst_" + uuid.uuid4().hex
    remote = scratch + "/nova_live_burst"
    capture = scratch + "/frames.rgba"
    with (out / "device.log").open("w", encoding="utf-8") as log:
        def adb(*parts, check=True):
            cmd = ["adb", "-s", args.serial, *parts]
            print(subprocess.list2cmdline(cmd), file=log, flush=True)
            result = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
            text = result.stdout.decode("utf-8", "replace")
            print(text, end="")
            print(text, f"exit={result.returncode}", file=log, flush=True)
            if check:
                result.check_returncode()
            return text
        print("sha256", sha256(binary.read_bytes()).hexdigest(), file=log)
        adb("get-state")
        adb("shell", "getprop", "ro.product.model")
        adb("shell", "getprop", "ro.build.version.release")
        adb("shell", "mkdir", scratch)
        try:
            adb("push", str(binary), remote)
            adb("shell", "chmod", "700", remote)
            output = adb("shell", remote, capture)
            if "LIVE_BURST_PASS pixel_frames=6 pixels=24576 count=65 stale=reject retry=ok" not in output:
                raise SystemExit("missing live burst success marker")
            if "LIVE_TIMED_PASS delay=3 pages=15 ring=4 retry=ok replay=ok" not in output:
                raise SystemExit("missing timed success marker")
            adb("pull", capture, str(out / "frames.rgba"))
            pixels = (out / "frames.rgba").read_bytes()
            blank = (0, 0, 0, 0)
            burst = [(32, 32, 8, 4), (44, 32, 8, 4), (32, 32, 8, 4),
                     (32, 40, 4, 8), (32, 40, 4, 8), (44, 32, 8, 4)]
            delayed = [blank, (32, 32, 8, 4), (38, 32, 8, 4)]
            trail = [blank] * 3 + [(33, 32, 2, 2)] + [(35, 32, 6, 2)] * 2 + [(39, 32, 6, 2)] * 5
            trail += [(40, 32, 4, 2), (41, 32, 2, 2), blank, blank]
            frames = burst + delayed + trail
            if len(pixels) != len(frames) * 64 * 64 * 4:
                raise SystemExit("invalid capture size")
            for index, expected in enumerate(frames):
                cx, cy, w, h = expected
                frame = pixels[index * 16384:(index + 1) * 16384]
                oracle = bytes(255 if abs(2*x+1-2*cx) < w and abs(2*y+1-2*cy) < h else 0
                               for y in range(64) for x in range(64) for _ in range(4))
                if frame != oracle:
                    raise SystemExit(f"independent pixel mismatch at frame {index}")
                print(index, expected, sha256(frame).hexdigest(), file=log)
        finally:
            adb("shell", "rm", "-f", remote, capture, check=False)
            adb("shell", "rmdir", scratch, check=False)


if __name__ == "__main__":
    main()
