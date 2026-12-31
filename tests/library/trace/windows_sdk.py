"""Build and relocate Windows x64 Graphics + Trace, never execute applications.

Use --sdk <CPU root> --out <new absolute directory> to build the three
profiles. Add --apps to link consumers, or use --from-sdk <previous out>/sdk
--apps --out <new absolute directory> to link against just the installations.
"""
import argparse
import importlib.util
from pathlib import Path
import shutil
import sys


HERE = Path(__file__).resolve().parent
DRIVER = HERE.parent / "resources/graphics/build_windows.py"
SPEC = importlib.util.spec_from_file_location("graphics_windows", DRIVER)
gfx = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(gfx)
ROOT, require = gfx.ROOT, gfx.require
read, write, digest, inventory = gfx.read, gfx.write, gfx.digest, gfx.inventory
BRIDGE = Path("engine/bridges/trace")
SESSION = BRIDGE.parent / "dev_session"
TAGS = ("dev", "fault", "ship")
APP = "nova_trace_app"


class BuildRun(gfx.embed.Run):
    def __init__(self, work, jobs, *, vs_root=None):
        super().__init__(work, vs_root=vs_root)
        self.jobs = jobs

    def __call__(self, label, *command, **opts):
        # Override the job count supplied by the shared Graphics driver
        # before it records the command in commands.jsonl.
        if command[:2] == ("cmake", "--build"):
            command = list(command)
            command[command.index("--parallel") + 1] = str(self.jobs)
        return super().__call__(label, *command, **opts)


def flags(tag):
    return ["-DNOVA_SHIPPING=" + ("ON" if tag == "ship" else "OFF"),
            "-DNOVA_GRAPHICS_TESTS=" + ("ON" if tag == "fault" else "OFF"),
            "-DNOVA_GRAPHICS_TRACE=" + ("OFF" if tag == "ship" else "ON")]


def arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--sdk", type=Path)
    mode.add_argument("--from-sdk", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--apps", action="store_true")
    parser.add_argument("--dxc", type=Path)
    parser.add_argument("--vs-root", type=Path)
    parser.add_argument("--jobs", type=int, choices=range(1, 7), default=1,
                        help="parallel compile jobs per profile (default: 1)")
    args = parser.parse_args()
    if args.from_sdk and (not args.apps or args.dxc):
        parser.error("--from-sdk requires --apps and cannot use --dxc")
    origin = (args.sdk or args.from_sdk).resolve()
    if not origin.is_dir() or not (origin.parent / "sdk.json").is_file():
        parser.error("expected an installed SDK directory with a sibling sdk.json")
    work = args.out.resolve()
    if not args.out.is_absolute() or work.exists() or any(work.is_relative_to(root) for root in (ROOT, origin)):
        parser.error("--out must be a new absolute directory outside the checkout and input SDK")
    return args, origin, work


def check_package(prefix, name, tag):
    dev = tag != "ship"
    shipping, tests, enabled = (flag.split("=")[1] for flag in flags(tag))
    if name == "Graphics":
        headers = {"graphics.hpp"}
        if dev:
            headers.add("graphics_trace.hpp")
        if tag == "fault":
            headers.add("graphics_test.hpp")
        settings = {"TRACE": enabled, "BACKEND": "d3d12"}
    else:
        headers = {"trace.hpp", "trace_session.hpp"}
        settings = {}
    settings.update(SHIPPING=shipping, TESTS=tests)
    config = f"lib/cmake/Nova{name}/Nova{name}"
    expected = {f"lib/nova_{name.lower()}.lib", *("include/nova/" + header for header in headers),
                *(config + suffix + ".cmake" for suffix in ("Config", "ConfigVersion", "Targets", "Targets-release"))}
    files = inventory(prefix)
    require(files.keys() == expected, f"{name}/{tag}: unexpected files {files.keys() ^ expected}")
    text = (prefix / (config + "Config.cmake")).read_text(encoding="utf-8").replace('"', "")
    for key, value in settings.items():
        require(f"set(Nova{name}_{key} {value})" in text, f"{name}/{tag}: wrong {key}")
    return files


def check_packages(sdk):
    for name, tags in (("Graphics", TAGS), ("Trace", ("dev", "fault"))):
        folder = sdk / name.lower()
        require(folder.is_dir() and {p.name for p in folder.iterdir()} == set(tags),
                f"missing or unexpected {name} variants")
        for tag in tags:
            check_package(folder / tag, name, tag)
    require({p.name for p in sdk.iterdir()} == {*gfx.PARTS, "dev", "ship", "modules", "graphics", "trace"},
            "unexpected SDK components")


def check_graphics(tag, commands):
    for item in commands:
        command = item["command"]
        require("NOVA_BACKEND_D3D12=1" in command and "NOVA_RHI_ENABLE_TEST_HOOKS=0" in command and
                f"NOVA_SHIPPING={int(tag == 'ship')}" in command and
                ("NOVA_GRAPHICS_TRACE=1" in command) == (tag != "ship") and
                ("NOVA_GRAPHICS_TESTS=1" in command) == (tag == "fault") and
                ("NOVA_D3D12_LOCAL_RECOVERY_TEST=1" in command) == (tag == "fault"),
                f"{tag}: wrong Graphics variant for {item['file']}")


def install(run, origin, inputs, dxc):
    work = run.work
    source, staging = work / "source", work / "upstream"
    inputs["sdk"] = gfx.copy_sdk(origin, staging)
    _, graphics_units = gfx.stage_provider(source)
    trace_files = {BRIDGE / (name + ".cpp") for name in ("copy", "history", "region")}
    trace_files.update(SESSION / (name + ".cpp") for name in ("inputs", "controller", "request", "response", "channel"))
    extra = {BRIDGE / name for name in ("CMakeLists.txt", "NovaTraceConfig.cmake.in", "src.hpp",
                                        "public/nova/trace.hpp", "public/nova/trace_session.hpp")}
    extra.update((SESSION / "trace_internal.hpp", gfx.LIBRARY / "public/nova/graphics_trace.hpp"))
    inputs["provider"] = gfx.snapshot(source, extra | trace_files)
    require(read(origin.parent / "inputs.json")["provider"][gfx.PORT.as_posix()]
            == inputs["provider"][gfx.PORT.as_posix()], "different Resources texture port")
    write(work / "inputs.json", inputs)
    result = {}
    for tag in TAGS:
        for name in (("Graphics",) if tag == "ship" else ("Graphics", "Trace")):
            label = name.lower() + "-" + tag
            build, prefix = work / label, staging / name.lower() / tag
            options = flags(tag)
            if name == "Graphics":
                project, expected = source / gfx.LIBRARY, graphics_units
                roots = [staging / part for part in gfx.PARTS]
                private = [project, source / gfx.PORT, source / gfx.RHI, source / gfx.FOUNDATION]
                options += [f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}", f"-DNOVA_DXC={dxc.as_posix()}"]
                if tag == "ship":
                    gfx.configure(run, "reject-shipping-trace", project, build, roots, "-DNOVA_SHIPPING=ON",
                                  "-DNOVA_GRAPHICS_TESTS=OFF", "-DNOVA_GRAPHICS_TRACE=ON",
                                  error="Graphics trace is unavailable in shipping builds")
            else:
                project, expected = source / BRIDGE, {source / path for path in trace_files}
                roots = gfx.packages(staging, tag)
                private = [project, source / SESSION]
                if tag == "dev":
                    gfx.configure(run, "reject-trace-without-observer", project, build, roots, *flags("ship"),
                                  error="NovaTrace requires explicit development graphics")
            gfx.configure(run, label + "-configure", project, build, roots, *options)
            units, commands = gfx.compile_checked(run, label, build, *private, *(p / "include" for p in roots))
            require(units.keys() == expected, f"{label}: unexpected sources: {units.keys() ^ expected}")
            used = set().union(*units.values())
            if name == "Trace":
                require(roots[0] / "include/nova/graphics_trace.hpp" in used, f"{label}: missing Graphics trace header")
                require(all("NOVA_SHIPPING=0" in c["command"] and "NOVA_GRAPHICS_TRACE=1" in c["command"]
                            and ("NOVA_GRAPHICS_TESTS=1" in c["command"]) == (tag == "fault") for c in commands),
                        f"{label}: wrong bridge profile")
            else:
                check_graphics(tag, commands)
            original = work / ("install-" + label)
            run(label + "-install", "cmake", "--install", build, "--prefix", original)
            prefix.parent.mkdir(exist_ok=True)
            original.rename(prefix)
            files = check_package(prefix, name, tag)
            archive = f"nova_{name.lower()}.lib"
            require(files["lib/" + archive] == digest(build / archive), f"{label}: installed archive changed")
            for path, value in files.items():
                if path.startswith("include/"):
                    require(value == digest(project / "public/nova" / Path(path).name), f"{label}: stale {path}")
            result[label] = {"files": files, "units": len(units)}
            if name == "Graphics":
                shader = build / "generated/quad_shaders.hpp"
                require(shader in used and source / gfx.PORT in used, f"{label}: missing shader or texture port")
                result[label]["shader"] = digest(shader)
            build.rename(work / ("retired-" + label))
    require(len({result["graphics-" + tag]["shader"] for tag in TAGS}) == 1, "shader changed across profiles")
    require(inventory(source) == inputs["provider"], "staged provider changed")
    source.rename(work / "retired-source")
    staging.rename(work / "sdk")
    expected = dict(inputs["sdk"])
    for label, record in result.items():
        expected.update({label.replace("-", "/") + "/" + path: value for path, value in record["files"].items()})
    require(inventory(work / "sdk") == expected, "relocation changed SDK contents")
    return result


def applications(run):
    work, sdk = run.work, run.work / "sdk"
    project = work / "app"
    app = HERE.relative_to(ROOT)
    files = {app / name for name in ("CMakeLists.txt", "app.hpp", "app.cpp", "frame.cpp",
                                      "scene.cpp", "hud.cpp", "native.cpp")}
    files.update(app.parent / "resources/project" / name for name in ("io.cpp", "io.hpp"))
    inputs = gfx.snapshot(project, files)
    write(work / "application.json", inputs)
    results = {}
    for tag in TAGS:
        label, build = "suite-" + tag, work / ("build-" + tag)
        dev = tag != "ship"
        graphics, trace = gfx.packages(sdk, tag), sdk / "trace" / tag
        roots = [trace, *graphics] if dev else graphics
        gfx.configure(run, label + "-configure", project / app, build, roots, *flags(tag))
        units, commands = gfx.compile_checked(run, label, build, project, *(p / "include" for p in roots))
        for item in commands:
            require(("NOVA_GRAPHICS_TRACE=1" in item["command"]) == dev and
                    ("NOVA_GRAPHICS_TESTS=1" in item["command"]) == (tag == "fault"),
                    f"{tag}: unexpected application flags for {item['file']}")
        used = set().union(*units.values())
        require(graphics[0] / gfx.HEADER in used, f"{tag}: missing installed Graphics")
        require((trace / "include/nova/trace_session.hpp" in used) == dev, f"{tag}: wrong session dependency")
        results[tag] = gfx.verify_links(run, label, build, graphics, APP, tag)
        cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
        mapped = (build / (APP + ".map")).read_text(encoding="utf-8", errors="replace")
        require(("nova_trace:" in mapped) == dev, f"{tag}: wrong Trace linkage")
        if dev:
            require(f"NovaTrace_DIR:PATH={trace.as_posix()}/lib/cmake/NovaTrace" in cache.splitlines(),
                    f"{tag}: imported another Trace install")
        else:
            require("NovaTrace_DIR:" not in cache, "shipping imported Trace")
    require(inventory(project) == inputs and all(digest(ROOT / p) == v for p, v in inputs.items()),
            "application inputs changed")
    return results


def main():
    args, origin, work = arguments()
    if args.from_sdk:
        check_packages(origin)
    work.mkdir(parents=True)
    run = BuildRun(work, args.jobs, vs_root=args.vs_root)
    records = work / "records.cmake"
    records.write_text('string(APPEND CMAKE_CXX_COMPILE_OBJECT " /sourceDependencies <OBJECT>.json")\n',
                       encoding="utf-8")
    scripts = [Path(__file__).resolve(), DRIVER, gfx.HELPER, Path(gfx.lifetime.__file__), Path(gfx.embed.__file__)]
    inputs = {"jobs": args.jobs, "scripts": {p.relative_to(ROOT).as_posix(): digest(p) for p in scripts},
              "records": digest(records)}
    result = {"mode": "D3D12", "executed": False, "jobs": args.jobs, "toolchain": digest(work / "toolchain.json")}
    sdk = work / "sdk"
    if args.sdk:
        found = args.dxc or shutil.which("dxc.exe", path=run.env["PATH"])
        require(found, "pass --dxc with a Windows SDK x64 compiler")
        dxc = Path(found).resolve(strict=True)
        inputs["dxc"] = {"path": str(dxc), "sha256": digest(dxc)}
        run("dxc", dxc, "--version")
        result["provider"] = install(run, origin, inputs, dxc)
        require(digest(dxc) == inputs["dxc"]["sha256"], "DXC changed during build")
    else:
        inputs["sdk"] = read(origin.parent / "sdk.json")
        require(inputs["sdk"] == inventory(origin), "SDK differs from sdk.json")
        shutil.copytree(origin, sdk)
        require(inventory(sdk) == inputs["sdk"], "copy differs from SDK")
        write(work / "inputs.json", inputs)
    check_packages(sdk)
    installed = inventory(sdk)
    write(work / "sdk.json", installed)
    if args.apps:
        result["apps"] = applications(run)
        result["application"] = digest(work / "application.json")
    require(inventory(sdk) == installed and inventory(origin) == inputs["sdk"], "SDK changed during verification")
    for group in ("provider", "scripts"):
        for path, value in inputs.get(group, {}).items():
            require(digest(ROOT / path) == value, f"changed input: {path}")
    result.update(inputs=digest(work / "inputs.json"), sdk=digest(work / "sdk.json"),
                  commands=digest(work / "commands.jsonl"), logs=inventory(work / "logs"))
    write(work / "summary.json", result)
    print("Windows trace profiles built without execution", work / "summary.json")


if __name__ == "__main__":
    main()
