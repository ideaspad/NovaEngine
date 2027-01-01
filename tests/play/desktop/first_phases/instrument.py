"""Emit the four S1 diagnostic host files into a fresh external directory. No build or player launch."""

import argparse
import hashlib
from pathlib import Path


ROOT = Path(__file__).resolve().parents[4]
TEMPLATES = {
    "windows/main.cpp": "shells/windows_dx12/library/main.cpp",
    "shared/frame.cpp": "templates/library/shared/frame.cpp",
    "project/project.cpp": "sdk/csharp/Nova.Game.cpp",
}

# Preserve the measured Windows probe's source bytes (LF implementation, CRLF declaration).
PROBE = r'''#include "s1_probe.hpp"
namespace S1Probe {
struct Point { const char* stage; uint64_t stamp; uint64_t cycles; };
struct Sample { uint64_t frame; unsigned count; Point points[24]; };
static Sample data[128]{};
static unsigned used = 0;
static Sample* current = nullptr;
void Mark(const char* stage) noexcept {
    if (!current || current->count >= 24) return;
    LARGE_INTEGER qpc{};
    ULONG64 cycles = 0;
    QueryPerformanceCounter(&qpc);
    QueryThreadCycleTime(GetCurrentThread(), &cycles);
    current->points[current->count++] = {stage, static_cast<uint64_t>(qpc.QuadPart), cycles};
}
void Begin() noexcept {
    current = used < 128 ? &data[used++] : nullptr;
    Mark("start");
}
void End(uint64_t frame) noexcept {
    Mark("finish");
    if (current) current->frame = frame;
    current = nullptr;
}
void Dump() noexcept {
    for (unsigned i = 0; i < used; ++i) {
        const Sample& sample = data[i];
        for (unsigned j = 0; j < sample.count; ++j) {
            const Point& p = sample.points[j];
            printf("S1_PHASE frame=%llu stage=%s qpc=%llu cycles=%llu\n", sample.frame, p.stage, p.stamp, p.cycles);
        }
    }
}
} // namespace S1Probe'''

HEADER = '#pragma once\r\nnamespace S1Probe { void Mark(const char* stage) noexcept; }\r\n'


def replace(text, marker, value):
    if text.count(marker) != 1:
        raise ValueError(f"expected one host marker {marker!r}")
    return text.replace(marker, value)


def mark(text, marker, stage):
    return replace(text, marker, f'S1Probe::Mark("{stage}");\n    {marker}')


def instrument(host, frame, project):
    tick = "        const Status result = app::Tick(owner, now, pixels, frame);"
    host = replace(host, '#include <wchar.h>\n', '#include <wchar.h>\n\n' + PROBE + '\n')
    host = replace(host, tick, "        S1Probe::Begin();\n" + tick + "\n        S1Probe::End(frame.report.token.frameId);")
    host = replace(host, '    Memory("stop");', '    Memory("stop");\n    S1Probe::Dump();')

    include = '#include "s1_probe.hpp"\n'
    frame = include + frame
    for marker, stage in (
        ("const Status opened = BeginFrame", "prepared"),
        ("const Status played = DispatchFrame", "opened"),
        ("Status result = Select(work, view.token);", "dispatch"),
        ("result = project::Play", "input"),
        ("if (output.outfit >= 2", "project"),
        ("State& state = work.state;\n    r::Store& assets = *state.assets.store;\n    r::Lease leases", "submit"),
        ("const Status closed = EndFrame", "dispatched"),
        ("out.game = state.game;", "closed"),
        ("const Status changed = UpdateContent", "inspected"),
        ("const Status result = Validate", "content"),
    ):
        frame = mark(frame, marker, stage)
    draw = "g::Draw(*state.graphics.display, *state.worlds.store, token, request, output, work.frame.receipt);"
    frame = replace(frame, "return " + draw, 'S1Probe::Mark("drawBegin");\n    const Status drawn = ' + draw
                    + '\n    S1Probe::Mark("drawEnd");\n    return drawn;')

    project = mark(include + project, "const uint32_t played = game.table.frame", "managedBegin")
    for marker, stage in (
        ("view.monotonicNs, view.elapsedNs);", "managedEnd"),
        ("frame->read = true;", "readEnd"),
        ("frame->written = true;", "writeEnd"),
    ):
        project = replace(project, marker, marker + f'\n    S1Probe::Mark("{stage}");')
    for entry, stage in (("const uint32_t result = Check", "readBegin"), ("if (count < 3", "writeBegin")):
        start = "using namespace nova::project;\n    "
        project = replace(project, start + entry, start + f'S1Probe::Mark("{stage}");\n    ' + entry)
    return {"windows/main.cpp": host, "shared/frame.cpp": frame, "project/project.cpp": project,
            "shared/s1_probe.hpp": HEADER}


def generate(destination, source=None):
    destination = destination.resolve()
    if destination.is_relative_to(ROOT) or (source and destination.is_relative_to(source.resolve())):
        raise ValueError("choose a new location outside the checkout and the source")
    files = [(source / name if source else ROOT / default) for name, default in TEMPLATES.items()]
    copies = instrument(*(f.read_text(encoding="utf-8") for f in files))
    destination.mkdir()
    for name, body in copies.items():
        output = destination / name
        output.parent.mkdir(exist_ok=True)
        with output.open("xb") as stream:
            stream.write(body.encode("utf-8"))
        print(hashlib.sha256(output.read_bytes()).hexdigest(), name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--src", type=Path, help="S1 staged src directory, defaults to checkout templates")
    args = parser.parse_args()
    generate(args.out, args.src)
