"""RFCORE-03. Measure only the three private Direct expansion arrays, off the timed path."""
from pathlib import Path


PROJECT = """\
cmake_minimum_required(VERSION 3.23)
project(DirectAllocationDiagnostic LANGUAGES CXX)
set(NOVA_SHIPPING ON)
find_package(NovaDirect 1.0.0 EXACT CONFIG REQUIRED)
string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
set(engine "${CMAKE_CURRENT_SOURCE_DIR}/../source/engine")
add_executable(alloc ../app/alloc.cpp ../app/io.cpp)
target_link_libraries(alloc PRIVATE Nova::Direct)
target_include_directories(alloc PRIVATE "${engine}/library/direct" "${engine}/rendering/library/public"
    "${engine}/rendering/library/src" "${engine}/scene/library/public" "${engine}/asset/library/src"
    "${engine}/foundation" "${engine}/rendering/rhi" "${engine}/rendering/rhi/backends/d3d12")
set_target_properties(alloc PROPERTIES CXX_EXTENSIONS OFF UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON)
target_compile_features(alloc PRIVATE cxx_std_20)
target_compile_definitions(alloc PRIVATE NOVA_BACKEND_D3D12=1 NOVA_RHI_ENABLE_TEST_HOOKS=0
    NOVA_GRAPHICS_DIRECT=1 NOVA_SHIPPING=1 _HAS_EXCEPTIONS=0)
target_compile_options(alloc PRIVATE /W4 /WX /GR- /EHs-c- /permissive- /utf-8 /Zc:__cplusplus /fp:precise /Gy /Gw)
target_link_options(alloc PRIVATE /MAP:alloc.map /INCREMENTAL:NO)
"""


def _validate(output: str) -> dict:
    lines = output.splitlines()
    if not lines or lines[-1] != "cleanup=ok" or not lines[0].startswith("layout "):
        raise ValueError("incomplete Direct allocation diagnostic")
    sizes = list(map(int, lines[0].split()[1:]))
    if len(sizes) != 3 or min(sizes) <= 0:
        raise ValueError("invalid Direct array element sizes")
    modes = ["fresh"] * 32 + ["reuse", "capacity", "retry", "stale", "retry"]
    expected = [(count, mode) for count in (3, 128) for mode in modes]
    samples = {}
    total = 0
    for line, (count, mode) in zip(lines[1:-1], expected, strict=True):
        label, *fields = line.split()
        # Each snapshot contains cumulative allocations, active requested bytes, cumulative frees.
        values = list(map(int, fields))
        repeats = 32 if mode == "reuse" else 1
        capacities = [count, count, 0 if mode == "capacity" else count]
        requested = sum(cap * size for cap, size in zip(capacities, sizes, strict=True))
        allocations = sum(bool(cap) for cap in capacities)
        end = total + allocations
        if (label != mode or values[:5] != [count, repeats, *capacities] or
                values[5:] != [total, 0, total, end, requested, total, end, 0, end]):
            raise ValueError(f"unexpected Direct allocation sample, wanted {mode} {count} at {total}: {line}")
        total = end
        sample = samples.setdefault(str(count), {})
        if mode not in sample:
            sample[mode] = {"batches": 0, "expansionsPerBatch": repeats, "capacities": capacities,
                            "allocationsPerBatch": allocations, "peakRequestedBytes": requested,
                            "freesPerBatch": allocations, "remainingBytes": values[-2]}
        sample[mode]["batches"] += 1
    return {"scope": "CPU Batch::Expand arrays only. Reuse is a diagnostic control. Scratch measures BatchUse.",
            "layout": dict(zip(("records", "runs", "items"), sizes, strict=True)), "samples": samples}


def _validate_scratch(output: str, layout: dict) -> list[dict]:
    lines = output.splitlines()
    if lines[-2:] != ["reentrant=refused stale=refused offline=refused destructor=ok", "cleanup=ok"]:
        raise ValueError("incomplete Direct scratch diagnostic")
    stride = sum(layout.values())
    # Label, count, rounds, new allocations, frees, expansion bytes, retained capacity.
    cases = [
        ("first", 3, 1, 3, 0, 3 * stride, 3),
        ("steady", 3, 31, 0, 0, 3 * stride, 3),
        ("capacity", 128, 1, 2, 2, 3 * stride + 128 * (stride - layout["items"]), 3),
        ("retry", 3, 1, 0, 0, 3 * stride, 3),
        ("grow", 128, 1, 3, 3, 131 * stride, 128),
        ("steady", 128, 31, 0, 0, 128 * stride, 128),
        ("transient", 129, 1, 3, 3, 257 * stride, 128),
        ("retry", 128, 1, 0, 0, 128 * stride, 128),
        ("shrink", 3, 1, 0, 0, 128 * stride, 128),
    ]
    report = []
    before = [0, 0, 0]
    for line, case in zip(lines[:-2], cases, strict=True):
        name, count, rounds, allocations, frees, peak, retained = case
        label, *fields = line.split()
        values = list(map(int, fields))
        expanded = [before[0] + allocations, peak, before[2]]
        after = [expanded[0], retained * stride, before[2] + frees]
        if label != name or values != [count, rounds, retained, *before, *expanded, *after]:
            raise ValueError(f"unexpected Direct scratch sample, wanted {name} {count}: {line}")
        report.append({"mode": name, "count": count, "rounds": rounds, "allocations": allocations,
                       "frees": frees, "peakRequestedBytes": peak, "retainedBytes": after[1]})
        before = after
        if name == "capacity":
            # The offline Draw between capacity and retry must drop its three candidate arrays.
            before = [after[0] + 3, after[1], after[2] + 3]
    return report


def measure(run, prefixes: list[Path], pins: dict) -> dict:
    gfx = run.gfx
    project = run.work / "alloc"
    project.mkdir()
    (project / "CMakeLists.txt").write_text(PROJECT, encoding="utf-8")
    build = project / "build"
    source = run.work / "source"
    app = run.work / "app"
    run("alloc-configure", "cmake", "-S", project, "-B", build, *gfx.lifetime.OPTIONS,
        *gfx.lifetime.search_paths(*prefixes), f"-DCMAKE_PROJECT_INCLUDE={(run.work / 'records.cmake').as_posix()}")
    units, _ = gfx.compile_checked(run, "alloc", build, app, source, *(p / "include" for p in prefixes))
    direct = source / "engine/library/direct/direct.cpp"
    gfx.require(direct in units[app / "alloc.cpp"], "diagnostic did not compile the staged Direct implementation")
    exe = build / "alloc.exe"
    output = run("alloc-measure", exe, "content", pins["compatibility"], pins["delivery"])
    report = _validate(output)
    scratch = run("alloc-scratch", exe, "content", pins["compatibility"], pins["delivery"], "--scratch")
    report["scratch"] = _validate_scratch(scratch, report["layout"])
    report["scratchLog"] = gfx.digest(run.work / "logs/alloc-scratch.log")
    report.update(exe=gfx.digest(exe), direct=gfx.digest(direct), project=gfx.digest(project / "CMakeLists.txt"),
                  log=gfx.digest(run.work / "logs/alloc-measure.log"))
    return report
