"""PLKIT-03. Build out of tree from an installed SDK. Only --gpu starts applications."""
import argparse
from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SPEC = importlib.util.spec_from_file_location("native_link_audit", ROOT / "tests/refactor/native/link_audit.py")
link_audit = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(link_audit)


APP = "nova_first_frame"
COMPONENTS = ("runtime", "resources", "direct")
HEADERS = {"runtime/include/nova/runtime.hpp", "runtime/include/nova/frame.hpp",
           "resources/include/nova/resources.hpp", "resources/include/nova/resources_change.hpp",
           "direct/include/nova/direct.hpp"}
FORCE = """
set(NovaCoreClr_DIR "${NovaSdkRoot}/kit/sdk/coreclr/lib/cmake/NovaCoreClr")
set(NovaLanguage_DIR "${NovaSdkRoot}/kit/sdk/language/lib/cmake/NovaLanguage")
set(NovaWorld_DIR "${NovaSdkRoot}/kit/sdk/world/lib/cmake/NovaWorld")
find_package(NovaCoreClr 1.0.0 EXACT CONFIG REQUIRED)
find_package(NovaWorld 2.0.0 EXACT CONFIG REQUIRED)
target_sources(nova_first_frame PRIVATE force_components.cpp)
target_link_libraries(nova_first_frame PRIVATE Nova::CoreClr Nova::World)
"""


def require(condition, detail):
    if not condition:
        raise ValueError(detail)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def inventory(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in sorted(root.rglob("*")) if p.is_file()}


def save(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", "utf-8")


def invoke(work, label, *args, offline=False, failure=None):
    args = [str(arg) for arg in args]
    env = {k: v for k, v in os.environ.items()
           if not k.upper().startswith(("DOTNET", "COREHOST", "NUGET", "CMAKE_PREFIX_PATH", "NOVASDK"))}
    cwd = work
    if offline:
        cwd = Path(args[0]).parent
        env = {k: v for k, v in env.items() if k.upper() in ("SYSTEMROOT", "WINDIR", "TEMP", "TMP", "USERPROFILE")}
        env["PATH"] = str(Path(os.environ["SystemRoot"]) / "System32")
    result = subprocess.run(args, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            timeout=60 if offline else 180, check=False)
    try:
        output = result.stdout.decode("utf-8")
    except UnicodeDecodeError:
        output = result.stdout.decode("mbcs", errors="replace")
    log = work / f"{label}.log"
    log.write_text(f"{subprocess.list2cmdline(args)}\ncwd={cwd}\nexit={result.returncode}\n{output}", "utf-8")
    valid = result.returncode == 0 if failure is None else result.returncode != 0 and failure in output
    require(valid, f"unexpected result from {label}, see {log}")
    return output


def check_link(command, mapped, imports, sdk, *, forced=False):
    errors = link_audit.audit(command, mapped, imports)
    for component in COMPONENTS:
        library = sdk / "native-sdk" / component / "lib" / f"nova_{component}.lib"
        require(library.as_posix().casefold() in command.replace("\\", "/").casefold(), str(library))
    for symbol in ("Draw@direct@nova", "ResourceService@resources@nova", "CreateRuntime@nova",
                   "__imp_D3D12CreateDevice", "__imp_CreateDXGIFactory2"):
        require(symbol in mapped, f"missing {symbol} in the link map")
    libraries = {line.strip().lower() for line in imports.splitlines()}
    require({"d3d12.dll", "dxgi.dll"} <= libraries, "missing D3D12 imports")
    if forced:
        for component, symbol in (("coreclr", "Load@coreclr@nova"), ("world", "OpenWorld@world@nova")):
            require(symbol in mapped, f"no real {component} implementation in the negative control")
            for source in ("command", "map"):
                require(any(e.startswith(source + ":") and component in e.lower() for e in errors),
                        f"missed {component} in {source}")
    else:
        require(not errors, errors)
        archives = {name.lower() for name in re.findall(r"\b(nova_\w+):[^\s]+\.obj\b", mapped, re.I)}
        require(archives == {"nova_" + c for c in COMPONENTS}, f"unexpected linked archives {archives}")
    return errors


def check_headers(build, sdk, src):
    record = build / f"CMakeFiles/{APP}.dir/main.cpp.obj.json"
    data = json.loads(record.read_bytes())["Data"]
    require(Path(data["Source"]) == src / "main.cpp", "unexpected application source")
    includes = {Path(name).resolve() for name in data["Includes"]}
    public = {sdk / "native-sdk" / name for name in HEADERS}
    actual = {p for p in includes if p.is_relative_to(sdk) or p.parent.name == "nova"}
    require(public == actual, f"unexpected Nova include set {public ^ actual}")
    require({src / "content.hpp", src / "content_source.hpp"} <= includes, "missing embedded content")
    require(not any(p.is_relative_to(ROOT) for p in includes), "checkout header used")
    return sorted(p.relative_to(sdk).as_posix() for p in actual)


def check_standalone_headers(work, sdk, src):
    flags = ["/nologo", "/std:c++20", "/W4", "/WX", "/EHs-c-", "/GR-", "/permissive-", "/utf-8",
             "/Zs", "/D_HAS_EXCEPTIONS=0", f"/I{src}"]
    flags.extend(f"/I{sdk / 'native-sdk' / component / 'include'}" for component in COMPONENTS)
    headers = [p.split("/include/")[1] for p in sorted(HEADERS)] + ["content.hpp", "content_source.hpp"]
    for header in headers:
        unit = work / f"{Path(header).name}.cpp"
        unit.write_text(f"#include <{header}>\n", "ascii")
        invoke(work, f"header-{unit.stem}", "cl", *flags, unit)
    return headers


def configure(work, name, sdk, src, *extra, failure=None):
    build = work / f"build-{name}"
    invoke(work, f"{name}-configure", "cmake", "-G", "Ninja", "-S", src, "-B", build,
           "-DCMAKE_BUILD_TYPE=Release", f"-DNovaSdkRoot={sdk.as_posix()}",
           f"-DCMAKE_PROJECT_INCLUDE={(work / 'record.cmake').as_posix()}", *extra, failure=failure)
    return build


def build_app(work, name, sdk, src, *, forced=False):
    build = configure(work, name, sdk, src)
    invoke(work, f"{name}-build", "cmake", "--build", build, "--verbose", "--parallel", "2")
    commands = invoke(work, f"{name}-commands", "ninja", "-C", build, "-t", "commands", APP)
    require(ROOT.as_posix().casefold() + "/" not in commands.replace("\\", "/").casefold(), "checkout in build")
    exe = build / f"{APP}.exe"
    link_map = build / f"{APP}.map"
    imports = invoke(work, f"{name}-imports", "dumpbin", "/imports", exe)
    mapped = link_map.read_text("utf-8", errors="replace")
    errors = check_link(commands.strip().splitlines()[-1], mapped, imports, sdk, forced=forced)
    headers = check_headers(build, sdk, src) if not forced else []
    report = {"bytes": exe.stat().st_size, "exe": digest(exe), "map": digest(link_map), "errors": errors,
              "headers": headers, "gpu": None}
    if not forced:
        offline = work / f"offline-{name}"
        offline.mkdir()
        shutil.copyfile(exe, offline / exe.name)
    return report


def verify_pixels(pixels):
    # Compute the full image independently of the application and cooked data.
    rows = ("20385cff 50d8c8ff ffb050ff 20385cff",
            "50d8c8ff fff0c8ff fff0c8ff 50d8c8ff",
            "20385cff ff7850ff 50d8c8ff 20385cff")
    expected = bytearray(b"\0\0\0\xff" * (64 * 48))
    for j, row in enumerate(rows):
        line = b"".join(bytes.fromhex(color) * 10 for color in row.split())
        for y in range(9 + 10 * j, 19 + 10 * j):
            start = (64 * y + 12) * 4
            expected[start:start + len(line)] = line
    require(len(pixels) == len(expected), f"unexpected capture size {len(pixels)}")
    if pixels != expected:
        at = next(i for i, pair in enumerate(zip(pixels, expected)) if pair[0] != pair[1])
        raise ValueError(f"first difference at x={at // 4 % 64}, y={at // 256}, channel={at % 4}")


def exercise(work, name, report):
    directory = work / f"offline-{name}"
    exe = directory / f"{APP}.exe"
    require(inventory(directory) == {exe.name: report["exe"]}, f"changed standalone application {name}")
    capture = directory / "首帧.rgba"
    text = invoke(work, f"{name}-draw", exe, capture.name, offline=True)
    match = re.fullmatch(r"frame=1 adapter=([0-9a-f]{4}:[0-9a-f]{4}) completion=([1-9]\d*) records=1 draws=1 "
                         r"width=64 height=48 present=ok readback=ok cleanup=ok", text.strip())
    require(match and not match[1].startswith(("0000:", "1414:")), f"missing hardware receipt for {name}")
    verify_pixels(capture.read_bytes())
    report["gpu"] = {"adapter": match[1], "completion": int(match[2]), "pixels": digest(capture)}


def run(sdk, work, gpu):
    work.mkdir(parents=True)
    (work / "record.cmake").write_text(
        'string(APPEND CMAKE_CXX_COMPILE_OBJECT " /sourceDependencies <OBJECT>.json")\n', "ascii")
    src = work / "独立 工程"
    shutil.copytree(sdk / "native", src)
    initial = inventory(sdk / "native-sdk")
    require({p for p in initial if p.endswith(".lib")} == {f"{c}/lib/nova_{c}.lib" for c in COMPONENTS},
            "expected exactly three native libraries")
    require({p for p in initial if p.endswith((".hpp", ".h"))} == HEADERS,
            "unexpected native public headers")
    require(initial["runtime/lib/nova_runtime.lib"] == digest(sdk / "kit/sdk/runtime/lib/nova_runtime.lib"),
            "the native and managed installations must use the same runtime")
    report = {"sdk": digest(sdk / "sdk.json") if (sdk / "sdk.json").exists() else None,
              "native": initial, "source": inventory(src)}
    save(work / "inputs.json", report)
    report["full"] = build_app(work, "full", sdk, src)
    if gpu:
        exercise(work, "full", report["full"])

    # Reinstall just the public native components. No kit, Python tools,
    # managed bridge, scene package, or test library comes with this prefix.
    lean = work / "纯原生 安装"
    shutil.copytree(sdk / "native-sdk", lean / "native-sdk")
    report["standalone"] = check_standalone_headers(work, lean, src)
    report["lean"] = build_app(work, "lean", lean, src)
    if gpu:
        exercise(work, "lean", report["lean"])

    damaged = work / "incomplete"
    shutil.copytree(lean, damaged, ignore=shutil.ignore_patterns("NovaRuntimeConfig.cmake"))
    fallback = sdk / "native-sdk/runtime"
    configure(work, "missing", damaged, src, f"-DCMAKE_PREFIX_PATH={fallback.as_posix()}",
              failure="Missing NovaRuntime")
    report["missing"] = "Missing NovaRuntime"

    extra = work / "extra"
    shutil.copytree(src, extra)
    shutil.copyfile(HERE / "force_components.cpp", extra / "force_components.cpp")
    with (extra / "CMakeLists.txt").open("a", encoding="utf-8") as handle:
        handle.write(FORCE)
    report["forced"] = build_app(work, "forced", sdk, extra, forced=True)
    save(work / "forced.json", report["forced"])

    restored = work / "重装 SDK"
    shutil.copytree(sdk / "native-sdk", restored / "native-sdk")
    fresh = work / "restored-project"
    shutil.copytree(sdk / "native", fresh)
    report["restored"] = build_app(work, "restored", restored, fresh)
    if gpu:
        exercise(work, "restored", report["restored"])
    for root in (sdk, lean, restored):
        require(inventory(root / "native-sdk") == initial, f"modified native SDK in {root}")
    for root in (sdk / "native", src, fresh):
        require(inventory(root) == report["source"], f"modified project in {root}")
    save(work / "summary.json", report)
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--gpu", action="store_true", help="Run three hidden D3D12 frames on a reserved GPU")
    args = parser.parse_args()
    sdk = args.sdk.resolve(strict=True)
    work = args.out.resolve()
    if sdk.is_relative_to(ROOT) or work.is_relative_to(ROOT) or work.is_relative_to(sdk) or work.exists():
        parser.error("Use an installed SDK and a fresh output directory outside the SDK and checkout")
    report = run(sdk, work, args.gpu)
    print(json.dumps({"report": str(work / "summary.json"), "sdk": report["sdk"],
                      "rejected": report["forced"]["errors"], "gpu": report["restored"]["gpu"]}))
