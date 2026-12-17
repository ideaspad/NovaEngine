"""JOIN-01..04. Run from the engine directory. Costs and SWAP reuse the sealed bytes."""
import argparse
import gzip
import json
from pathlib import Path
import re
import shutil
import subprocess
import time

import brotli
import psutil

import build as b
from build import HERE, WORK, ROOT, MATRIX, check, hashes, sha, write

DEFAULT = WORK / "joined"


def options(name):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=WORK / name)
    parser.add_argument("--joined", type=Path, default=DEFAULT)
    if name=="joined":
        parser.add_argument("--prepared",action="store_true",help="Reuse the staged initial link batch")
        parser.add_argument("--active-only",action="store_true",help="Seal playable cells before cost controls finish")
        parser.add_argument("--match",type=Path,help="Require exact identity to an earlier playable seal")
    args = parser.parse_args()
    b.environment()
    for path in (args.output, args.joined):
        check(path.drive.lower()=="c:" and WORK.resolve() in path.resolve().parents, path)
    args.output.mkdir(parents=True, exist_ok=True)
    check(not any(args.output.iterdir()), "Use a fresh output directory under "+str(WORK))
    return args


def browser(directory, site, plan, bundles=None):
    directory.mkdir(parents=True)
    write(directory / "plan.json", plan)
    command = [b.NODE, site / "chrome.cjs", b.CHROME, site]
    if bundles:
        command.append(bundles)
    start = time.monotonic()
    samples = []
    with (directory / "driver.log").open("wb") as log:
        proc = subprocess.Popen(command, cwd=directory, stdout=log, stderr=subprocess.STDOUT, shell=False)
        if plan.get("empty") or plan.get("steps"):
            pid = directory / "pid.txt"
            while proc.poll() is None:
                if pid.exists() and pid.stat().st_size:
                    try:
                        root = psutil.Process(int(pid.read_text()))
                        tree = [root, *root.children(recursive=True)]
                        rss = [p.memory_info().rss for p in tree]
                        samples.append(dict(epoch=time.time_ns()//1000000,rss=sum(rss),processes=len(tree)))
                    except (psutil.Error,ValueError):
                        pass
                time.sleep(.05)
            write(directory / "rss.json",samples)
        rc = proc.wait(timeout=120)
    raw = json.loads((directory / "raw.json").read_text(encoding="utf8"))
    check(not rc and not raw.get("failure"), (directory,raw.get("failure"),raw["console"][-3:]))
    data = raw["result"]
    check(data["leaks"] == 0 and not data["errors"] and data["instances"] == 1, directory)
    print(directory.name, plan["key"], round(time.monotonic()-start,2), raw.get("processToFeedbackMs"), flush=True)
    return raw


WEB_HOST_BRIDGE_JS = """(function (root, factory) {
  if (typeof module === 'object' && module.exports) {
    module.exports = factory();
  } else {
    root.NovaHostBridge = factory();
  }
})(typeof globalThis !== 'undefined' ? globalThis : this, function () {
  'use strict';
  function probeHost(host) {
    const caps = {
      hasSystemInfo: false,
      webgl2: false,
      maxTextureSize: 0,
      maxTextureImageUnits: 0,
      webglVersion: '',
      webglRenderer: '',
      wxWebAssembly: false,
    };
    const canvas = host && typeof host.createCanvas === 'function' ? host.createCanvas() : null;
    const gl = canvas && typeof canvas.getContext === 'function' ? canvas.getContext('webgl2') : null;
    if (gl) {
      caps.maxTextureSize = Number(gl.getParameter(gl.MAX_TEXTURE_SIZE)) || 0;
      caps.maxTextureImageUnits = Number(gl.getParameter(gl.MAX_TEXTURE_IMAGE_UNITS)) || 0;
      caps.webglVersion = String(gl.getParameter(gl.VERSION) || '');
      const debug = typeof gl.getExtension === 'function' ? gl.getExtension('WEBGL_debug_renderer_info') : null;
      caps.webglRenderer = String(
        (debug && debug.UNMASKED_RENDERER_WEBGL && gl.getParameter(debug.UNMASKED_RENDERER_WEBGL)) ||
        gl.getParameter(gl.RENDERER) || ''
      );
      caps.webgl2 = caps.maxTextureSize > 0 && caps.maxTextureImageUnits > 0;
    }
    return { capabilities: caps, errors: [] };
  }
  return { probeHost: probeHost };
});
"""


def inputs(site):
    for name in ("index.html","play.js","chrome.cjs"):
        shutil.copyfile(HERE / name,site / name)
    (site / "host_bridge.js").write_text(WEB_HOST_BRIDGE_JS, encoding="utf-8", newline="\n")
    shutil.copyfile(HERE / "game.das",site / "A.das")
    binding=sha(b"".join((HERE.parent / path).read_bytes() for path in (
        "script/host_state.hpp","restore/restore_host_module.hpp","restore/restore_envelope.hpp")))
    a=sha((site / "A.das").read_bytes())
    write(site / "lock.json",dict(binding=binding,a=a,dependencies={p.name:v for p,v in b.LOCK.items()},
                                 common=sha((HERE.parent / "common/baseline.lock.json").read_bytes())))
    write(site / "A.json",dict(binding=binding,hash=a,button="加分",views=["得分 %d","胜利 %d","失败 %d"]))


def sizes(site, out):
    result={}
    cache=WORK/("brotli-q11-w22-"+brotli.__version__)
    cache.mkdir(exist_ok=True)
    for file in sorted(site.iterdir()):
        if file.suffix==".cjs" or not file.is_file():
            continue
        payload=file.read_bytes()
        cached=cache/sha(payload)
        if not cached.exists():
            cached.write_bytes(brotli.compress(payload,quality=11,lgwin=22))
        br=cached.read_bytes()
        check(brotli.decompress(br)==payload,"wrong compressed bytes")
        gz=gzip.compress(payload,compresslevel=9,mtime=0)
        (out / (file.name+".br")).write_bytes(br)
        (out / (file.name+".gz")).write_bytes(gz)
        result[file.name]={"raw":len(payload),"gzip":len(gz),"br":len(br),"sha256":sha(payload)}
    return result


def source_lock():
    paths = [HERE, ROOT/"engine/foundation", b.SCRIPT, b.RESTORE, b.UI, HERE.parent/"common"]
    result={}
    for folder in paths:
        for p in sorted(folder.rglob("*")):
            if p.is_file() and p.suffix in (".cpp",".h",".hpp",".cmake",".das",".json",".js",".html",".cjs",".txt"):
                result[p.relative_to(ROOT).as_posix()] = sha(p.read_bytes())
    return result


def inventory():
    lock=json.loads((HERE.parent/"common/baseline.lock.json").read_bytes())
    check({d["commit"] for d in lock["dependencies"].values()} == set(b.LOCK.values()),"wrong vendor revision")
    for directory in (HERE,HERE.parent/"new-game",HERE.parent/"cost"):
        for file in directory.glob("*"):
            if file.suffix in (".cpp",".hpp",".h",".cc"):
                check(not re.search(r"\bstd\s*::|using\s+namespace\s+std|#\s*include\s*<(?:vector|string|map|memory|array|"
                                    r"optional|deque|functional|list|algorithm|variant|tuple|unordered_map)>",
                                    file.read_text(encoding="utf8")),file)
    libs=[b.R/"libnova_das_full.a",b.R/"libnova_das_uriparser.a",b.R/"libnova_das_isolated_oz.a",
          b.U/"librmlui.a",b.S/"libnova_das_nano.a",b.R/"nova_restore_writer.js",b.R/"nova_restore_writer.wasm",
          *sorted(b.OBJS.glob("*.o"))]
    check(len(libs)==17, "unexpected object list")
    return {"inputs":source_lock(),"objects":{f.name:sha(f.read_bytes()) for f in libs},
            "aot":hashes(b.GEN),"commits":{p.name:v for p,v in b.LOCK.items()}}


def confirm(manifest,files,inv):
    check(files==manifest["files"],"frozen bytes changed")
    check(manifest["inventory"]==inv,"dependency or source epoch changed")
    check(manifest["programs"]==["A"],"initial programs changed")


def sealed(folder):
    manifest=json.loads((folder/"seal.json").read_bytes())
    confirm(manifest,hashes(folder/"shell"),inventory())
    return manifest


def freeze(out, prepared, keys=MATRIX, match=None):
    # Optional split phase for an already linked matrix in the same private workspace.
    if not prepared:
        b.dependencies()
        b.objects()
        b.matrix(out)
    else:
        staged=WORK/"initial"
        journal=[json.loads(line) for line in (staged/"links/commands.jsonl").read_text().splitlines()]
        (out/"shell").mkdir()
        for key in keys:
            command=next(row for row in reversed(journal) if row["log"]==key+".log")
            args=command["argv"]
            check(command["exit"]==0 and "-Oz" in args and str(b.EM.as_posix()+"/em++.py") in args, key)
            if key.endswith("1"):
                check((b.U/"librmlui.a").as_posix() in args,"foreign RmlUi build")
            for suffix in [".wasm",".js"]:
                path=staged/"shell"/(key+suffix)
                check(all(Path(a).stat().st_mtime_ns<=path.stat().st_mtime_ns
                          for a in args if a.endswith((".o",".a"))),"newer input "+key)
                shutil.copyfile(path,out/"shell"/path.name)
        shutil.copyfile(staged/"shell/A.nvprog",out/"shell/A.nvprog")
        (out/"links").mkdir()
        for name in [*keys,"serialize"]:
            shutil.copyfile(staged/"links"/(name+".log"),out/"links"/(name+".log"))
            with (out/"links/commands.jsonl").open("a",encoding="utf8") as f:
                print(json.dumps(next(r for r in reversed(journal) if r["log"]==name+".log")),file=f)
    site=out/"shell"
    inputs(site)
    inv=inventory()
    b.run(out/"audit","owned",b.TC/"emsdk/install/bin/llvm-nm.exe","-C",
          *(b.OBJS/(stem+".o") for stem in ("foundation","graphics","control")))
    symbols=(out/"audit/owned.log").read_text(encoding="utf8")
    check("FoundationVersionTag" in symbols and not re.search(r"std::(?:__\w+::)?(?:vector|map|list|basic_string|unique_ptr)<",symbols),
          "unexpected own target symbols")
    for name in ("source","ui","full","isolated","nano","font","aot"):
        b.run(out/"audit",name,b.TC/"emsdk/install/bin/llvm-nm.exe","-C",b.OBJS/(name+".o"))
    files=hashes(site)
    expected={k+s for k in keys for s in (".js",".wasm")} | {
        "index.html","play.js","chrome.cjs","host_bridge.js","lock.json","A.json","A.das","A.nvprog"}
    check(set(files)==expected,"unexpected shell inventory")
    if match:
        earlier=sealed(match)
        check(earlier["inventory"]==inv and all(files.get(k)==v for k,v in earlier["files"].items()),
              "different playable and cost builds")
        write(out/"matched.json",earlier["files"])
    check(all(not re.search(r"\bB\.das\b|B\.json|step_host_b",p.read_text(encoding="utf8"))
              for p in site.iterdir() if p.suffix in (".js",".cjs",".das",".json")), "preinstalled game")
    write(out/"seal.json",dict(files=files, inventory=inv, sealed_ns=time.time_ns(), programs=["A"]))
    manifest=sealed(out)
    negatives={}
    for name,bad_files,bad_inv in [
        ("glue",files|{"C11.js":sha((site/"C11.js").read_bytes()+b" ")},inv),
        ("vendor",files,inv|{"commits":{}}),
        ("missing", {k:v for k,v in files.items() if k!="C41.wasm"},inv)
    ]:
        try:
            confirm(manifest,bad_files,bad_inv)
        except RuntimeError as exc:
            negatives[name]=str(exc)
        else:
            raise RuntimeError("accepted mixed inputs "+name)
    write(out/"negative.json",negatives)
    return site


def verify(out,site,keys=MATRIX):
    summary={}
    for key in keys:
        raw=browser(out/key,site,{"key":key,"join":True})
        data=raw["result"]
        check([f["score"] for f in data["frames"][:4]]==[0,10,10,0],key)
        check("A.das" not in (out/key/"requests.txt").read_text() or key[1]=="1", "unexpected source read")
        summary[key]=dict(device=data["device"],feedback=data["frames"][1],leaks=data["leaks"],
                          restore=data.get("restore"),errors=data["errors"],touch=data["touch"])
    write(out/"joined.json",summary)
    if keys!=MATRIX:
        sealed(out)
        return
    (out/"compressed").mkdir()
    result=sizes(site,out/"compressed")
    seal=sealed(out)
    check(all(seal["files"][n]==row["sha256"] for n,row in result.items()),"size batch changed")
    write(out/"sizes.json",result)


if __name__=="__main__":
    args=options("joined")
    check(not args.active_only or args.prepared,"active-only uses the staged build")
    keys=["C11","C21","C41"] if args.active_only else MATRIX
    verify(args.output,freeze(args.output,args.prepared,keys,args.match),keys)

