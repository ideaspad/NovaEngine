"""SWAP-01..04. Apply only data to a pre-existing signed-off A-only byte inventory."""
import json
from pathlib import Path
import sys
import time

HERE=Path(__file__).resolve().parent
sys.path.insert(0,str(HERE.parents[0]/"combined"))
from verify import browser,check,hashes,options,sealed,sha,write

FIRST_SEAL="fd1bc7c99f41c14e0354849f922c84e9aeda052d5debcfa1d0ec57a4eb783621"


def publish(out,joined,seal):
    script=HERE/"relay.das"
    stamp=script.stat().st_mtime_ns
    parent=sha((joined/"seal.json").read_bytes())
    first=parent==FIRST_SEAL
    if first:
        check(stamp>seal["sealed_ns"],"script predates the first playable seal")
    lock=json.loads((joined/"shell/lock.json").read_bytes())
    folder=out/"bundle"
    folder.mkdir()
    source=script.read_bytes()
    check(sha(source)!=lock["a"],"same program")
    (folder/"B.das").write_bytes(source)
    manifest=dict(binding=lock["binding"],hash=sha(source),button="合拍",
                  views=["节拍 %d","等待","合奏成功 %d","错过节拍 %d"],parent=parent,packed_ns=time.time_ns())
    def fresh(m):
        return m["parent"]==parent and m["packed_ns"]>seal["sealed_ns"]
    check(fresh(manifest) and not fresh(manifest|{"packed_ns":seal["sealed_ns"]-1}),"stale package admitted")
    write(folder/"B.json",manifest)
    write(out/"timeline.json",dict(seal=parent,sealed_ns=seal["sealed_ns"],source_mtime_ns=stamp,
        packed_ns=manifest["packed_ns"],firstSeal=first,staleRejected=True,files=hashes(folder)))
    return folder


def step(label, tick=None, clicks=0, **expect):
    return dict(label=label,tick=tick,clicks=clicks,expect=expect)


def load(label,game,fault="",rc=0,**expected):
    if not rc:
        expected=dict(score=0,x=360,y=640,tick=0,actions=0,total=0,slot=0,counter=0,view=0,**expected)
    return dict(label=label,load=game,fault=fault,rc=rc,expect=expected)


def scenarios():
    dynamic=[
        load("bad checksum","B","corrupt",-66,score=10,x=376),
        step("A after corrupt",2,1,score=20,x=392,events=1,total=2),
        load("bad binding","B","binding",-65,score=20,x=392),
        step("A after binding",3,1,score=30,x=408,events=1,total=3),
        load("invalid source","B","compile",-11,score=30,x=408),
        step("A wins",4,1,score=40,x=424,view=1,events=1,total=4),
        load("restart A","A"),step("A loses",120,view=2,score=0),
        load("A trace","A"),step("A 10",10,1,score=10,x=376),
        step("A 13",13,1,score=20,x=392,total=2),
        load("start B","B",text="节拍 0"),
        step("first feedback",1,text="等待",score=0,x=360,events=0,slot=1)|{"touch":True},
        load("B boundary","B"),step("B 10",10,1,slot=10,score=0,text="等待",x=360),
        step("B 13",13,1,score=25,x=344,events=1,total=1,text="节拍 25"),
        step("B 14",14,1,score=25,x=344,events=0,total=1,slot=14),
        step("B wins",15,1,score=50,x=328,events=1,total=2,view=2),
        load("B expiry","B"),step("set window",10,1,slot=10,score=0),
        step("expired",14,1,slot=14,x=360,score=0,events=0),
        step("new pair",15,1,score=25,x=344,events=1,total=1),
        load("B simultaneous","B"),step("duplicate",10,2,slot=10,actions=2,counter=1,total=0),
        step("clear",14,slot=0,counter=1,text="节拍 0",score=0,x=360),
        step("B loses",48,view=3,score=0,total=0),
        load("B final","B"),step("pending",10,1,slot=10,text="等待"),
        step("queued edge",slot=10,actions=1)|{"queue":True},
        load("back to A","A",text="得分 0"),step("A idle",1,actions=0,events=0,x=360,score=0),
        step("A clean",2,1,score=10,x=376,y=640,slot=0,counter=0,total=1,events=1,actions=1)]
    static=[load("static unknown","B","",-30,x=376,score=10),
            step("static A survives",2,1,score=20,x=392,total=2,events=1)]
    return {"C11":dynamic,"C21":static}


def main(out,joined):
    before=sealed(joined)
    folder=publish(out,joined,before)
    write(out/"before.json",before["files"])
    results={}
    try:
        for key,steps in scenarios().items():
            directory=out/key
            raw=browser(directory,joined/"shell",dict(key=key,steps=steps),folder)
            trace=raw["result"]
            requests=(directory/"requests.txt").read_text().splitlines()
            for path in ("index.html",key+".js",key+".wasm","play.js"):
                check(requests.count(path)==1,"executable reloaded "+path)
            check(all(f["y"]==640 for f in trace["frames"]),"vertical drift")
            samples=json.loads((directory/"rss.json").read_bytes())
            start=trace["origin"]+trace["loads"][1]["start"]
            end=trace["origin"]+trace["memory"][-1]["ms"]
            ticks=[p["rss"] for p in samples if start<=p["epoch"]<=end]
            memory=trace["memory"]+[r[edge] for r in trace["loads"] for edge in ("before","after")]
            results[key]=dict(instances=trace["instances"],touchMs=trace.get("feedbackMs"),
                sampledPeakRss=max(ticks,default=None),rssSamples=len(ticks),
                maxJs=max(m["jsUsed"] for m in memory),maxWasm=max(m["wasm"] for m in memory),
                loads=[r["result"] for r in trace["loads"]],frames=len(trace["frames"]),
                leaks=trace["leaks"],errors=trace["errors"])
            if key=="C11":
                results[key]["firstSuccessfulLoadMs"]=next(r["ms"] for r in trace["loads"]
                                                            if r["name"]=="B" and r["result"]==0)
    finally:
        write(out/"after.json",hashes(joined/"shell"))
        check(before==sealed(joined),"shell was modified")
    write(out/"swap.json",results)


if __name__=="__main__":
    args=options("swap")
    main(args.output,args.joined)
