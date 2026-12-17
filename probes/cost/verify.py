"""COST-01..03. Measure actual frozen joined shells using separate Chrome profiles."""
import gzip
import json
import math
from pathlib import Path
import statistics
import sys

import brotli

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"combined"))
from verify import MATRIX, browser, check, options, sealed, sha, write


def packages(folder,seal):
    sizes=json.loads((folder/"sizes.json").read_bytes())
    check(set(sizes)==set(seal["files"])-{"chrome.cjs"},"incomplete or extra cost input")
    for name,row in sizes.items():
        data=(folder/"shell"/name).read_bytes()
        check(seal["files"][name]==sha(data)==row["sha256"] and row["raw"]==len(data), name)
        for ext,unpack in (("br",brotli.decompress),("gzip",gzip.decompress)):
            packed=(folder/"compressed"/(name+(".br" if ext=="br" else ".gz"))).read_bytes()
            check(row[ext]==len(packed) and unpack(packed)==data,"broken compression "+name)
    check({k for k in sizes if k.endswith(".wasm")}=={k+".wasm" for k in MATRIX},"unattributed wasm")
    table={}
    for k in MATRIX:
        files=[k+".wasm",k+".js","index.html","host_bridge.js","play.js","lock.json","A.json"]
        if k[1]=="1":
            files.append("A.das")
        if k[1] in "34":
            files.append("A.nvprog")
        requests=json.loads((folder/k/"raw.json").read_bytes())["initialRequests"]
        check(len(files)==len(set(files)) and sorted(files)==sorted(requests),(k,requests))
        wasm=sizes[files[0]]["br"]
        table[k]=dict(files=files,wasm=wasm,glue=sizes[files[1]]["br"],
                      initial=sum(sizes[f]["br"] for f in files),
                      wasmDifference=wasm-1200000,withinReference=wasm<=1200000)
    for k,t in table.items():
        # Matched-pair deltas. Compression and elimination are not additive.
        t["vsCore"]=t["wasm"]-table["C00"]["wasm"]
        if k.endswith("1"):
            t["uiDelta"]=t["wasm"]-table[k[:2]+"0"]["wasm"]
        t["scriptDelta"]=t["wasm"]-table["C0"+k[-1]]["wasm"]
    return dict(table=table,perFile=sizes)


def stats(values):
    return {"n":len(values),"min":min(values),"median":statistics.median(values),
            "p95":sorted(values)[math.ceil(.95*len(values))-1],"max":max(values)}


def resident(directory, data, raw):
    series=json.loads((directory/"rss.json").read_bytes())
    baseline=[p for p in series if raw["preEngineEpoch"]<=p["epoch"]<raw["preEngineEpoch"]+300]
    start=data["origin"]+data["memory"][0]["ms"]
    end=data["origin"]+data["memory"][-1]["ms"]
    idle=[p for p in series if start<=p["epoch"]<=end]
    if not baseline or not idle:
        return {"status":"Unavailable"}
    base=baseline[-1]["rss"]
    peak=max(p["rss"] for p in idle)
    return dict(status="Chrome process tree RSS, shared pages may repeat",baseline=base,
                maxBytes=peak,delta=peak-base,samples=len(idle),difference=peak-base-40000000,
                intervalsMs=stats([b["epoch"]-a["epoch"] for a,b in zip(idle,idle[1:])]) if len(idle)>1 else None)


def measure(out,joined):
    seal=sealed(joined)
    site=joined/"shell"
    package=packages(joined,seal)
    write(out/"packages.json",package)
    summary={"seal":sha((joined/"seal.json").read_bytes()),"physicalWechat":"unverified","variants":{}}
    failures=[]
    for key in ("C11","C41"):
        record=summary["variants"][key]={"rounds":[]}
        for trial in range(1,21):
            name=f"{key}-cold-{trial:02d}"
            try:
                raw=browser(out/name,site,dict(key=key))
                ms=raw["processToFeedbackMs"]
                record["rounds"].append(dict(name=name,ms=ms,difference=ms-1500,
                    withinReference=ms<1500,navigation=raw["result"]["timing"]["visible"]))
            except Exception as exc:
                record["rounds"].append(dict(name=name,error=str(exc),withinReference=False))
                failures.append(name)
            write(out/"summary.json",summary)
        success=[row for row in record["rounds"] if "ms" in row]
        record["cold"]={"n":20,"completed":len(success),
                        "under1500":sum(row["withinReference"] for row in success)}
        if success:
            record["cold"]["process"]=stats([row["ms"] for row in success])
            record["cold"]["navigation"]=stats([row["navigation"] for row in success])
        empty=out/(key+"-empty")
        raw=browser(empty,site,dict(key=key,empty=True))
        data=raw["result"]
        check(data["emptyMs"]>=30000 and len(data["memory"])>2,"short empty trace")
        record["idle"]=dict(duration=data["emptyMs"],samples=len(data["memory"]),
            rss=resident(empty,data,raw),js=stats([m["jsUsed"] for m in data["memory"]]),
            wasm=stats([m["wasm"] for m in data["memory"]]))
        raw=browser(out/(key+"-draw"),site,dict(key=key,draw=True))
        check([d["count"] for d in raw["result"]["draws"]]==[1000,5000,20000],"load gap")
        record["draw"]={}
        for batch in raw["result"]["draws"]:
            samples=[s for s in batch["samples"] if not s["warmup"]]
            check(len(samples)==30,"short load trace")
            record["draw"][batch["count"]]={metric:stats([s[metric] for s in samples]) for metric in ("cpu","sync")}
        write(out/"summary.json",summary)
    check(sealed(joined)==seal,"seal drift")
    check(not failures,failures)


if __name__=="__main__":
    args=options("cost")
    measure(args.output,args.joined)
