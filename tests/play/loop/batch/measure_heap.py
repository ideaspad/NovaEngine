"""Separate World allocation profile. Never links into the four SDK consumer artifacts."""
import argparse
import csv
from pathlib import Path
import shutil
import statistics
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build
from capture import FRAMES, GAMES, HERE, ROOT, compiler, require, save, sdk_manifest, sha
import evidence


def instrument(source, target, edits):
    text = source.read_text(encoding="utf-8")
    for marker, extra in edits:
        require(text.count(marker) == 1, f"{source}: expected one {marker}")
        text = text.replace(marker, marker + "\n" + extra)
    target.write_text(text, encoding="utf-8", newline="\n")


def compile_profile(sdk, work, vcvars):
    env = build.environment(work, vcvars)
    foundation = work / "foundation"
    # Copy headers together so all translation units share a single allocator definition.
    source = ROOT / "engine/foundation"
    for header in source.rglob("*.hpp"):
        target = foundation / header.relative_to(source)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(header, target)
    allocator = Path("memory/allocator.hpp")
    instrument(source / allocator, foundation / allocator, (
        ("m_totalAllocationCount.fetch_add(1, std::memory_order_relaxed);", "        ::allocation_probe::Allocate(sizeBytes);"),
        ("m_totalDeallocationCount.fetch_add(1, std::memory_order_relaxed);", "        ::allocation_probe::Free(sizeBytes);"),
    ))
    instrument(HERE / "batch.cpp", work / "batch.cpp", (
        ("auto& sample = samples[i];\n        sample.start = Nanoseconds(frequency);", "        allocation_probe::Begin();"),
        ("sample.elapsed = Nanoseconds(frequency) - sample.start;", "        allocation_probe::End(i);"),
        ("ok = scene.Close() && ok;", "    ok = allocation_probe::Flush() && ok;"),
    ))
    kit = sdk / "kit/sdk"
    world = ROOT / "engine/scene/library/src"
    flags = ["cl.exe", "/nologo", "/std:c++20", "/O2", "/MD", "/EHs-c-", "/GR-", "/permissive-", "/utf-8",
             "/W4", "/WX", "/fp:precise", "/D_HAS_EXCEPTIONS=0", "/D_WIN32_WINNT=0x0a00", "/DNOVA_NATIVE",
             "/FI" + str(HERE / "heap_probe.hpp"), "/c"]
    flags.extend("/I" + str(p) for p in (HERE, world, foundation, kit / "world/include", kit / "runtime/include"))
    objects, inputs = [], {}
    sources = (work / "batch.cpp", world / "world.cpp", world / "world_commit.cpp",
               ROOT / "engine/bridges/scene/world_service.cpp")
    for item in sources:
        dep = work / (item.stem + ".json")
        build.run_tool(work, env, [*flags, "/sourceDependencies", str(dep), str(item)])
        objects.append(item.stem + ".obj")
        seen = [Path(path) for path in evidence.load(dep)["Data"]["Includes"]]
        if item != sources[0]:
            require(foundation / allocator in seen and source / allocator not in seen, f"uninstrumented {item}")
        for path in [item, *seen]:
            if path.is_relative_to(ROOT) or path.is_relative_to(work) or path.is_relative_to(kit):
                inputs[str(path)] = sha(path)
    build.run_tool(work, env, ["link.exe", "/NOLOGO", "/MACHINE:X64", "/OPT:REF", "/INCREMENTAL:NO",
                               "/OUT:profile.exe", "/MAP:profile.map", *objects, str(kit / "runtime/lib/nova_runtime.lib")])
    return dict(inputs=inputs, originalAllocatorSha256=sha(source / allocator), originalAdapterSha256=sha(HERE / "batch.cpp"),
                exeSha256=sha(work / "profile.exe"), mapSha256=sha(work / "profile.map"))


def counters(path):
    with path.open(encoding="ascii", newline="") as file:
        rows = [{key: int(v) for key, v in row.items()} for row in csv.DictReader(file)]
    require(len(rows) == FRAMES, f"{path}: sample count")
    previous = None
    for frame, sample in enumerate(rows, 1):
        start, end = sample["start"], sample["end"]
        require(sample["frame"] == frame and (previous is None or start == previous)
                and start + sample["allocated"] - sample["released"] == end
                and sample["peak"] >= max(start, end) and sample["allocations"] > 0 and sample["frees"] > 0,
                f"{path}: unbalanced frame {frame}")
        previous = end
    timed = rows[16:]
    stats = {}
    for key in ("allocated", "allocations", "released", "frees", "peak"):
        values = [row[key] for row in timed]
        stats[key] = dict(median=statistics.median(values), minimum=min(values), maximum=max(values))
    return dict(frames=len(rows), samples=len(timed), sha256=sha(path), perFrame=stats, liveBytesAfterClose=0)


def run(sdk, frames, out, vcvars):
    require(not any(out.is_relative_to(p) for p in (ROOT, sdk, frames)), "fresh external output required")
    info = sdk_manifest.verify(sdk)
    cpu = evidence.summary(frames)
    require(cpu["sdkPin"] == info["installPin"] and evidence.load(frames / "summary.json") == cpu, "CPU mismatch")
    work = out / "work"
    work.mkdir(parents=True)
    compilation = compile_profile(sdk, work, vcvars)
    games = {}
    for game in GAMES:
        folder = out / game
        folder.mkdir()
        replay = frames / game / "input.bin"
        compiler._run(folder, "profile_failed", work / "profile.exe", "--mode", "native", "--frames", replay,
                      "--out", folder / "result")
        digest = sha(folder / "result/frames.bin")
        require(digest == cpu["games"][game]["inputSha256"], f"{game}: profile changed rows")
        games[game] = dict(framesSha256=digest, **counters(folder / "heap.csv"))
    report = dict(schema="nova.play.batch.heap.v1", sourceBuild=compilation, cpuPin=sha(frames / "summary.json"),
                  scope="instrumented World HeapAllocator, successful requested bytes only", games=games)
    save(out / "summary.json", report)
    print(sha(out / "summary.json"), games)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("sdk", "frames", "out"):
        parser.add_argument("--" + flag, type=Path, required=True)
    parser.add_argument("--vcvars", default=build.VCVARS, type=Path)
    run(**{name: path.resolve() for name, path in vars(parser.parse_args()).items()})
