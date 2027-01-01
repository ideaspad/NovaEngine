"""Controlled RFPORT-04 capture on one explicitly reserved Android Chrome device."""

from __future__ import annotations

import argparse
import json
import os
import re
import secrets
import socket
import subprocess
import sys
from contextlib import contextmanager
from http.client import HTTPException
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from evidence import replay
from page import new_page, wake
from service import Capture, Site, exercise
from shipment import ROOT, cdp, check, digest, freeze, snapshot_tools

CHROME = "localabstract:chrome_devtools_remote"


def reservations(args, serial):
    check(re.fullmatch("[a-zA-Z0-9]{8,40}", serial), "explicit private physical serial required")
    check(
        re.fullmatch("[A-Za-z0-9_-]+", args.device_tag)
        and re.fullmatch(r"[A-Za-z][A-Za-z0-9_]*(?:\.[A-Za-z][A-Za-z0-9_]*)+", args.launcher),
        "explicit device codename and launcher package required",
    )
    check(
        all(serial.casefold() not in label.casefold() for label in (args.lease, args.device_tag, args.model)),
        "private serial in public label",
    )
    test_ports = {args.host, args.phone, args.forward}
    check(len(test_ports) == 3 and all(20000 <= p <= 65000 for p in test_ports), "three distinct high ports")
    check(0 < args.adb_port < 65536 and args.adb_port not in test_ports, "existing ADB port")
    check(
        args.out.is_absolute()
        and not os.path.lexists(args.out)
        and not any(args.out.resolve().is_relative_to(p.resolve()) for p in (ROOT, args.desktop)),
        "new output outside checkout and producer run required",
    )
    return {
        "device:" + serial.lower(),
        "android:" + serial.lower(),
        "android:" + args.device_tag.lower(),
        "web-devices",
        args.out.resolve().as_posix().casefold(),
        f"adb:reverse:{args.phone}",
        f"adb:forward:{args.forward}",
        f"tcp:127.0.0.1:{args.host}",
        f"tcp:127.0.0.1:{args.forward}",
    }


def approval(rows, args, serial):
    wanted = reservations(args, serial)
    owned = [
        r for r in rows if r["state"] == "Active" and r["owner"] == args.owner and r["task"] == args.lease
    ]
    check(
        len(owned) == 1 and wanted <= set(owned[0]["resources"]),
        "missing active owner, phone, output or port lease",
    )


def transport(args, serial):
    rows = json.loads(
        subprocess.check_output([sys.executable, "-B", "scripts/agent_claims.py", "list"], cwd=ROOT)
    )
    approval(rows, args, serial)
    check(
        os.name == "nt"
        and args.adb.is_absolute()
        and args.adb.is_file()
        and args.adb.name.lower() == "adb.exe",
        "explicit approved ADB binary",
    )
    env = {
        k: v
        for k, v in os.environ.items()
        if not k.upper().startswith(("ADB_", "ANDROID_ADB_"))
        and k.upper() not in ("ANDROID_SERIAL", "NOVA_TEST_SERIAL")
    }

    def adb(*cmd):
        try:
            with socket.create_connection(("127.0.0.1", args.adb_port), timeout=2):
                pass
            proc = subprocess.run(
                [str(args.adb), "-P", str(args.adb_port), "-s", serial, *cmd],
                timeout=15,
                capture_output=True,
                stdin=subprocess.DEVNULL,
                env=env,
                check=False,
            )
            check(proc.returncode == 0 and not proc.stderr.strip(), "ADB operation refused " + cmd[0])
            return proc.stdout.decode("utf-8").strip()
        except (OSError, UnicodeError, subprocess.SubprocessError):
            raise RuntimeError("existing ADB transport unavailable") from None

    return adb


def physical(adb, model, tag, version):
    check(adb("get-state") == "device", "authorized physical device required")
    props = {
        "model": "ro.product.model",
        "device": "ro.product.device",
        "android": "ro.build.version.release",
        "abi": "ro.product.cpu.abi",
    }
    identity = {k: adb("shell", "getprop", v) for k, v in props.items()}
    check(
        identity["model"] == model
        and identity["abi"] == "arm64-v8a"
        and identity["device"]
        and all(adb("shell", "getprop", k) != "1" for k in ("ro.kernel.qemu", "ro.boot.qemu")),
        "wrong phone",
    )
    info = adb("shell", "dumpsys package com.android.chrome | grep 'versionName=' | head -n1")
    match = re.fullmatch(r"versionName=(\d+(?:\.\d+){3})", info)
    check(match, "stock installed Google Chrome unavailable")
    check(identity["device"] == tag and match[1] == version, "unexpected hardware or Chrome")
    return dict(identity, chrome=match[1], package="com.android.chrome")


def mapping(adb, kind, serial, port, dest):
    rows = [
        p
        for line in adb(kind, "--list").splitlines()
        if len(p := line.split()) >= 2 and p[-2] == f"tcp:{port}"
    ]
    if not rows:
        return False
    check(
        len(rows) == 1
        and len(rows[0]) in (2, 3)
        and rows[0][-1] == dest
        and (kind != "forward" or rows[0][:-2] == [serial]),
        "mismatched mapping",
    )
    return True


@contextmanager
def mapped(adb, kind, serial, port, dest, log):
    check(kind in ("forward", "reverse"), "mapping direction")
    check(not mapping(adb, kind, serial, port, dest), "mapping occupied")
    log(kind + "Vacant", port=port)
    try:
        adb(kind, "--no-rebind", "tcp:" + str(port), dest)
    except BaseException:
        # No acknowledgement means no right to remove the mapping.
        log(kind + "Unconfirmed", port=port)
        raise
    try:
        check(mapping(adb, kind, serial, port, dest), "missing mapping")
        log(kind + "Mapped", port=port, to=dest)
        yield
    finally:
        check(mapping(adb, kind, serial, port, dest), "lost mapping")
        log(kind + "Owned", port=port, to=dest)
        adb(kind, "--remove", "tcp:" + str(port))
        check(not mapping(adb, kind, serial, port, dest), "mapping remains")
        log(kind + "Removed", port=port)


def unused(port):
    with socket.socket() as s:
        if os.name == "nt":
            s.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        s.bind(("127.0.0.1", port))


def execute(args):
    serial = os.environ.get("NOVA_TEST_SERIAL", "")
    adb = transport(args, serial)
    out = args.out.resolve()
    delivery = freeze(args.desktop, args.desktop_pin, args.archive)
    out.mkdir(parents=True)
    run = Capture(out, delivery, secrets.token_hex(16), args.host, args.phone, args.forward)
    run.log(
        "frozen",
        identity=delivery.identity,
        scripts=snapshot_tools(out),
        tag=args.device_tag,
        model=args.model,
        host=args.host,
        phone=args.phone,
        forward=args.forward,
        ordinary=args.allow_new_page,
        lease=args.lease,
    )
    try:
        handset = physical(adb, args.model, args.device_tag, args.chrome_version)
        run.log("device", identity=handset)
        unused(args.host)
        unused(args.forward)
        with Site(run) as first, Site(run) as reserved:
            first.server_bind()
            first.listen()
            with (
                mapped(adb, "reverse", serial, args.phone, f"tcp:{args.host}", run.log),
                mapped(adb, "forward", serial, args.forward, CHROME, run.log),
                wake(run, adb, out, args.launcher),
                new_page(run, handset["chrome"], args.allow_new_page) as tab,
            ):
                exercise(run, adb, first, reserved, tab)
        unused(args.host)
        run.log("finished", siteClosed=True, warmup=digest(out / "warmup.jsonl"))
    except BaseException as exc:
        run.log("failed", category=type(exc).__name__)
        raise
    pin = digest(out / "events.jsonl")
    print("events", pin, flush=True)
    result = replay(
        out,
        pin,
        args.desktop,
        args.desktop_pin,
        args.device_tag,
        args.model,
        args.chrome_version,
        args.archive,
    )
    with (out / "result.json").open("x", encoding="utf8") as f:
        json.dump(result, f, indent=2)
    print(json.dumps(result, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("owner", "lease", "device-tag", "model", "chrome-version", "launcher", "desktop-pin"):
        parser.add_argument("--" + key, required=True)
    for key in ("host", "phone", "forward", "adb-port"):
        parser.add_argument("--" + key, type=int, required=True)
    for key in ("adb", "desktop", "out"):
        parser.add_argument("--" + key, type=Path, required=True)
    parser.add_argument("--archive", type=Path, help="ZIP for the original archived desktop producer")
    parser.add_argument(
        "--allow-new-page",
        action="store_true",
        help="permit the new local page if temporary browser contexts are unsupported",
    )
    args = parser.parse_args()
    try:
        execute(args)
    except (
        OSError,
        ValueError,
        TypeError,
        LookupError,
        RuntimeError,
        subprocess.SubprocessError,
        HTTPException,
        cdp.CdpCaptureError,
    ) as exc:
        # Never include a raw device ID, local launch URL or browser response in a log.
        where = exc.__traceback__
        while where.tb_next:
            where = where.tb_next
        label = where.tb_frame.f_code.co_name
        print(
            f"{type(exc).__name__} at {label}:{where.tb_lineno}. Retain the failed output and verify cleanup.",
            file=sys.stderr,
        )
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
