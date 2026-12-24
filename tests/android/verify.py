"""Verify Nova's Android shell, packaged ELF files and optional connected-device launch."""
import argparse
import json
from pathlib import Path
import platform
import re
import os
import shutil
import subprocess
import sys
import time
import zipfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "shells/android"))
from build_apk import (AAPT, ABIS, ACTIVITY, ASSET_TAG, Build, D8, HOST, JAVA, JDK, LIB, LLVM, NDK,
                       ROOT, SDK, SIGNER, SOURCE, TOOLS, digest, isolated_application_id)

EM = HOST / "emsdk/install/emscripten"
if not (EM / "em++.py").is_file():
    EM = HOST / "emsdk/upstream/emscripten"
EMXX = [sys.executable, "-B", EM / "em++.py"]
FORBIDDEN = (r"(?:vector|array|deque|(?:forward_)?list|(?:unordered_)?(?:multi)?(?:map|set)|"
             r"(?:priority_)?queue|stack|span|basic_string(?:_view)?|string(?:_view)?|tuple|pair|"
             r"unique_ptr|shared_ptr|weak_ptr|function|optional|variant|bitset|allocator|any|expected)")
STL = re.compile(r"\bstd::(?:__\w+::)*" + FORBIDDEN + r"\b")
ADB = SDK / "platform-tools/adb.exe"
HOLD_SWIPE_DURATION_MS = 8000
HOLD_DOWN_WAIT_TIMEOUT_S = 10.0
HOLD_COMMUNICATE_TIMEOUT_S = 20.0


def check(condition, error):
    if not condition:
        raise ValueError(error)


def validate_output_dir(output):
    out = Path(output).resolve()
    repo_root = ROOT.parent if (ROOT.parent / ".git").exists() else ROOT
    check(not out.is_relative_to(repo_root) and not repo_root.is_relative_to(out),
          "Select a fresh directory outside the source tree")
    return out


def sources():
    files = {}
    for folder in (SOURCE, HERE):
        for path in sorted(folder.rglob("*")):
            if not path.is_file() or path.suffix not in {".hpp", ".cpp", ".h", ".cc", ".cxx", ".inl"}:
                continue
            text = path.read_text(encoding="utf-8")
            check(not re.search(
                r"#\s*include\s*[<\"](?:" + FORBIDDEN +
                r"|algorithm|iterator|memory|ranges|functional|iostream|utility)[>\"]|"
                r"\busing\s+namespace\s+std\b|"
                r"\bstd\s*::\s*(?!(?:move|atomic(?:_flag|_ref)?|memory_order(?:_\w+)?|"
                r"thread|this_thread|mutex|unique_lock|lock_guard|condition_variable)\b)\w", text),
                  f"unexpected STL use in {path}")
            files[path.relative_to(ROOT).as_posix()] = digest(path)
    check(len(files) >= 6, "missing shell sources")
    return files


def probe_archives(folder):
    # RFC-0019 keeps Scene extraction in Runtime2D. This drawing probe consumes neither.
    archives = sorted(folder.rglob("libnova_*.a"))
    required_archives = {f"libnova_{module}.a" for module in (
        "android_core", "camera_2d", "foundation", "jobs", "kernel",
        "platform_core", "render_core", "renderer_2d", "rhi", "rhi_gles3",
    )}
    archive_names = {p.name for p in archives}
    check(archive_names == required_archives and len(archives) == len(required_archives),
          f"unexpected archive set for {folder.name}: {sorted(archive_names ^ required_archives)}")
    return archives


def audit_code(b, folder):
    name = folder.name
    archives = probe_archives(folder)
    nm = EM.parent / "bin/llvm-nm.exe" if name == "host" else LLVM / "llvm-nm.exe"
    symbols = b.run(name + "-archives", nm, "-C", *archives)
    for marker in (
        "AndroidShell::Frame",
        "nova::render::Graphics2D::DrawRect",
        "nova::rhi::gles3::Gles3Device::",
    ):
        check(marker in symbols, f"missing engine symbol {marker} in {name}")
    check(not STL.search(symbols), [line for line in symbols.splitlines() if STL.search(line)][:5])
    commands = json.loads((folder / "compile_commands.json").read_text())
    cmd = next(c["command"] for c in commands if Path(c["file"]).name == "android_shell.cpp")
    includes = [i.strip('"') for i in re.findall(r'(-I(?:"[^"]+"|\S+))', cmd)]
    compiler = EMXX if name == "host" else [
        LLVM / "clang++.exe", "--target=" + ("aarch64" if name == "arm64-v8a" else "armv7a") + "-linux-android29",
        f"--sysroot={LLVM.parent / 'sysroot'}"]
    headers = sorted(SOURCE.glob("*.hpp"))
    check(len(headers) >= 2, "missing public headers")
    for header in headers:
        tu = folder / (header.stem + "_standalone.cpp")
        tu.write_text(f'#include "{header.name}"\n', encoding="utf-8")
        trace = b.run(name + "-" + header.stem, *compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror",
                      "-fno-exceptions", "-fno-rtti", "-H", "-fsyntax-only", *includes, tu)
        check(not re.search(
            r"[/\\](?:jni\.h\b|EGL[/\\][^/\\]+\.h\b|GLES[23][/\\][^/\\]+\.h\b|"
            r"aaudio[/\\]AAudio\w*\.h\b|"
            r"android[/\\](?:native_window|asset_manager|log|native_activity)\.h\b|"
            r"sys[/\\]socket\.h\b|netinet[/\\]in\.h\b|arpa[/\\]inet\.h\b|"
            r"(?:winsock2|ws2tcpip|windows)\.h\b)", trace, re.I),
              f"Platform/OS private headers escaped into {header}")
    return dict(archives=[p.relative_to(folder).as_posix() for p in archives],
                stl_hits=0, headers=[p.name for p in headers])


def replay(log, late=False):
    rows = [line.split() for line in log.splitlines() if line.startswith("T ")]
    # A direct, closed-form reference independent of the frame accumulator and input masks.
    expected = []
    for run in (1, 2):
        for tick in range(1, 71):
            first = min(1 if late else 2, max(0, tick - (10 if late else 9)))
            after_resume = max(0, tick - 60)
            x = 160 + 8 * (first + (after_resume if run == 1 else 0))
            y = 96 + (8 * after_resume if run == 2 else 0)
            expected.append(["T", *map(str, (run, tick, x, y, first + after_resume, tick))])
    check(rows == expected, f"unexpected probe replay: {len(rows)} ticks, late={late}")
    return rows


def host(b):
    cache = b.out / "em-cache"
    seed = Path(b.env.get("NOVA_EM_CACHE_SEED") or EM / "cache")
    if seed.is_dir():
        shutil.copytree(seed, cache, ignore=shutil.ignore_patterns("build", "*.lock"))
    b.env.update(EM_CONFIG=b.env.get("EM_CONFIG") or str(HOST / "emsdk/.emscripten"), EM_CACHE=str(cache), EMCC_CORES="2",
                 PATH=os.pathsep.join([str(EM), str(EM.parent / "bin"), b.env["PATH"]]))
    cmake_file = EM / "cmake/Modules/Platform/Emscripten.cmake"
    folder = b.compile("host", HERE, [f"-DCMAKE_TOOLCHAIN_FILE={cmake_file.as_posix()}"],
                       "nova_android_shell_host_tests")
    exe = folder / "nova_android_shell_tests.js"
    wasm = exe.with_suffix(".wasm")
    check(wasm.read_bytes()[:8] == b"\0asm\1\0\0\0", "invalid wasm header")
    output = b.run("lifecycle", "node", exe)
    footer = output.strip().splitlines()[-1]
    check(re.fullmatch(r"ANDROID_HOST PASS checks=\d+ ticks=140 leaks=0", footer), footer)
    actual = replay(output)
    check(actual == replay(b.run("uniform", "node", exe)), "cold replay divergence")
    late = replay(b.run("late", "node", exe, "late"), late=True)
    diff = next((a[1:3] for a, c in zip(actual, late) if a != c), None)
    check(diff == ["1", "10"], f"late-input control diverged at {diff}")
    print(footer, flush=True)
    return dict(result=footer, target="wasm32-node", replay_equal=140, late_first_difference=diff,
                binary=digest(wasm), audit=audit_code(b, folder))


class WrongAbi(ValueError):
    pass


def audit_abi(b, apk, label):
    info = {}
    with zipfile.ZipFile(apk) as archive:
        names = archive.namelist()
        check(len(names) == len(set(names)), "duplicate APK files")
        check({n for n in names if n.startswith("lib/")} == {f"lib/{abi}/{LIB}" for abi in ABIS},
              "unexpected APK library set")
        for abi, expected in ABIS.items():
            file = b.out / label / abi / LIB
            file.parent.mkdir(parents=True)
            member = archive.getinfo(f"lib/{abi}/{LIB}")
            check(member.compress_type == zipfile.ZIP_STORED, "compressed native payload")
            file.write_bytes(archive.read(member))
            elf = b.run(f"{label}-{abi}", LLVM / "llvm-readelf.exe", "-h", "-d", file)
            fields = dict(re.findall(r"^\s*(Class|Machine|Type):\s+(\S+)", elf, re.M))
            actual = (fields.get("Class"), fields.get("Machine"))
            if actual != expected:
                raise WrongAbi(f"{abi} requires {expected}, found {actual}")
            needed = sorted(re.findall(r"\(NEEDED\).*?\[(.*?)\]", elf))
            required = {"libandroid.so", "liblog.so", "libEGL.so", "libGLESv3.so", "libc.so"}
            check("libc++_shared.so" not in needed and not any("stdc++" in n for n in needed),
                  f"forbidden C++ runtime in DT_NEEDED: {needed}")
            check(fields.get("Type") == "DYN" and required <= set(needed) <= required | {"libm.so", "libdl.so"},
                  f"invalid ELF dependencies {fields} {needed}")
            check(digest(file) == digest(b.out / "lib" / abi / LIB), "changed APK library")
            info[abi] = dict(**fields, needed=needed, **digest(file))
    return info


def audit_badging(badging, application_id):
    badging = badging.replace("uses-gl-es: ", "uses-gl-es:")
    check(re.findall(r"^package: name='([^']+)'", badging, re.M) == [application_id],
          "unexpected APK application ID")
    for marker in ("minSdkVersion:'29'", "targetSdkVersion:'35'",
                   f"launchable-activity: name='{ACTIVITY}'", "uses-gl-es:'0x30000'"):
        check(marker in badging, f"missing {marker}")
    check("android.permission.INTERNET" not in badging, "offline APK requested Internet permission")


def audit_apk(b):
    original = digest(b.apk)
    audit_badging(b.run("badging", AAPT, "dump", "badging", b.apk), b.application_id)
    info = audit_abi(b, b.apk, "extracted")
    declarations = set(re.findall(r"native \w+(?:\[\])? (native\w+)\(", JAVA.read_text()))
    expected = {"nativeAssets", "nativeCreate", "nativeStart", "nativeResume", "nativePause", "nativeStop",
                "nativeDestroy", "nativeTrim", "nativeFocus", "nativeSurface", "nativeFrame", "nativeTouch",
                "nativeKey", "nativeDiagnostics"}
    check(declarations == expected, f"unexpected JNI contract: {declarations ^ expected}")
    required_bindings = {
        "egl": [
            "eglGetDisplay",
            "eglInitialize",
            "eglChooseConfig",
            "eglCreateWindowSurface",
            "eglCreatePbufferSurface",
            "eglCreateContext",
            "eglMakeCurrent",
            "eglSwapBuffers",
        ],
        "gles3": [
            "glCreateShader",
            "glCreateProgram",
            "glDrawArrays",
            "glGenVertexArrays",
            "glGetIntegerv",
        ],
    }
    for abi in ABIS:
        extracted_so = b.out / "extracted" / abi / LIB
        unstripped_so = b.out / abi / LIB
        names = b.run(f"jni-{abi}", LLVM / "llvm-nm.exe", "-D", "--defined-only", extracted_so)
        check(set(re.findall(r"Java_com_novaengine_android_NovaActivity_(\w+)", names)) == declarations,
              f"{abi} missing JNI exports")
        nm_dyn = b.run(f"nm-dyn-{abi}", LLVM / "llvm-nm.exe", "-D", "-C", extracted_so)
        nm_full = b.run(f"nm-full-{abi}", LLVM / "llvm-nm.exe", "-C", unstripped_so)
        check(not STL.search(nm_dyn), [line for line in nm_dyn.splitlines() if STL.search(line)][:5])
        full_stl = [line for line in nm_full.splitlines() if STL.search(line)]
        nova_stl = [line for line in full_stl if "itanium_demangle" not in line]
        check(not nova_stl, nova_stl[:5])
        for linked_class in (
            "nova::rhi::gles3::Gles3Device::",
            "AndroidShell::Frame",
            "nova::render::Graphics2D::DrawRect",
        ):
            check(linked_class in nm_full, f"{abi} missing linked class {linked_class} in {LIB}")
        undef_syms = set(re.findall(r"^\s*U\s+([^\s@]+)", nm_dyn, re.M))
        check(not any(s.startswith("AAudio") or s in {"socket", "sendto", "recvfrom", "connect"}
                      for s in undef_syms), f"{abi} unexpected external bindings in offline 2D shell")
        matched_bindings = {}
        for group, syms in required_bindings.items():
            missing = [s for s in syms if s not in undef_syms]
            check(not missing, f"{abi} missing {group} bindings: {missing}")
            matched_bindings[group] = syms
        info[abi]["bindings"] = matched_bindings
        info[abi]["stl_hits_dyn_so"] = 0
        info[abi]["stl_hits_nova_so"] = 0
        info[abi]["ndk_libcxxabi_demangle_symbols"] = len(full_stl)
        info[abi]["unstripped"] = digest(unstripped_so)
        info[abi]["audit"] = audit_code(b, b.out / abi)
    wrong = b.out / "wrong-abi.apk"
    assets = {"assets/probe.txt": digest(b.out / "assets/probe.txt")}
    with zipfile.ZipFile(b.apk) as apk, zipfile.ZipFile(wrong, "w") as negative:
        dex = apk.read("classes.dex")
        check(dex.startswith(b"dex\n") and b"Lcom/novaengine/android/NovaActivity;" in dex, "missing Activity")
        check("AndroidManifest.xml" in apk.namelist(), "no manifest")
        check({n for n in apk.namelist() if n.startswith("assets/")} == set(assets),
              "unexpected assets")
        for key in assets:
            check(apk.read(key) == ASSET_TAG, key)
        for member in apk.infolist():
            name = member.filename
            data = apk.read(f"lib/arm64-v8a/{LIB}") if name == f"lib/armeabi-v7a/{LIB}" else apk.read(member)
            negative.writestr(name, data, compress_type=member.compress_type)
    try:
        audit_abi(b, wrong, "negative")
    except WrongAbi as exc:
        reason = str(exc)
        check(reason.startswith("armeabi-v7a requires") and "ELF64" in reason, reason)
    else:
        raise ValueError("ABI verifier accepted AArch64 in armeabi-v7a")
    check(digest(b.apk) == original, "APK changed during audit")
    return dict(**original, application_id=b.application_id, activity=ACTIVITY,
                assets=assets, jni=sorted(declarations), elf=info, rejected=reason,
                signature=(b.out / "logs/signature.txt").read_text(encoding="utf-8", errors="replace").splitlines()[:7])


def parse_kv(line):
    out = {}
    for match in re.finditer(r'([A-Za-z0-9_]+)=(?:"([^"]*)"|(\S+))', line):
        out[match.group(1)] = match.group(2) if match.group(2) is not None else match.group(3)
    return out


def parse_pair(text):
    a, b = text.split(",", 1)
    return int(a), int(b)


def parse_size(text):
    w, h = text.split("x", 1)
    return int(w), int(h)


def parse_viewport(text):
    x, y, w, h = (int(v) for v in text.split(","))
    return dict(x=x, y=y, w=w, h=h)


def parse_meminfo(text):
    def row_nums(name):
        m = re.search(rf"^\s*{re.escape(name)}\s+((?:\d+\s*)+)$", text, re.M)
        return [int(v) for v in m.group(1).split()] if m else None

    def summary_kb(label):
        m = re.search(rf"^\s*{re.escape(label)}:\s*(\d+)", text, re.M)
        return int(m.group(1)) if m else None

    def inline_kb(label):
        m = re.search(rf"\b{re.escape(label)}:\s*(\d+)", text)
        return int(m.group(1)) if m else None

    native_row = row_nums("Native Heap")
    dalvik_row = row_nums("Dalvik Heap")
    egl_row = row_nums("EGL mtrack")
    gl_row = row_nums("GL mtrack")
    total_row = row_nums("TOTAL")
    return {
        "total_pss_kb": inline_kb("TOTAL PSS") if inline_kb("TOTAL PSS") is not None else (total_row[0] if total_row else None),
        "total_rss_kb": inline_kb("TOTAL RSS"),
        "total_swap_pss_kb": inline_kb("TOTAL SWAP PSS"),
        "native_heap_pss_kb": native_row[0] if native_row else summary_kb("Native Heap"),
        "native_heap_alloc_kb": native_row[-2] if native_row and len(native_row) >= 7 else None,
        "native_heap_free_kb": native_row[-1] if native_row and len(native_row) >= 8 else None,
        "dalvik_heap_pss_kb": dalvik_row[0] if dalvik_row else None,
        "java_heap_summary_kb": summary_kb("Java Heap"),
        "gl_mtrack_pss_kb": gl_row[0] if gl_row else None,
        "egl_mtrack_pss_kb": egl_row[0] if egl_row else None,
        "graphics_pss_kb": summary_kb("Graphics"),
        "code_pss_kb": summary_kb("Code"),
        "stack_pss_kb": summary_kb("Stack"),
    }


def design_to_screen(layout, viewport, dx, dy):
    sx = int(round(layout["origin_x"] + viewport["x"] + viewport["w"] * (dx / 320.0)))
    sy = int(round(layout["origin_y"] + viewport["y"] + viewport["h"] * (dy / 192.0)))
    return sx, sy


def read_pid_logcat(b, device, start, pid):
    argv = [str(a) for a in (*device, "logcat", "-d", "-T", start + ".000", "--pid=" + pid, "-s", "NovaShell:I", "*:S")]
    proc = subprocess.run(argv, cwd=b.out, env=b.env, shell=False, capture_output=True)
    if proc.returncode != 0:
        raise RuntimeError(f"logcat failed ({proc.returncode}): {proc.stderr.decode('utf-8', 'replace')}")
    return proc.stdout.decode("utf-8", "replace").splitlines()


def wait_for_log(b, device, start, pid, matcher, description, timeout_s=20.0, interval_s=0.35):
    deadline = time.monotonic() + timeout_s
    last_lines = []
    while time.monotonic() < deadline:
        last_lines = read_pid_logcat(b, device, start, pid)
        matched = matcher(last_lines)
        if matched is not None:
            return last_lines, matched
        time.sleep(interval_s)
    tail = "\n".join(last_lines[-20:])
    raise RuntimeError(f"Timed out waiting for {description}.\nRecent NovaShell logcat:\n{tail}")


def find_markers(lines, tag):
    token = f"NovaShell: {tag}"
    out = []
    for idx, line in enumerate(lines):
        if token in line:
            kv = parse_kv(line.split(token, 1)[1])
            kv["_line"] = line
            kv["_index"] = idx
            out.append(kv)
    return out


def find_active_hold_down(lines, pre_hold_downs, hold_proc=None):
    events = [t for t in find_markers(lines, "touch_event") if t.get("accepted") == "1"]
    downs = [t for t in events if t.get("action") == "down"]
    if len(downs) <= pre_hold_downs:
        if hold_proc is not None and hold_proc.poll() is not None:
            raise RuntimeError(
                f"held touch swipe exited (code={hold_proc.returncode}) before touch down was observed"
            )
        return None
    hold_down = downs[pre_hold_downs]
    if any(t["_index"] > hold_down["_index"] and t.get("action") in ("up", "cancel") for t in events):
        raise RuntimeError(
            f"held touch released before KEYCODE_HOME could be dispatched: {hold_down['_line']}"
        )
    if hold_proc is not None and hold_proc.poll() is not None:
        raise RuntimeError(
            f"held touch swipe exited early (code={hold_proc.returncode}) before KEYCODE_HOME"
        )
    return hold_down


def extract_surface_ready(lines, predicate):
    layouts = find_markers(lines, "surface_layout")
    for ready in find_markers(lines, "gles3_ready"):
        size_m = re.search(r"\b(\d+)x(\d+)\b", ready["_line"].split("gles3_ready", 1)[1])
        if not size_m or "gen" not in ready or "viewport" not in ready:
            continue
        gen = int(ready["gen"])
        w, h = int(size_m.group(1)), int(size_m.group(2))
        viewport = parse_viewport(ready["viewport"])
        layout_match = next((l for l in layouts if l["_index"] > ready["_index"] and "origin" in l), None)
        frames = [f for f in find_markers(lines, "frame_presented") if int(f.get("gen", -1)) == gen]
        steady = [s for s in find_markers(lines, "post_attach_steady") if int(s.get("gen", -1)) == gen]
        if not layout_match or not frames or not steady:
            continue
        ox, oy = parse_pair(layout_match["origin"])
        vw, vh = parse_size(layout_match["view"])
        bundle = {
            "gen": gen,
            "width": w,
            "height": h,
            "viewport": viewport,
            "egl": ready.get("egl"),
            "egl_ver": ready.get("egl_ver"),
            "gl_ver": ready.get("gl_ver"),
            "gl_renderer": ready.get("gl_renderer"),
            "ready_gl_errors": int(ready.get("gl_errors", -1)),
            "layout": {"origin_x": ox, "origin_y": oy, "view_w": vw, "view_h": vh,
                       "density": float(layout_match.get("density", "0"))},
            "first_frame": frames[0],
            "steady": steady[0],
        }
        if predicate(bundle):
            return bundle
    return None


def select_target_devices(ready):
    requested = os.environ.get("ANDROID_SERIAL", "").strip()
    if not requested:
        return list(ready), ""
    if requested not in ready:
        available = ", ".join(ready) if ready else "(none)"
        raise RuntimeError(
            f"ANDROID_SERIAL={requested!r} is not among ready ADB devices: {available}"
        )
    return [requested], requested


def require_absent(b, device, label, package):
    # Also reject retained package data. An empty or malformed response is not evidence of absence.
    response = b.run(label, *device, "shell",
                     f"pm list packages -u {package} && echo NOVA_QUERY_OK")
    check(response.strip() == "NOVA_QUERY_OK", f"package exists or query failed: {package}")


def installed_probe_path(b, device, label, package, expected_sha):
    isolated_application_id(package)
    location = b.run(label + "-path", *device, "shell", "pm", "path", package).strip()
    # A fresh probe has exactly one APK. Never operate on a redirected or split install.
    match = re.fullmatch(r"package:(/data/app/(?:~~[A-Za-z0-9_=+-]+/)?" + re.escape(package)
                         + r"-[A-Za-z0-9_=+-]+/base\.apk)", location)
    check(match, "unrecognized probe install path, refusing cleanup")
    path = match[1]
    measured = b.run(label + "-digest", *device, "shell", "sha256sum", path).split()
    check(measured == [expected_sha, path], "installed probe digest mismatch, refusing cleanup")
    return path


def install_fresh_probe(b, device, index, audited):
    package = isolated_application_id(b.application_id)
    check(audited and audited.get("application_id") == package and audited.get("activity") == ACTIVITY,
          "unaudited Android probe identity")
    require_absent(b, device, f"package-check-{index}", package)
    check(digest(b.apk)["sha256"] == audited["sha256"], "APK changed after audit")
    # -R disables replacement even if another install races the preceding package query.
    installed = b.run(f"install-{index}", *device, "install", "-R", b.apk)
    check(installed.strip().splitlines()[-1:] == ["Success"], installed)
    path = installed_probe_path(b, device, f"installed-{index}", package, audited["sha256"])
    return package, path


def remove_own_probe(b, device, index, package, installed_path, audited):
    check(package == b.application_id == audited["application_id"], "probe package changed")
    path = installed_probe_path(b, device, f"cleanup-{index}", package, audited["sha256"])
    check(path == installed_path, "probe was reinstalled, refusing cleanup")
    result = b.run(f"remove-probe-{index}", *device, "uninstall", package)
    check(result.strip() == "Success", result)
    require_absent(b, device, f"removed-{index}", package)


def deploy(b, audited=None):
    listing = b.run("adb-devices", ADB, "devices", "-l")
    check("List of devices attached" in listing, listing)
    rows = [r.split() for r in listing.split("List of devices attached", 1)[1].splitlines() if r.strip()]
    ready = [r[0] for r in rows if len(r) > 1 and r[1] == "device"]
    targets, requested = select_target_devices(ready)
    report = dict(adb_devices=len(targets), listing=rows, launches=[], runtime="unverified")
    if requested:
        report["android_serial"] = requested
    if not rows:
        print("adb_devices=0 (APK built, ABI-verified, and cryptographically signed; "
              "ready for adb install on physical device or emulator)")
        return report
    for i, serial in enumerate(targets):
        device = [ADB, "-s", serial]
        props_raw = b.run(
            f"device-props-{i}", *device, "shell",
            "echo model=$(getprop ro.product.model); "
            "echo manufacturer=$(getprop ro.product.manufacturer); "
            "echo android_release=$(getprop ro.build.version.release); "
            "echo sdk_int=$(getprop ro.build.version.sdk); "
            "echo cpu_abi=$(getprop ro.product.cpu.abi); "
            "echo abilist=$(getprop ro.product.cpu.abilist); "
            "echo fingerprint=$(getprop ro.build.fingerprint); "
            "echo wm_size=$(wm size | tr '\\n' ' '); "
            "echo wm_density=$(wm density | tr '\\n' ' '); "
            "echo orig_accel=$(settings get system accelerometer_rotation); "
            "echo orig_user=$(settings get system user_rotation); "
            "echo wakefulness=$(dumpsys power | grep -m1 mWakefulness)"
        )
        props = {}
        for line in props_raw.splitlines():
            if "=" in line:
                k, v = line.split("=", 1)
                props[k.strip()] = v.strip()
        package, installed_path = install_fresh_probe(b, device, i, audited)
        report["application_id"] = package
        component = package + "/" + ACTIVITY
        orig_accel = props.get("orig_accel", "")
        orig_user = props.get("orig_user", "")

        rotation_modified = False
        try:
            if "Awake" not in props.get("wakefulness", ""):
                b.run(f"wakeup-{i}", *device, "shell", "input", "keyevent", "KEYCODE_WAKEUP")
                time.sleep(0.6)
            start = b.run(f"device-time-{i}", *device, "shell", "date", "+%s").strip()
            check(start.isdecimal(), start)
            launch = b.run(f"launch-{i}", *device, "shell", "am", "start", "-W", "-S",
                           "-a", "android.intent.action.MAIN", "-c", "android.intent.category.LAUNCHER",
                           "-n", component)
            check("Status: ok" in launch, launch)
            pid = b.run(f"pid-{i}", *device, "shell", "pidof", "-s", package).strip()
            check(pid.isdecimal(), pid)

            # 1. Cold start: first frame & GLES3 surface ready
            _, cold = wait_for_log(
                b, device, start, pid,
                lambda lines: extract_surface_ready(lines, lambda s: s["gen"] == 1)
                if any("created" in l for l in lines) and any("assets_ok=1" in l for l in lines) else None,
                "cold start gles3_ready/frame_presented/post_attach_steady gen=1"
            )
            check(cold["ready_gl_errors"] == 0, f"cold gles3 init errors: {cold}")
            check(int(cold["first_frame"]["gl_errors"]) == 0 and int(cold["first_frame"]["swaps"]) >= 1, cold["first_frame"])
            check(int(cold["steady"]["gl_errors"]) == 0 and int(cold["steady"]["swaps"]) >= 4, cold["steady"])
            check(int(cold["first_frame"]["steps"]) == 0 and int(cold["first_frame"]["instances"]) == 26, cold["first_frame"])
            cold_portrait = cold["height"] > cold["width"]

            # 2. Real touch input & motion / state progression
            target_x, target_y = design_to_screen(cold["layout"], cold["viewport"], 240.0, 96.0)
            b.run(f"touch-steps-{i}", *device, "shell", "input", "swipe",
                  str(target_x), str(target_y), str(target_x), str(target_y), "70")
            try:
                _, moved = wait_for_log(
                    b, device, start, pid,
                    lambda lines: next((g for g in find_markers(lines, "probe_state") if int(g.get("steps", 0)) >= 1), None),
                    "steps progression after touch swipe",
                    timeout_s=4.0,
                )
            except RuntimeError:
                b.run(f"touch-steps-retry-{i}", *device, "shell", "input", "swipe",
                      str(target_x), str(target_y), str(target_x), str(target_y), "60")
                _, moved = wait_for_log(
                    b, device, start, pid,
                    lambda lines: next((g for g in find_markers(lines, "probe_state") if int(g.get("steps", 0)) >= 1), None),
                    "steps progression after retry touch swipe",
                    timeout_s=6.0,
                )
            check(int(moved["steps"]) >= 1 and int(moved["gl_errors"]) == 0, moved)
            moved_px, moved_py = parse_pair(moved["focus"])
            check(moved_px > 160, f"focus did not advance right: {moved}")
            touch_downs_after_steps = len([t for t in find_markers(read_pid_logcat(b, device, start, pid), "touch_event")
                                           if t.get("action") == "down" and t.get("accepted") == "1"])
            check(touch_downs_after_steps >= 1, "missing accepted touch_event down for motion")

            # 3. Hold press -> KEYCODE_HOME background -> surface destroy -> resume -> surface rebuild
            #    -> state preserved -> press cancelled (no stale replay) -> post-resume first tap once
            hold_x, hold_y = design_to_screen(cold["layout"], cold["viewport"], 20.0, 96.0)
            pre_hold_downs = len([t for t in find_markers(read_pid_logcat(b, device, start, pid), "touch_event")
                                  if t.get("action") == "down" and t.get("accepted") == "1"])
            hold_proc = subprocess.Popen(
                [str(a) for a in (*device, "shell", "input", "swipe",
                                  str(hold_x), str(hold_y), str(hold_x), str(hold_y),
                                  str(HOLD_SWIPE_DURATION_MS))],
                cwd=b.out, env=b.env, shell=False, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            )
            hold_out = b""
            try:
                wait_for_log(
                    b, device, start, pid,
                    lambda lines: find_active_hold_down(lines, pre_hold_downs, hold_proc),
                    "active held touch down before KEYCODE_HOME",
                    timeout_s=HOLD_DOWN_WAIT_TIMEOUT_S,
                    interval_s=0.15,
                )
                b.run(f"bg-home-{i}", *device, "shell", "input", "keyevent", "KEYCODE_HOME")
            finally:
                try:
                    hold_out, _ = hold_proc.communicate(timeout=HOLD_COMMUNICATE_TIMEOUT_S)
                except subprocess.TimeoutExpired:
                    hold_proc.kill()
                    hold_out, _ = hold_proc.communicate()
                    raise
                finally:
                    (b.out / f"logs/touch-hold-{i}.txt").write_bytes(hold_out or b"")

            bg_lines, bg_stop = wait_for_log(
                b, device, start, pid,
                lambda lines: next(
                    (ev for ev in find_markers(lines, "lifecycle") if ev.get("event") == "stop"),
                    None,
                ) if any(int(d.get("gen", 0)) == cold["gen"] for d in find_markers(lines, "surface_detached")) else None,
                "surface_detached and lifecycle stop after KEYCODE_HOME",
                timeout_s=10.0,
            )
            detached_bg = [d for d in find_markers(bg_lines, "surface_detached") if int(d.get("gen", 0)) == cold["gen"]][0]
            pre_bg_steps = int(bg_stop["steps"])
            pre_bg_resets = int(bg_stop["resets"])
            pre_bg_tick = int(bg_stop["tick"])
            pre_bg_cancels = int(bg_stop["press_cancels"])
            check(pre_bg_steps >= 1, f"steps lost before background: {bg_stop}")
            check(pre_bg_cancels >= 1, f"held press was not cancelled on background: {bg_stop}")

            time.sleep(0.5)
            resume_launch = b.run(f"fg-resume-{i}", *device, "shell", "am", "start", "-W",
                                  "-a", "android.intent.action.MAIN", "-c", "android.intent.category.LAUNCHER",
                                  "-n", component)
            check("Status: ok" in resume_launch, resume_launch)
            pid_after_resume = b.run(f"pid-resume-{i}", *device, "shell", "pidof", "-s", package).strip()
            check(pid_after_resume == pid, f"process restarted across home/resume: {pid} -> {pid_after_resume}")

            resume_lines, resumed = wait_for_log(
                b, device, start, pid,
                lambda lines: extract_surface_ready(lines, lambda s: s["gen"] > cold["gen"]),
                "surface rebuild and steady frames after resume",
                timeout_s=15.0,
            )
            check(len(find_markers(resume_lines, "created")) == 1, "unexpected second nativeCreate on resume")
            check(resumed["ready_gl_errors"] == 0 and int(resumed["first_frame"]["gl_errors"]) == 0, resumed)
            check(int(resumed["steady"]["gl_errors"]) == 0 and int(resumed["steady"]["swaps"]) >= 4, resumed["steady"])
            check(int(resumed["first_frame"]["steps"]) == pre_bg_steps,
                  f"steps not preserved across resume: {pre_bg_steps} vs {resumed['first_frame']}")
            check(int(resumed["first_frame"]["resets"]) == pre_bg_resets, resumed["first_frame"])
            check(int(resumed["first_frame"]["tick"]) >= pre_bg_tick, resumed["first_frame"])
            check(resumed["steady"]["move"] == "0,0", f"stale input replayed after resume: {resumed['steady']}")
            check(int(resumed["steady"]["post_resume_taps"]) == 0, resumed["steady"])
            check(int(resumed["steady"]["press_cancels"]) == pre_bg_cancels,
                  f"press_cancels changed unexpectedly across resume: {pre_bg_cancels} vs {resumed['steady']}")

            # Post-resume first tap must execute exactly once
            # Tap the cursor so a frame between Down and Up cannot move it before rotation.
            tap_x, tap_y = design_to_screen(resumed["layout"], resumed["viewport"],
                                             *parse_pair(resumed["steady"]["focus"]))
            b.run(f"post-resume-tap-{i}", *device, "shell", "input", "tap", str(tap_x), str(tap_y))
            tap_lines, tap_res = wait_for_log(
                b, device, start, pid,
                lambda lines: next(
                    (r for r in find_markers(lines, "touch_result") if int(r.get("gen", -1)) == resumed["gen"]),
                    None,
                ),
                "post-resume first tap touch_result",
                timeout_s=8.0,
            )
            post_resume_downs = [
                t for t in find_markers(tap_lines, "touch_event")
                if t["_index"] > resumed["first_frame"]["_index"]
                and t.get("action") == "down" and t.get("accepted") == "1"
            ]
            check(len(post_resume_downs) == 1, f"expected 1 post-resume tap down, got {len(post_resume_downs)}")
            check(int(post_resume_downs[0]["post_resume_taps"]) == 1, post_resume_downs[0])
            check(int(tap_res["post_resume_taps"]) == 1 and int(tap_res["gl_errors"]) == 0, tap_res)

            # 4. Screen rotation: portrait <-> landscape and restore original settings
            b.run(f"rot-manual-{i}", *device, "shell", "settings", "put", "system", "accelerometer_rotation", "0")
            rotation_modified = True
            target_rot = "1" if cold_portrait else "0"
            restore_rot = "0" if cold_portrait else "1"
            b.run(f"rot-landscape-{i}", *device, "shell", "settings", "put", "system", "user_rotation", target_rot)
            _, rotated = wait_for_log(
                b, device, start, pid,
                lambda lines: extract_surface_ready(
                    lines,
                    lambda s: s["gen"] > resumed["gen"] and (s["height"] > s["width"]) != cold_portrait,
                ),
                "rotated surface ready and steady redraw",
                timeout_s=15.0,
            )
            check(rotated["ready_gl_errors"] == 0 and int(rotated["first_frame"]["gl_errors"]) == 0, rotated)
            check(int(rotated["steady"]["gl_errors"]) == 0 and int(rotated["steady"]["swaps"]) >= 4, rotated["steady"])
            check(int(rotated["first_frame"]["steps"]) == pre_bg_steps, rotated["first_frame"])
            rot_tap_x, rot_tap_y = design_to_screen(rotated["layout"], rotated["viewport"], 160.0, 48.0)
            b.run(f"rot-tap-{i}", *device, "shell", "input", "tap", str(rot_tap_x), str(rot_tap_y))
            _, rot_tap_res = wait_for_log(
                b, device, start, pid,
                lambda lines: next(
                    (r for r in find_markers(lines, "touch_result") if int(r.get("gen", -1)) == rotated["gen"]),
                    None,
                ),
                "touch_result after rotation",
                timeout_s=8.0,
            )
            check(int(rot_tap_res["gl_errors"]) == 0, rot_tap_res)

            b.run(f"rot-portrait-{i}", *device, "shell", "settings", "put", "system", "user_rotation", restore_rot)
            _, restored_surface = wait_for_log(
                b, device, start, pid,
                lambda lines: extract_surface_ready(
                    lines,
                    lambda s: s["gen"] > rotated["gen"] and (s["height"] > s["width"]) == cold_portrait,
                ),
                "restored portrait surface ready and steady redraw",
                timeout_s=15.0,
            )
            check(restored_surface["ready_gl_errors"] == 0 and int(restored_surface["steady"]["gl_errors"]) == 0,
                  restored_surface)

            # 5. Process memory snapshot (dumpsys meminfo) & clean exit (0 leaks)
            mem_raw = b.run(f"meminfo-{i}", *device, "shell", "dumpsys", "meminfo", package)
            mem_metrics = parse_meminfo(mem_raw)
            check(mem_metrics["total_pss_kb"] is not None and mem_metrics["total_pss_kb"] > 0,
                  f"unreadable dumpsys meminfo TOTAL PSS:\n{mem_raw[:800]}")

            b.run(f"exit-back-{i}", *device, "shell", "input", "keyevent", "KEYCODE_BACK")
            final_lines, destroyed = wait_for_log(
                b, device, start, pid,
                lambda lines: next(iter(find_markers(lines, "destroyed")), None),
                "clean nativeDestroy after KEYCODE_BACK",
                timeout_s=12.0,
            )
            check(int(destroyed["session_leaks"]) == 0 and int(destroyed["session_leak_bytes"]) == 0, destroyed)
            check(int(destroyed["invalid_free"]) == 0 and int(destroyed["cross_free"]) == 0, destroyed)
            check(int(destroyed["owner_leaks"]) == 0 and int(destroyed["owner_leak_bytes"]) == 0, destroyed)
            check(int(destroyed["total_gl_errors"]) == 0 and int(destroyed["total_swaps"]) >= 16, destroyed)

            (b.out / f"logs/device-logcat-{i}.txt").write_text("\n".join(final_lines) + "\n", encoding="utf-8")
            report["launches"].append({
                "serial": serial,
                "pid": pid,
                "device": {
                    "model": props.get("model"),
                    "manufacturer": props.get("manufacturer"),
                    "android_release": props.get("android_release"),
                    "sdk_int": props.get("sdk_int"),
                    "cpu_abi": props.get("cpu_abi"),
                    "abilist": props.get("abilist"),
                    "fingerprint": props.get("fingerprint"),
                    "wm_size": props.get("wm_size"),
                    "wm_density": props.get("wm_density"),
                },
                "cold_start": {
                    "gen": cold["gen"],
                    "size": f"{cold['width']}x{cold['height']}",
                    "viewport": cold["viewport"],
                    "egl": cold["egl"],
                    "egl_ver": cold["egl_ver"],
                    "gl_ver": cold["gl_ver"],
                    "gl_renderer": cold["gl_renderer"],
                    "first_frame_instances": int(cold["first_frame"]["instances"]),
                    "first_frame_swaps": int(cold["first_frame"]["swaps"]),
                    "steady_swaps": int(cold["steady"]["swaps"]),
                    "gl_errors": int(cold["steady"]["gl_errors"]),
                },
                "touch_motion": {
                    "screen_xy": [target_x, target_y],
                    "steps_before": 0,
                    "steps_after": int(moved["steps"]),
                    "focus_after": [moved_px, moved_py],
                    "tick_after": int(moved["tick"]),
                    "gl_errors": int(moved["gl_errors"]),
                },
                "background_resume": {
                    "detached_gen": int(detached_bg["gen"]),
                    "detached_swaps": int(detached_bg["swaps"]),
                    "rebuilt_gen": resumed["gen"],
                    "rebuilt_size": f"{resumed['width']}x{resumed['height']}",
                    "pid_preserved": True,
                    "steps_preserved": pre_bg_steps,
                    "resets_preserved": pre_bg_resets,
                    "press_cancels": pre_bg_cancels,
                    "post_resume_steady_move": resumed["steady"]["move"],
                    "post_resume_first_tap_xy": [tap_x, tap_y],
                    "post_resume_first_tap_count": len(post_resume_downs),
                    "gl_errors": int(tap_res["gl_errors"]),
                },
                "rotation": {
                    "initial_size": f"{cold['width']}x{cold['height']}",
                    "rotated_gen": rotated["gen"],
                    "rotated_size": f"{rotated['width']}x{rotated['height']}",
                    "rotated_steady_swaps": int(rotated["steady"]["swaps"]),
                    "rotated_tap_xy": [rot_tap_x, rot_tap_y],
                    "restored_gen": restored_surface["gen"],
                    "restored_size": f"{restored_surface['width']}x{restored_surface['height']}",
                    "original_settings": {"accelerometer_rotation": orig_accel, "user_rotation": orig_user},
                    "gl_errors": int(restored_surface["steady"]["gl_errors"]),
                },
                "meminfo": mem_metrics,
                "clean_exit": {
                    "session_leaks": int(destroyed["session_leaks"]),
                    "session_leak_bytes": int(destroyed["session_leak_bytes"]),
                    "invalid_free": int(destroyed["invalid_free"]),
                    "cross_free": int(destroyed["cross_free"]),
                    "owner_leaks": int(destroyed["owner_leaks"]),
                    "owner_leak_bytes": int(destroyed["owner_leak_bytes"]),
                    "total_swaps": int(destroyed["total_swaps"]),
                    "total_gl_errors": int(destroyed["total_gl_errors"]),
                },
                "markers": final_lines,
            })
        finally:
            try:
                if rotation_modified:
                    if orig_user.isdecimal():
                        b.run(f"rot-restore-user-{i}", *device, "shell", "settings", "put", "system",
                              "user_rotation", orig_user)
                    if orig_accel.isdecimal():
                        b.run(f"rot-restore-accel-{i}", *device, "shell", "settings", "put", "system",
                              "accelerometer_rotation", orig_accel)
            finally:
                remove_own_probe(b, device, i, package, installed_path, audited)
                report.setdefault("removed_probes", []).append(serial)
    if targets:
        report["runtime"] = "device_lifecycle_and_memory_verified"
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--application-id", default=os.environ.get("NOVA_ANDROID_PROBE_ID"),
                        help="Fresh com.novaengine.probe.<name>, defaults to a new ID per invocation")
    parser.add_argument("--host-only", action="store_true", help="Run host replay and cold restart without APK/ADB")
    parser.add_argument("--no-device", action="store_true",
                        help="Audit packaged APK without ADB or device changes (also NOVA_ANDROID_NO_DEVICE=1)")
    args = parser.parse_args()
    no_device = os.environ.get("NOVA_ANDROID_NO_DEVICE", "").strip()
    if no_device not in ("", "0", "1"):
        parser.error("NOVA_ANDROID_NO_DEVICE must be 0 or 1")
    validate_output_dir(args.output)
    b = Build(args.output, application_id=isolated_application_id(args.application_id))
    result = {"platform": platform.platform(), "python": platform.python_version(), "cpp_sources": sources()}
    report = b.out / "verification.json"
    try:
        result["host"] = host(b)
        if args.host_only:
            check(result["cpp_sources"] == sources(), "source changed during verification")
            result["host_only"] = "pass"
            print(report)
            return
        b.build()
        result["apk"] = audit_apk(b)
        if args.no_device or no_device == "1":
            result["devices"] = {"status": "not_run", "runtime": "unverified",
                                 "reason": "--no-device" if args.no_device else "NOVA_ANDROID_NO_DEVICE=1"}
        else:
            result["devices"] = deploy(b, result["apk"])
        result["versions"] = {}
        for key, args in {
            "cmake": [b.cmake, "--version"], "ninja": [HOST / "ninja.exe", "--version"],
            "emcc": [*EMXX, "--version"], "clang": [LLVM / "clang++.exe", "--version"],
            "javac": [JDK / "bin/javac.exe", "-version"], "aapt2": [AAPT, "version"],
            "d8": [*D8, "--version"], "apksigner": [*SIGNER, "version"],
        }.items():
            result["versions"][key] = b.run("version-" + key, *args).splitlines()[0]
        for key, folder in (("ndk", NDK), ("build_tools", TOOLS)):
            result["versions"][key] = next(s for s in (folder / "source.properties").read_text().splitlines()
                                           if s.startswith("Pkg.Revision"))
        check(result["cpp_sources"] == sources(), "source changed during verification")
        result["build_and_host"] = "pass"
    except Exception as error:
        result["error"] = str(error)
        raise
    finally:
        report.write_text(json.dumps(result, indent=2, ensure_ascii=False), encoding="utf-8")
    print(report)


if __name__ == "__main__":
    main()
