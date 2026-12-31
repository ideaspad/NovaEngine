"""RFFLOW-01. Windows MSVC x64. --build DIR never opens a device. Reserve D3D12 for
--run DIR only. --verify DIR validates the resulting receipts and RGBA files offline.
"""
import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SPEC = importlib.util.spec_from_file_location("counter_native", HERE.parent / "native.py")
native = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(native)
gfx = native.gfx
require, inventory, digest, write, read = gfx.require, gfx.inventory, gfx.digest, gfx.write, gfx.read
EXE = "preview_probe.exe"
DLL = "NovaDirectPreview.dll"
IMAGES = ("pair", "overlay", "reused", "reopened")


def compile_probe(out, producer, vs_root):
    meta = read(producer / "report.json")
    files = meta["preview"]["files"]
    require(inventory(producer / "sdk/preview") == files, "producer SDK drift")
    inputs = dict(meta["inputs"])
    for name in ("probe.cpp", "CMakeLists.txt", "check.py"):
        source = HERE / name
        inputs[source.relative_to(ROOT).as_posix()] = digest(source)
    (out / "project").mkdir()
    for name in ("probe.cpp", "CMakeLists.txt"):
        shutil.copyfile(HERE / name, out / "project" / name)
    sdk = out / "moved SDK"
    shutil.copytree(producer / "sdk/preview", out / "initial")
    (out / "initial").rename(sdk)
    run = native.embed.Run(out, vs_root=vs_root)
    (out / "records.cmake").write_text(
        'string(APPEND CMAKE_CXX_COMPILE_OBJECT " /sourceDependencies <OBJECT>.json")\n', encoding="utf-8")
    build = out / "build"
    project = out / "project"
    hide = sdk / "lib/NovaDirectPreview.lib"
    # Missing import library must be rejected even with the complete producer next door.
    held = hide.rename(out / "withheld.lib")
    try:
        run("missing", "cmake", "-S", project, "-B", build,
            *gfx.lifetime.OPTIONS, *gfx.lifetime.search_paths(sdk), expected_error="NovaDirectPreview.lib")
        require(not (build / "build.ninja").exists(), "configured against an incomplete SDK")
    finally:
        held.rename(hide)
    native.n.direct.configure(run, "probe", project, build, [sdk])
    units, _ = gfx.compile_checked(run, "probe", build, project, sdk / "include")
    require(units.keys() == {project / "probe.cpp", build / "header.cpp"} and
            all(sdk / native.HEADER in headers for headers in units.values()), "public header was not isolated")
    binary, symbols, link = native.binary(run, "app", build / EXE,
                                          {"kernel32.dll", "user32.dll", DLL.lower()})
    require(native.embed.normalized(str(hide)) in link and "Draw@preview@nova" in symbols and
            "__imp_D3D12CreateDevice" not in symbols, "consumer bypassed installed preview")
    run("install", "cmake", "--install", build, "--prefix", out / "deploy")
    deploy = {DLL: files["bin/" + DLL], EXE: binary["dll"]}
    require(inventory(out / "deploy") == deploy and inventory(sdk) == files, "deployment mismatch")
    require(all(digest(ROOT / p) == sha for p, sha in inputs.items()), "sources changed while building")
    pins = {"producer": digest(producer / "report.json"), "inputs": inputs, "sdk": files, "deploy": deploy,
            "commands": digest(out / "commands.jsonl"), "logs": inventory(out / "logs"),
            "project": inventory(project), "consumer": binary, "includes": digest(out / "probe-includes.json")}
    write(out / "build.json", pins)
    return pins


def expected(name):
    """Expand the selected interior 2x2 texels in CPU pixel order, independent of the vertex implementation."""
    require(name in IMAGES, "unknown readback")
    image = bytearray()
    for y in range(48):
        for x in range(64):
            tag = 32 if x < 32 else 96
            if name == "reopened":
                tag = 96
            if name == "reused" and x >= 32:
                tag = 224
            rgba = (tag, 80 if x % 32 < 16 else 160, 100 if y < 24 else 200, 255)
            if name == "overlay":
                if 28 <= x < 36:
                    rgba = (17, 34, 51, 255)
                if 24 <= x < 40 and 16 <= y < 32:
                    rgba = (160, 80 if x < 32 else 160, 100 if y < 24 else 200, 255)
            image.extend(rgba)
    return bytes(image)


def receipts(text):
    """Validate identities, ordering, status codes, fenced lifetimes and independent presentation."""
    lines = text.splitlines()
    position = 0

    def row(event, count):
        nonlocal position
        require(position < len(lines), f"missing {event}")
        parts = lines[position].split()
        position += 1
        require(len(parts) == count + 1 and parts[0] == event and
                all(x.isascii() and x.isdecimal() and len(x) <= 20 for x in parts[1:]),
                f"invalid {event} record at {position}")
        data = tuple(map(int, parts[1:]))
        require(all(x < 2**64 for x in data), "number overflow")
        return data

    def stats(device, live, frame):
        actual = row("stats", 7)
        device = device or actual[0]
        require(device and actual == (device, frame, frame, frame, 64 * live, live, 0), "wrong lifecycle statistics")
        return device

    def reject(frame, status):
        require(row("reject", 2) == (frame, status), f"wrong rejection for {frame}")

    frames = []

    def frame(device, sequence, records, batches, readback):
        result = row("frame", 10)
        display, number, epoch, completion, vendor, adapter, *tail = result
        require((display, number) == (device, sequence) and epoch and completion and
                0 < vendor < 2**32 and 0 < adapter < 2**32, f"invalid identity: {result}")
        require(tail == [records, batches, readback, 0], f"presentation/readback mismatch: {result}")
        if frames:
            prior = frames[-1]
            require((vendor, adapter) == prior[4:6], "adapter changed")
            if prior[0] == device:
                require(epoch == prior[2] and completion > prior[3], "stale submission")
        frames.append(result)

    first = stats(None, 0, 0)
    require(lines[position:position + 2] == ["wrong-thread rejected", "bad-images 9"], "missing input checks")
    position += 2
    stats(first, 1, 0)
    stats(first, 3, 0)
    reject(0, 1)
    for _ in range(3):
        reject(1, 1)
    reject(1, 2)
    stats(first, 3, 0)
    frame(first, 1, 2, 2, 0)
    reject(1, 3)
    frame(first, 2, 4, 4, 0)
    frame(first, 3, 4, 4, 5)
    frame(first, 4, 4, 4, 2)
    reject(3, 3)
    reject(4, 3)
    reject(5, 3)
    stats(first, 2, 4)
    reject(5, 3)
    frame(first, 5, 2, 2, 0)
    stats(first, 1, 5)
    handles = row("handles", 4)
    require(row("closed", 1) == (first,), "first display not closed")
    second = stats(None, 0, 0)
    require(second != first, "display identity reused")
    reject(1, 3)
    frame(second, 1, 2, 1, 0)
    stats(second, 0, 1)
    handles += row("fresh", 1)
    require(all(handles) and len(set(handles)) == 5, "texture identity reused")
    require(row("closed", 1) == (second,) and position == len(lines), "bad shutdown")
    return {"frames": [list(r) for r in frames], "textures": list(handles)}


def validate(directory):
    require(set(inventory(directory)) == {"stdout.log", "stderr.log", *(name + ".rgba" for name in IMAGES)},
            "unexpected files in capture")
    require((directory / "stderr.log").read_bytes() == b"", "application reported a failure")
    checked = receipts((directory / "stdout.log").read_text(encoding="ascii"))
    for name in IMAGES:
        require((directory / (name + ".rgba")).read_bytes() == expected(name), f"{name}: wrong RGBA readback")
    return {**checked, "files": inventory(directory)}


def verify_build(work):
    pins = read(work / "build.json")
    producer = work / "producer"
    require(digest(producer / "report.json") == pins["producer"] and
            digest(producer / "commands.jsonl") == read(producer / "report.json")["commands"],
            "producer records changed")
    for folder in ("project", "deploy", "logs"):
        require(inventory(work / folder) == pins[folder], f"{folder} drift")
    require(inventory(work / "moved SDK") == pins["sdk"] and
            inventory(producer / "sdk/preview") == pins["sdk"], "installed SDK drift")
    for name, field in (("commands.jsonl", "commands"), ("probe-includes.json", "includes")):
        require(digest(work / name) == pins[field], f"{name} drift")
    require(digest(work / "build/preview_probe.map") == pins["consumer"]["map"], "link map changed")
    require(all(digest(ROOT / p) == sha for p, sha in pins["inputs"].items()), "source changed since build")


def execute(work):
    verify_build(work)
    capture = work / "capture"
    capture.mkdir()
    program = work / "deploy" / EXE
    env = {k: os.environ[k] for k in ("SYSTEMROOT", "WINDIR", "PROGRAMDATA", "SYSTEMDRIVE")}
    env.update(PATH=str(Path(env["SYSTEMROOT"]) / "System32"), TEMP=str(work / "temp"), TMP=str(work / "temp"))
    with (capture / "stdout.log").open("xb") as stdout, (capture / "stderr.log").open("xb") as stderr:
        code = subprocess.run([program], cwd=capture, env=env, stdout=stdout, stderr=stderr, timeout=180).returncode
    write(work / "process.json", dict(program=str(program), cwd=str(capture), exit=code, files=inventory(capture)))
    require(code == 0, f"probe returned {code}: {capture / 'stderr.log'}")
    verify_build(work)
    write(work / "summary.json", summary(work))


def summary(work):
    process = read(work / "process.json")
    capture = work / "capture"
    require(process == dict(program=str(work / "deploy" / EXE), cwd=str(capture), exit=0, files=inventory(capture)),
            "capture process or artifacts changed")
    return dict(test="RFFLOW-01-PREVIEW-TEST", build=digest(work / "build.json"),
                process=digest(work / "process.json"), **validate(capture))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    for name in ("build", "run", "verify"):
        mode.add_argument("--" + name, type=Path)
    parser.add_argument("--vs-root", type=Path)
    parser.add_argument("--dxc", type=Path)
    args = parser.parse_args()
    work = (args.build or args.run or args.verify).resolve()
    if work.is_relative_to(ROOT):
        parser.error("use an external directory")
    if args.build:
        if work.exists():
            parser.error("use a new build directory")
        producer = work / "producer"
        native.renderer(producer, args.vs_root, args.dxc)
        compile_probe(work, producer, args.vs_root)
        verify_build(work)
        print("build only", digest(work / "build.json"))
        return
    if args.run:
        execute(work)
    verify_build(work)
    require(read(work / "summary.json") == summary(work), "receipt drift")
    print("verified", digest(work / "summary.json"))


if __name__ == "__main__":
    main()
