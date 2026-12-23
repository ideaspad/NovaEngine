"""TASK-001-04. Python 3.11+, SDK Bin on PATH. Always start from an empty directory."""
import argparse
import base64
import hashlib
import html
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

from fixtures import DOMAINS, LAYOUT, STRIDE, TEXTURES, UBOS, W, write_inputs
from reflection import remap, require, resources, verify

HERE = Path(__file__).resolve().parent
SHADERS = HERE / "shaders"


def dump(path, data):
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def execute(path, *args, expected=0):
    with (path/"commands.log").open("a", encoding="utf-8") as f:
        print(">", subprocess.list2cmdline(list(map(str, args))), file=f, flush=True)
        result = subprocess.run(args, cwd=path, capture_output=True, timeout=180)
        out, err = (v.decode("utf-8", "replace") for v in (result.stdout, result.stderr))
        print("exit", result.returncode, err, out, file=f)
        require(result.returncode == expected, f"{args[0]} exit {result.returncode}: {err[:800]} {out[:300]}")
        return out, err


def build(path, name, stage, slang, drift=False):
    key = "drift.vert" if drift else f"{name}.{stage}"
    binary = key + ".spv"
    if slang:
        kind = "vertex" if stage == "vert" else "fragment"
        execute(path, "slangc", SHADERS/f"{name}.slang", "-entry", kind+"Main", "-stage", kind,
                "-target", "spirv", "-profile", "spirv_1_5", "-matrix-layout-column-major",
                "-O1", *(["-DLAYOUT_DRIFT=1"] if drift else []), "-o", binary)
    else:
        source = "common.vert" if stage == "vert" else key
        execute(path, "glslangValidator", "-V", "--target-env", "vulkan1.3", SHADERS/source, "-o", binary)
    execute(path, "spirv-val", "--target-env", "vulkan1.3", binary)
    execute(path, "spirv-cross", binary, "--reflect", "--output", key+".json")
    return json.loads((path/(key+".json")).read_bytes())


def negative(path, frag):
    caught = {}
    conflict = build(path, "conflict", "frag", True)
    try:
        resources(conflict)
    except ValueError as e:
        caught["slots"] = str(e)
    require(caught.get("slots") == "set=0 binding=1 conflict: badAtlas and badFilter", "slot diagnostic")
    drift = build(path, "sprite", "vert", True, drift=True)
    try:
        verify(drift, frag, True)
    except ValueError as e:
        caught["layout"] = str(e)
    require(caught.get("layout") == "tint.offset: expected 64, got 80", "first layout mismatch")
    build(path, "unsupported", "frag", True)
    _, message = execute(path, "spirv-cross", "unsupported.frag.spv", "--es", "--version", "300", expected=1)
    require("textureGather requires ESSL 310" in message, message)
    caught["sampling"] = message.strip()
    dump(path/"negative.json", caught)


def translate(path, name, slang, sdk):
    vert, frag = (build(path, name, stage, slang) for stage in ("vert", "frag"))
    if slang and name == "sprite":
        negative(path, frag)
    layout = verify(vert, frag, slang)
    es = ["--es", "--version", "300"]
    f = name+".frag"
    execute(path, "spirv-cross", f+".spv", *es, "--output", f+".es")
    fragment = (path/(f+".es")).read_text()
    layout["combined"] = remap(sdk/"Bin/spirv-cross-c-shared.dll", (path/(f+".spv")).read_bytes(),
                               fragment, path/(f+".library.es"))
    varying = re.findall(r"^in (?:highp )?vec([34]) (\w+);", fragment, re.M)
    require(len(varying) == 2 and {size for size, _ in varying} == {"3", "4"}, "interface")
    # Reserve different identifiers for attributes so Cross does not suffix the stage outputs.
    names = ["--rename-interface-variable", "in", "1", "attrUvMode",
             "--rename-interface-variable", "in", "2", "attrColor"]
    for size, var in varying:
        names += ["--rename-interface-variable", "out", str(int(size)-3), var]
    spec = dict(name=name, frag=fragment)
    for target, flip in (("fbo", True), ("direct", False)):
        file = name+"."+target+".es"
        execute(path, "spirv-cross", name+".vert.spv", *es, *names, "--fixup-clipspace",
                *(["--flip-vert-y"] if flip else []), "--output", file)
        source = (path/file).read_text()
        require(source.count("gl_Position.z = 2.0 * gl_Position.z - gl_Position.w;") == 1
                and source.count("gl_Position.y = -gl_Position.y;") == int(flip)
                and source.count("gl_Position = ") == 1 and not re.search(r"\breturn\b", source.split("void main()")[1])
                and all(f"out vec{n} {var};" in source for n, var in varying), file)
        layout[target] = dict(fixup_clipspace=True, flip_vert_y=flip, sha256=sha(path/file))
        spec[target] = source
    dump(path/(name+".BackendBindingRemap.json"), dict(schema=1, **layout))
    return {**layout, **spec}


def diff(actual, reference, tolerance, label):
    require(len(actual) == len(reference) and len(actual) > 0, label+" length")
    delta = bytes(abs(x-y) for x, y in zip(actual, reference))
    if max(delta) > tolerance:
        i = next(i for i, n in enumerate(delta) if n > tolerance)
        raise ValueError(f"{label} ({i//4%W},{i//4//W}) channel={i%4} {actual[i]} vs {reference[i]}")
    return max(delta)


def compare(path, cases, expected, web, baseline):
    report, frames = {}, {}
    for i, c in enumerate(cases):
        key, tol = c["name"], c["tolerance"]
        vk = (path/f"{i}.vk.rgba").read_bytes()
        fbo, direct = [base64.b64decode(web[field][i], validate=True) for field in ("frames", "canvas")]
        (path/f"{key}.fbo.rgba").write_bytes(fbo)
        (path/f"{key}.direct.rgba").write_bytes(direct)
        (path/f"{key}.diff.rgba").write_bytes(bytes(abs(x-y) for x,y in zip(vk, fbo)))
        row = {"tolerance": tol}
        frames[key] = dict(vk=vk, fbo=fbo, direct=direct)
        for mode, pixels in frames[key].items():
            ref = expected[key]
            row[mode] = dict(center=list(pixels[len(ref)//2-2:len(ref)//2+2]),
                             maxError=diff(pixels, ref, tol, key+" "+mode))
            if c["rejects"]:
                require(any(abs(x-y) > tol for x,y in zip(pixels, expected[c["rejects"]])), key+" missed")
            if baseline:
                row[mode]["vsSlang"] = diff(pixels, baseline[key][mode], tol, key+" vs Slang")
        row["vkToFbo"] = diff(vk, fbo, tol, key+" Vulkan/FBO")
        row["vkToCanvas"] = diff(vk, direct, tol, key+" Vulkan/canvas")
        report[key] = row
    dump(path/"comparison.json", report)
    return frames


def profile_flags(profile, devices):
    if profile == "rtx2070":
        return []
    require(profile == "rtx3060ti", "unknown device profile")
    matches = []
    for device in devices:
        api = device.get("apiVersion", "")
        if (device.get("vendorID", "").lower() == "0x10de" and
                device.get("deviceID", "").lower() == "0x24c9" and
                device.get("deviceName") == "NVIDIA GeForce RTX 3060 Ti" and
                device.get("deviceType") == "PHYSICAL_DEVICE_TYPE_DISCRETE_GPU" and
                re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", api) and
                tuple(map(int, api.split("."))) >= (1, 3, 0)):
            matches.append(device)
    require(len(matches) == 1, "expected one discrete RTX 3060 Ti 10de:24c9 with Vulkan 1.3+")
    return ["-DNOVA_SHADER_RTX3060_TI=1"]


def render(path, programs, browser, baseline, profile):
    cases, vertices, expected = write_inputs(path)
    dump(path/"cases.json", cases)
    out, _ = execute(path, path.parent/"vk.exe")
    require("unexpected=0 injected=0" in out and f"frames={len(cases)}" in out, out)
    data = dict(deviceProfile=profile, cases=cases, programs=programs, vertices=vertices, layout=LAYOUT,
                vertexStride=STRIDE,
                blocks=UBOS, textures=[[w,h,n,list(p)] for w,h,n,p in TEXTURES])
    page = path/"draw.html"
    page.write_text("<!doctype html><body><script>const INPUT="+json.dumps(data)+";\n"
                    +(HERE/"webgl.js").read_text(encoding="utf-8")+"</script>", encoding="utf-8")
    dom, _ = execute(path, browser, "--headless=new", "--no-first-run", "--no-default-browser-check",
                     "--disable-background-networking", "--user-data-dir="+str(path/"profile"),
                     "--dump-dom", page.as_uri())
    body = re.search(r"<body>(.*?)</body>", dom, re.S)
    require(body is not None, "no DOM")
    web = json.loads(html.unescape(body[1]))
    dump(path/"webgl.json", web)
    require("error" not in web, web.get("error"))
    print(path.name, out.strip(), web["renderer"], flush=True)
    return compare(path, cases, expected, web, baseline)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--device-profile", choices=("rtx2070", "rtx3060ti"), default="rtx2070")
    args = parser.parse_args()
    root = args.output.resolve()
    repo = HERE.parents[2]
    require(not root.is_relative_to(repo) and not repo.is_relative_to(root), "use external output")
    root.mkdir(parents=True, exist_ok=True)
    require(not any(root.iterdir()), "supply a fresh output directory")
    os.environ["TMP"] = os.environ["TEMP"] = str(root)
    sdk = Path(os.environ["VULKAN_SDK"])
    os.environ["VK_LAYER_PATH"] = str(sdk/"Bin")
    os.environ["PATH"] = str(sdk/"Bin")+os.pathsep+os.environ["PATH"]
    audit = root/"sh01-recheck"
    execute(root, sys.executable, "-B", HERE/"audit_toolchain.py", "--output", audit,
            "--skip-browser-webgl2", "--no-off-path-scan")
    info = json.loads((audit/"toolchain_audit.json").read_bytes())
    require(info["status"] == "PASS" and info["ready_for_sh02_to_sh05"] and not info["missing_required"], "SH-01")
    flags = profile_flags(args.device_profile, info["vulkan"]["devices"])
    browser = info["browser_webgl2"]["browsers"]["chrome"]["path"]
    sources = {str(p.relative_to(HERE)): sha(p) for p in [*HERE.glob("*.py"), *SHADERS.iterdir(),
               HERE/"vulkan.cpp", HERE/"webgl.js"] if p.is_file()}
    tools = {tool: sha(Path(shutil.which(tool))) for tool in
             ("slangc", "spirv-cross", "spirv-val", "glslangValidator", "g++")}
    tools["crossDLL"] = sha(sdk/"Bin/spirv-cross-c-shared.dll")
    dump(root/"inputs.json", dict(sources=sources, tools=tools, macros={"drift.vert": ["LAYOUT_DRIFT=1"]},
                                  deviceProfile=args.device_profile, vulkanFlags=flags, reuseArtifacts=False))
    execute(root, "g++", "--version")
    execute(root, "g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions",
            *flags, "-O2", "-MD", "-MF", "vk.d", "-I"+str(sdk/"Include"), HERE/"vulkan.cpp",
            sdk/"Lib/vulkan-1.lib", "-Wl,-Map=vk.map", "-o", "vk.exe")
    execute(root, "objdump", "-p", "vk.exe")
    execute(root, "nm", "-C", "vk.exe")
    out, err = execute(root, root/"vk.exe", "--inject")
    require("unexpected=0 injected=1" in out and "VUID-VkBufferCreateInfo-size-00912" in err, "validation")
    baseline = None
    for variant in ("slang", "glsl450"):
        path = root/variant
        path.mkdir()
        programs = [translate(path, name, variant=="slang", sdk) for name in DOMAINS]
        baseline = render(path, programs, browser, baseline, args.device_profile)
    dump(root/"manifest.json", {str(p.relative_to(root)): sha(p) for p in
         [*root.glob("*"), *root.glob("*/*")] if p.is_file()})
    print("PASS", root)


if __name__ == "__main__":
    main()
