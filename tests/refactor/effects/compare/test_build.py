"""RFFX-03. Audit paired hosts and exercise their build boundaries without opening a device."""
import argparse
import json
from pathlib import Path
import re
import shutil

import build as b


def inspect(root, pin):
    report = root / "report.json"
    b.require(b.digest(report) == pin, "build report mismatch")
    info = b.gfx.read(report)
    d = root / "direct"
    b.require(b.inventory(d / "sdk") == info["sdk"]["files"], "shipping SDK drift")
    b.require(b.digest(d / "direct.cmake") == info["inputs"]["tests/refactor/effects/compare/direct.cmake"],
              "private config mismatch")
    for name, sha in info["commands"].items():
        b.require(b.digest(root / name) == sha, f"changed command file: {name}")
    for name, sha in info["inputs"].items():
        b.require(b.digest(b.ROOT / name) == sha, f"input drift: {name}")
    units = {}
    for label in ("plain", "timed"):
        timed = label == "timed"
        provider = d / ("instrumented" if timed else "retired-build/direct")
        library = info["libraries"][label]
        archive = d / ("instrumented/nova_direct_timed.lib" if timed else "sdk/direct/lib/nova_direct.lib")
        b.require(b.digest(archive) == library["archive"], f"{label} archive mismatch")
        b.require(b.digest(provider / "compile_commands.json") == library["compile"] and
                  b.digest(provider / "generated/quad_shaders.hpp") == library["shaders"], "provider evidence drift")
        entries = b.gfx.read(provider / "compile_commands.json")
        picked = [c for c in entries if (b.TIMED if timed else "nova_direct") + ".dir" in c["output"]]
        units[label] = {Path(c["file"]).relative_to(d / ("retired-source" if timed else "source"))
                        for c in picked if Path(c["file"]).name != "clock.cpp"}
        for item in picked:
            b.require(b.switches(item["command"], timed) == library["definitions"], f"{label} profile mismatch")
        b.require(len(picked) == library["units"], "wrong source count")
        bundle = info[label]
        host = d / ("host-" + label)
        b.require(b.inventory(root / label / "bin") == bundle["bin"] and
                  b.digest(host / "NovaCompose.dll") == bundle["bin"]["NovaCompose.dll"], f"{label} binary drift")
        b.require(b.digest(host / "compile_commands.json") == bundle["compile"] and
                  b.digest(host / "NovaCompose.map") == bundle["map"], "host evidence drift")
        symbols = (host / "NovaCompose.map").read_text(encoding="utf-8", errors="replace")
        b.require(all((name in symbols) == timed for name in b.CLOCK), f"clock mismatch: {label}")
        mutex = re.findall(r"\s__imp_(\S+)\s+\w+\s+msvcprt:MSVCP140\.dll", symbols, re.I)
        b.require(set(mutex) == {"_Mtx_lock", "_Mtx_unlock", "?_Throw_Cpp_error@std@@YAXH@Z"},
                  f"unexpected MSVCP imports: {mutex}")
    b.require(units["plain"] == units["timed"], "different renderer units")
    for path in units["plain"]:
        b.require(b.digest(d / "retired-source" / path) == info["inputs"][path.as_posix()], "renderer source drift")
    plain, timed = info["plain"]["bin"], info["timed"]["bin"]
    b.require(plain.keys() == timed.keys() and [k for k in plain if plain[k] != timed[k]] == ["NovaCompose.dll"],
              "only the rendering host may differ")
    return info


# Exercise both public poll entry points without opening a graphics device.
POLL = """#include "host.h"

int main(void) {
    NovaComposeStamp stamps[16] = {0};
    uint32_t count = 7;
    const uint32_t status = NovaComposePoll(stamps, 16, &count, 0);
    return status == 1 && count == 0 && NovaComposeClose() == 0 ? 0 : 1;
}
"""


def exercise(root, work, run):
    d = root / "direct"
    roots = [d / "sdk" / part for part in ("runtime", "resources", "direct")]
    source, native = d / "retired-source", d / "native"
    config = work / "direct.cmake"
    shutil.copyfile(d / config.name, config)
    compile_log = (d / "commands.jsonl").read_text(encoding="utf-8")
    commands = [json.loads(line) for line in compile_log.splitlines()]
    dxc = Path(next(c["argv"][0] for c in commands if c["log"] == "dxc.log"))
    b.timed_config(run, source, native, roots, dxc, work / "forbidden", install=True,
                   error="RFFX requires its isolated Release build")
    # CMake may return success for --install with zero rules. Check the
    # actual graph and absence of an install script instead of that status.
    run("no-install", "ninja", "-C", d / "instrumented", "-t", "query", "install", expected_error="unknown target")
    b.require(not (d / "instrumented/cmake_install.cmake").exists(), "unexpected timed install script")

    # A clock-enabled caller cannot resolve its private query from the public
    # Direct archive. Restore the timed archive and retry in the same directory.
    project = work / "retry"

    def configure(label, archive):
        run(label, "cmake", "-S", native, "-B", project, *b.gfx.lifetime.OPTIONS,
            *b.gfx.lifetime.search_paths(*roots[:2]), "-DNOVA_FX_TIMED=ON", "-DNOVA_SHIPPING=ON",
            f"-DNOVA_TIMED_ARCHIVE={archive.as_posix()}", f"-DNOVA_DIRECT_INCLUDE={roots[2].as_posix()}/include")

    configure("cross-configure", roots[2] / "lib/nova_direct.lib")
    failed = run("cross-link", "cmake", "--build", project, expected_error="PollClock")
    b.require(re.search(r"LNK(?:2019|2001)", failed) and not (project / "NovaCompose.dll").exists(),
              "expected a failed link against the unmodified Direct archive")
    configure("restore", d / "instrumented/nova_direct_timed.lib")
    run("restored-link", "cmake", "--build", project)
    b.n.exports(run, "recovered", project / "NovaCompose.dll", b.HOST_EXPORTS)

    programs = {}
    for name in ("plain", "timed", "recovered"):
        obj = project if name == "recovered" else d / ("host-" + name)
        target = work / name
        target.mkdir()
        shutil.copyfile(obj / "NovaCompose.dll", target / "NovaCompose.dll")
        shutil.copyfile(native / "host.h", target / "host.h")
        probe = target / "poll.c"
        probe.write_text(POLL, encoding="utf-8")
        exe = target / "poll.exe"
        run(name + "-probe", "cl", "/nologo", "/TC", "/std:c11", "/W4", "/WX", "/utf-8", probe,
            "/Fo" + str(target / "poll.obj"), "/Fe" + str(exe), "/link", obj / "NovaCompose.lib")
        run(name + "-closed", exe)
        programs[name] = b.digest(exe)
    return programs


def verify(build, pin, out, vs_root):
    root, work = build.resolve(strict=True), out.resolve()
    b.require(not work.exists() and not work.is_relative_to(root) and not work.is_relative_to(b.ROOT),
              "use a separate new external workspace")
    info = inspect(root, pin)
    work.mkdir(parents=True)
    run = b.embed.Run(work, vs_root=vs_root)
    programs = exercise(root, work, run)
    b.require(inspect(root, pin) == info, "inspection mutated the inputs")
    b.write(work / "report.json", dict(build=pin, test=b.digest(Path(__file__)), commands=b.digest(work / "commands.jsonl"),
                                       rejected=["installed-profile", "timed-install", "cross-link"], polls=programs))
    print(json.dumps(dict(pin=b.digest(work / "report.json"), polls=list(programs))))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--vs-root", type=Path)
    verify(**vars(parser.parse_args()))
