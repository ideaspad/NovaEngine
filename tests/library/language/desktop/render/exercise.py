"""CPU is the default. Explicit --mode d3d needs an exclusive D3D12 slot and opens a hidden HWND."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess


def check(value, message):
    if not value:
        raise RuntimeError(message)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def parse_json(text):
    def checked_object(pairs):
        value = dict(pairs)
        check(len(value) == len(pairs), "duplicate receipt key")
        return value

    def invalid(token):
        raise RuntimeError(f"invalid numeric literal {token}")

    return json.loads(text, object_pairs_hook=checked_object, parse_constant=invalid)


def load(path):
    return parse_json(path.read_text(encoding="utf-8-sig"))


def inventory(folder):
    return {p.relative_to(folder).as_posix(): digest(p) for p in sorted(folder.rglob("*")) if p.is_file()}


def validate_trace(lines, runtime, argv):
    # The host also probes DLLs it never loads. Only the actual load, context
    # initialization and component resolution attest what this process used.
    def norm(value):
        return str(value).replace("\\", "/").casefold()

    loaded = "loaded library from "
    expected = [("initialized context for config: ", norm(argv[-2])),
                (loaded, norm(runtime["coreclr"])),
                ("component main assembly path: ", norm(argv[-1]))]
    events = []
    for line in lines:
        line = norm(line.strip())
        for prefix, _ in expected:
            if line.startswith(prefix):
                target = line[len(prefix):]
                if prefix != loaded or target.endswith("/coreclr.dll"):
                    events.append((prefix, target))
                break
    check(events == expected, "wrong runtime, config or game in host trace")


FIELDS = {
    "START": "id generation registration retired",
    "VALUE": "source frame serial bits alpha",
    "DRAW": "id generation frame source submission mount device alpha revision contentBuild",
    "CPU": "frame records rgba texel",
    "GPU": "device frame first vendor adapter epoch fence presented pixels",
    "STOP": "released sources",
    "FINAL": "pid vm coreclr build ok",
}


def positive(value, bits=64):
    check(re.fullmatch(r"[1-9][0-9]{0,19}", value) and int(value) < 1 << bits,
          f"invalid uint{bits} {value[:25]}")
    return int(value)


def validate(raw, pid, mode, managed, edited, build_id, content):
    check(type(pid) is int and 0 < pid < 1 << 32 and mode in ("cpu", "d3d"), "invalid launch")
    check(raw.isascii() and raw.endswith(b"\n"), "truncated or non-ASCII host log")
    events = []
    for line in raw.decode("ascii").splitlines():
        kind, *fields = line.split(" ")
        check(kind in FIELDS, line[:180])
        row = {}
        for field in fields:
            key, eq, value = field.partition("=")
            check(eq and key and value and key not in row, f"invalid field {field[:30]}")
            row[key] = value
        check(" ".join(row) == FIELDS[kind], f"wrong {kind} fields")
        events.append((kind, row))
    index = 0

    def expect(kind, **fields):
        nonlocal index
        check(index < len(events), f"missing {kind}")
        actual, row = events[index]
        index += 1
        check(actual == kind and all(row.get(k) == str(v) for k, v in fields.items()),
              f"event {index}, expected {kind} {fields}, got {actual} {str(row)[:180]}")
        return row

    epochs = set()
    registrations = set()
    captures = []
    adapters = set()
    results = []
    for generation in range(2):
        start = expect("START", retired=generation)
        epoch = positive(start["id"], 32), positive(start["generation"], 32)
        reg = positive(start["registration"])
        check(reg not in registrations and epoch not in epochs, "duplicate generation")
        registrations.add(reg)
        epochs.add(epoch)
        mount = None
        previous = 0
        previous_gpu = None
        for source in (1, 2):
            alpha = 255 if source == 2 else (128 if edited else 64)
            bits = "3f800000" if source == 2 else ("3f000000" if edited else "3e800000")
            frame = source + 1
            value = expect("VALUE", source=source, frame=frame, alpha=alpha, bits=bits)
            serial = positive(value["serial"])
            check(serial > previous, "ticket order")
            previous = serial
            if mode == "cpu":
                expect("CPU", frame=frame, records=1, rgba=f"ffffff{alpha:02x}", texel="ff0000ff")
            else:
                gpu = expect("GPU", frame=frame, first=2, presented=source)
                for field in ("vendor", "adapter"):
                    check(re.fullmatch(r"[0-9a-f]{4,8}", gpu[field]) and
                          gpu[field] == f"{int(gpu[field], 16):04x}", f"invalid {field}")
                adapter = int(gpu["vendor"], 16), int(gpu["adapter"], 16)
                check(min(adapter) > 0 and adapter[0] != 0x1414, "hardware adapter required")
                adapters.add(adapter)
                token = positive(gpu["device"]), positive(gpu["epoch"]), positive(gpu["fence"])
                check(previous_gpu is None or (token[:2] == previous_gpu[:2] and token[2] > previous_gpu[2]),
                      "unexpected queue token")
                previous_gpu = token
                check(re.fullmatch(r"[0-9a-f]{16384}", gpu["pixels"]), "invalid 64x32 RGBA8 readback")
                pixels = bytes.fromhex(gpu["pixels"])
                foreground = bytes([alpha, 0, 0, 255])
                black = b"\x00\x00\x00\xff"
                expected = (foreground * 16 + black * 48) * 16 + black * (64 * 16)
                if pixels != expected:
                    pos = next(i for i, (a, b) in enumerate(zip(pixels, expected, strict=True)) if a != b)
                    raise RuntimeError(f"first pixel mismatch at ({pos // 4 % 64},{pos // 256}) channel {pos % 4}: "
                                       f"{pixels[pos]} != {expected[pos]}")
                captures.append(hashlib.sha256(pixels).hexdigest())
            draw = expect("DRAW", id=epoch[0], generation=epoch[1], frame=frame, source=source, submission=source,
                          device=0, alpha=alpha, revision=content["revision"], contentBuild=content["contentBuild"])
            # Each app mounts V05 once. GPU.device is independent of this CPU mount.
            current = positive(draw["mount"])
            check(mount is None or current == mount, "V05 mount changed within one application")
            mount = current
            results.append((source, frame, alpha))
        expect("STOP", released=1, sources=0)
    expect("FINAL", pid=pid, vm=int(managed), coreclr=int(managed), build=build_id, ok=1)
    check(index == len(events) and len(adapters) == int(mode == "d3d"), "event or adapter drift")
    return {"draws": results, "adapters": sorted(adapters), "imageSha256": captures}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--mode", choices=("cpu", "d3d"), default="cpu")
    args = parser.parse_args()
    build = args.build.resolve(strict=True)
    work = args.work.resolve()
    mode = args.mode
    check(args.work.is_absolute() and not work.is_relative_to(build), "fresh external output required")
    summary = load(build / "summary.json")
    artifacts = load(build / "artifacts.json")
    runtime = load(build / "runtime.json")
    content = load(build / "input.json")
    check(all(digest(build / name) == sha for name, sha in summary["receipts"].items()), "build receipt changed")
    check(inventory(build / "pack") == content["files"], "resource input changed")
    check(inventory(build / "consumer") == load(build / "sources.json"), "consumer source changed")
    work.mkdir(parents=True, exist_ok=False)
    shutil.copytree(build / "pack", work / "pack")
    for language in ("native", "managed"):
        shutil.copyfile(build / "bin" / f"{mode}_{language}.exe", work / f"{language}.exe")
    for variant in ("baseline", "edited"):
        shutil.copytree(build / variant, work / variant)
    env = {key: os.environ[key] for key in ("SystemRoot", "WINDIR", "COMSPEC")}
    env.update(PATH=str(Path(env["SystemRoot"]) / "System32"), TMP=str(work), TEMP=str(work),
               USERPROFILE=str(work), DOTNET_ROOT=str(Path(runtime["dotnet"]).parent), DOTNET_HOST_TRACE="1",
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1", DOTNET_PROCESSOR_COUNT="2")
    attempts = {}

    def verified():
        check(all(digest(build / name) == sha for name, sha in artifacts.items()), "build drift")
        check(inventory(work / "pack") == content["files"], "pack drift")
        for language in ("native", "managed"):
            check(digest(work / f"{language}.exe") == artifacts[f"bin/{mode}_{language}.exe"], "host changed")
        for variant in ("baseline", "edited"):
            expected = {k.split("/", 1)[1]: sha for k, sha in artifacts.items() if k.startswith(variant + "/")}
            check(inventory(work / variant) == expected, "game changed")
        check(digest(Path(runtime["hostfxr"])) == runtime["hostfxrSha256"] and
              digest(Path(runtime["coreclr"])) == runtime["coreclrSha256"], "runtime drift")

    for name in ("native", "baseline", "edited", "recovery"):
        verified()
        managed = name != "native"
        game = "baseline" if name == "recovery" else name
        program = "managed.exe" if managed else "native.exe"
        argv = [work / program, "--cpu" if mode == "cpu" else "--d3d12", *content["row"][-2:]]
        if managed:
            argv += [runtime["hostfxr"], work / game / "Desktop.runtimeconfig.json", work / game / "Desktop.dll"]
        trace = work / f"{name}.trace"
        log = work / f"{name}.log"
        with subprocess.Popen(argv, env={**env, "DOTNET_HOST_TRACEFILE": str(trace)}, cwd=work,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                              creationflags=subprocess.CREATE_NO_WINDOW) as proc:
            try:
                output, _ = proc.communicate(timeout=180)
            except subprocess.TimeoutExpired:
                proc.kill()
                output, _ = proc.communicate()
                log.write_bytes(output)
                raise
        log.write_bytes(output)
        attempt = {"pid": proc.pid, "exit": proc.returncode, "argv": [str(a) for a in argv], "log": digest(log),
                   "trace": digest(trace) if trace.is_file() else None, "host": digest(work / program),
                   "assembly": digest(work / game / "Desktop.dll") if managed else None}
        with (work / "attempts.jsonl").open("a", encoding="utf-8") as file:
            file.write(json.dumps({"name": name, **attempt}) + "\n")
        print(name, proc.returncode, flush=True)
        check(proc.returncode == 0, f"see {log}: {output[-400:]!r}")
        check(trace.is_file() == managed, f"unexpected runtime in {name}")
        if managed:
            validate_trace(trace.read_text("utf-8-sig").splitlines(), runtime, argv)
        attempt["observed"] = validate(output, proc.pid, mode, managed, name == "edited", summary["buildId"], content)
        attempts[name] = attempt
    verified()
    control = attempts["native"]["observed"]
    edited = attempts["edited"]["observed"]
    check(control == attempts["baseline"]["observed"] == attempts["recovery"]["observed"], "control drift")
    check(edited["adapters"] == control["adapters"], "adapter changed")
    if mode == "d3d":
        check([a != b for a, b in zip(control["imageSha256"], edited["imageSha256"], strict=True)]
              == [True, False, True, False], "unexpected image differences")
    result = {"mode": mode, "hardware": mode == "d3d", "script": digest(Path(__file__)),
              "build": digest(build / "summary.json"), "attempts": attempts}
    path = work / "summary.json"
    path.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print(mode, digest(path))


if __name__ == "__main__":
    main()
