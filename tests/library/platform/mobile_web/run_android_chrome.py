"""Physical Android Chrome harness for LBSHIP-05 using frozen LBSHIP-03 Web packages.

Serves verified in-memory bytes from an unpacked LBSHIP-03 package over an
ephemeral localhost port forwarded via `adb -s <serial> reverse`. Refuses
unpinned packages, emulators, or missing explicit device serials.
"""
from __future__ import annotations

import argparse
from functools import partial
import hashlib
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import sys
import threading

from verify_mobile import MobileWebError, _check_plain, _sha256_bytes, load_frozen_web_matrix

_MIME = {
    ".html": "text/html; charset=utf-8",
    ".js": "text/javascript; charset=utf-8",
    ".mjs": "text/javascript; charset=utf-8",
    ".wasm": "application/wasm",
    ".json": "application/json; charset=utf-8",
    ".webmanifest": "application/manifest+json; charset=utf-8",
}


def load_pinned_app_tree(matrix_info: dict, package_key: str, package_dir: Path) -> tuple[dict, dict[str, bytes]]:
    """Read and verify every file of an unpacked LBSHIP-03 Web package into memory."""
    if package_key not in matrix_info["builds"]:
        raise MobileWebError(f"unsupported packageKey: {package_key}")
    build = matrix_info["builds"][package_key]
    package_dir = package_dir.resolve()
    receipt_path = package_dir / "receipt.json"
    _check_plain(receipt_path)
    if not receipt_path.is_file():
        raise MobileWebError(f"missing receipt.json in {package_dir}")
    receipt_bytes = receipt_path.read_bytes()
    if _sha256_bytes(receipt_bytes) != build["receipt"]:
        raise MobileWebError("receipt.json digest does not match frozen LBSHIP-03 matrix")
    app_root = package_dir / "app"
    _check_plain(app_root)
    if not app_root.is_dir():
        raise MobileWebError(f"missing app/ directory in {package_dir}")

    actual = {}
    for root, dirs, files in os.walk(app_root):
        root_p = Path(root)
        _check_plain(root_p)
        for d in dirs:
            _check_plain(root_p / d)
        for name in files:
            fp = root_p / name
            _check_plain(fp)
            rel = fp.relative_to(app_root).as_posix()
            data = fp.read_bytes()
            actual[rel] = data

    expected = build["files"]
    if set(actual.keys()) != set(expected.keys()):
        raise MobileWebError("unpacked app/ inventory does not match frozen LBSHIP-03 files")
    for rel, data in actual.items():
        if _sha256_bytes(data) != expected[rel]:
            raise MobileWebError(f"byte mismatch in unpacked app/{rel}")
    return build, actual


class _PinnedHandler(BaseHTTPRequestHandler):
    def __init__(self, *args, store: dict[str, bytes], log: list[dict], lock: threading.Lock, **kwargs):
        self._store = store
        self._log = log
        self._lock = lock
        super().__init__(*args, **kwargs)

    def log_message(self, format: str, *args) -> None:
        return

    def do_GET(self) -> None:
        raw_path = self.path.split("?", 1)[0]
        rel = "index.html" if raw_path in ("", "/") else raw_path.lstrip("/")
        data = self._store.get(rel)
        if data is None:
            self.send_error(HTTPStatus.NOT_FOUND)
            return
        ctype = _MIME.get(Path(rel).suffix.lower(), "application/octet-stream")
        self.send_response(HTTPStatus.OK)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)
        with self._lock:
            self._log.append({
                "path": rel,
                "status": 200,
                "bytes": len(data),
                "sha256": hashlib.sha256(data).hexdigest(),
            })


def start_pinned_server(store: dict[str, bytes]) -> tuple[ThreadingHTTPServer, threading.Thread, list[dict], int]:
    """Start an ephemeral localhost server backed exclusively by verified in-memory bytes."""
    responses: list[dict] = []
    lock = threading.Lock()
    handler = partial(_PinnedHandler, store=store, log=responses, lock=lock)
    server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
    port = server.server_address[1]
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server, thread, responses, port


def probe_physical_android(adb: Path, serial: str, adb_port: int | None = None) -> dict:
    """Verify the explicit ADB serial is an authorized physical ARM64 Android device."""
    if not serial or serial.startswith("emulator-"):
        raise MobileWebError(f"emulator or empty serial rejected: {serial!r}")
    base = [str(adb)]
    if adb_port is not None:
        base += ["-P", str(adb_port)]
    cmd = base + ["-s", serial]

    def run_adb(*args: str) -> str:
        proc = subprocess.run(cmd + list(args), capture_output=True, text=True, check=False)
        if proc.returncode != 0:
            raise MobileWebError(f"adb {' '.join(args)} failed ({proc.returncode}): {proc.stderr.strip()}")
        return proc.stdout.strip()

    state = run_adb("get-state")
    if state != "device":
        raise MobileWebError(f"device {serial} not authorized/ready (state={state!r})")
    qemu = run_adb("shell", "getprop", "ro.kernel.qemu")
    if qemu == "1":
        raise MobileWebError(f"device {serial} reported ro.kernel.qemu=1 (emulator rejected)")
    return {
        "deviceId": serial,
        "deviceModel": run_adb("shell", "getprop", "ro.product.model"),
        "osVersion": "Android " + run_adb("shell", "getprop", "ro.build.version.release"),
        "abi": run_adb("shell", "getprop", "ro.product.cpu.abi"),
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--matrix", type=Path, required=True)
    parser.add_argument("--matrix-pin", required=True)
    parser.add_argument("--package-key", required=True)
    parser.add_argument("--package-dir", type=Path, required=True)
    parser.add_argument("--adb", type=Path, required=True)
    parser.add_argument("--adb-port", type=int)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args(argv)

    if os.path.lexists(args.out):
        print(f"refusing to overwrite existing output: {args.out}", file=sys.stderr)
        return 1

    try:
        matrix_info = load_frozen_web_matrix(args.matrix.resolve(), args.matrix_pin)
        build, store = load_pinned_app_tree(matrix_info, args.package_key, args.package_dir)
        device = probe_physical_android(args.adb.resolve(), args.serial, args.adb_port)
    except MobileWebError as exc:
        print(f"preflight failed: {exc}", file=sys.stderr)
        return 1

    server, thread, responses, port = start_pinned_server(store)
    adb_base = [str(args.adb.resolve())]
    if args.adb_port is not None:
        adb_base += ["-P", str(args.adb_port)]
    reverse_active = False
    try:
        proc = subprocess.run(
            adb_base + ["-s", args.serial, "reverse", f"tcp:{port}", f"tcp:{port}"],
            capture_output=True, text=True, check=False,
        )
        if proc.returncode != 0:
            raise MobileWebError(f"adb reverse failed: {proc.stderr.strip()}")
        reverse_active = True
        url = f"http://127.0.0.1:{port}/index.html"
        print(json.dumps({
            "status": "SERVING",
            "url": url,
            "port": port,
            "device": device,
            "packageKey": args.package_key,
            "buildId": build["buildId"],
            "receiptPin": build["receipt"],
            "instruction": "Open URL in physical Android Chrome, execute touch, touchcancel, rotation, hide/resume, WebGL2 context loss/recovery, post-recovery touch, and quit, then press Enter.",
        }, indent=2, sort_keys=True), flush=True)
        input()
    except (MobileWebError, KeyboardInterrupt) as exc:
        print(f"session aborted: {exc}", file=sys.stderr)
        return 1
    finally:
        if reverse_active:
            subprocess.run(adb_base + ["-s", args.serial, "reverse", "--remove", f"tcp:{port}"],
                           capture_output=True, text=True, check=False)
        server.shutdown()
        server.server_close()
        thread.join(timeout=5.0)

    args.out.parent.mkdir(parents=True, exist_ok=True)
    record = {
        "schema": "nova.platform.mobile_web.http_capture.v1",
        "matrixPin": matrix_info["matrixPin"],
        "packageKey": args.package_key,
        "receiptPin": build["receipt"],
        "buildId": build["buildId"],
        "device": device,
        "serverClosed": True,
        "httpResponses": responses,
    }
    args.out.write_text(json.dumps(record, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(json.dumps({"written": str(args.out), "responses": len(responses)}, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
