"""Reproduce 639675f's IndexedDB startup failure with Nova's RFPORT-04 test issuer.
Use an isolated .NET 10 browser-wasm kit as in tests/refactor/targets/web/README.md.
A zero exit means the fault was reproduced. No real storage quota is exhausted.
"""
import argparse, json, secrets, subprocess, sys, tempfile
from contextlib import ExitStack
from pathlib import Path
from queue import Queue

PAGE = rb"""<!doctype html><base href="/"><pre id="status"></pre><script type="module">
import {download,openStore} from "/store.js";
const [token,pin] = location.hash.slice(1).split(".");
const send = (event,data) => fetch("/control/"+token,{method:"POST",body:JSON.stringify({event,...data})});
const app = async rt => (await rt.getAssemblyExports(rt.getConfig().mainAssemblyName)).WebProbe.App;
const view = s => ({generation:s?.generation ?? 0, pending:s?.pending?.id ?? null,
    current:s?.current?.id ?? null, attempt:s?.attempt ?? null, quarantined:s?.quarantined ?? []});
async function readback() {
    const req = indexedDB.open("nova-activation",1);
    const db = await new Promise((ok,no) => {req.onsuccess=()=>ok(req.result);req.onerror=no;});
    const tx = db.transaction("launch"), get = tx.objectStore("launch").get("state");
    await new Promise((ok,no) => {tx.oncomplete=ok;tx.onabort=no;});
    db.close();
    return view(get.result);
}
async function child() {
    const put = IDBObjectStore.prototype.put;
    globalThis.writes = [];
    IDBObjectStore.prototype.put = function(value,key) {
        const request = put.call(this,value,key);
        if (this.name === "launch" && key === "state") {
            const tx = this.transaction, record = view(value);
            writes.push(record);
            tx.addEventListener("complete",()=>record.outcome="committed");
            tx.addEventListener("abort",()=>{
                record.outcome="aborted";
                record.txError=tx.error?.name ?? null;
            });
            if (opener.inject && value.attempt) {
                opener.inject=false;
                request.addEventListener("success",()=>{record.putSucceeded=true;tx.abort();});
            }
        }
        return request;
    };
    addEventListener("unhandledrejection",async e=>{
        // Ask the managed host directly whether a rule is live after the failure.
        let frameProbe;
        try { frameProbe=(await app(getDotnetRuntime(0))).Frame("[9,10,11,12]"); }
        catch (err) { frameProbe=String(err); }
        opener.postMessage({exception:String(e.reason),stack:e.reason?.stack,frameProbe},location.origin);
    });
    await import("/boot.js");
}
async function main() {
    await navigator.serviceWorker.register("/worker.js?pin="+pin);
    await navigator.serviceWorker.ready;
    const {dotnet}=await import("/_framework/dotnet.js");
    const rt=await dotnet.create();
    if (await rt.runMain(rt.getConfig().mainAssemblyName,[]) !== 0) throw Error("runtime");
    const api=await openStore(await app(rt));
    async function launch(label,inject=false,confirm=false) {
        globalThis.inject=inject;
        const before=await readback();
        const tab=open(location.href+".rival","_blank");
        if (!tab) throw Error("missing test child");
        const receipt=await new Promise((ok,no)=>{
            const timer=setTimeout(()=>no(Error("timeout "+label)),30000);
            function receive(e) {
                if(e.origin!==location.origin || e.source!==tab) return;
                clearTimeout(timer);
                removeEventListener("message",receive);
                ok(e.data);
            }
            addEventListener("message",receive);
        });
        const writes=structuredClone(tab.writes);
        tab.close();
        const after=await readback();
        if (confirm) {
            const {id,generation,attempt}=receipt;
            await api.confirm({id,generation,attempt,frame:receipt.result.frame});
        }
        await send(label,{before,writes,receipt,after,confirmed:confirm?await readback():null});
    }
    await launch("first"); // The test issuer builds B only after validating this A receipt.
    const packet=await download("packages/B"), bad=structuredClone(packet);
    bad.signature[0]^=1;
    let rejection=null;
    try { await api.stage(bad); } catch(e) { rejection=e.message; }
    const staged=await api.stage(packet);
    await send("staged",{staged,rejection,ua:navigator.userAgent});
    await launch("abort",true);
    await launch("next");
    await launch("unconfirmed");
    await api.stage(await download("packages/B2"));
    await api.replaceHelper("pending",null);
    await launch("missing");
    await api.stage(await download("packages/B3"));
    await launch("confirm",false,true);
    await launch("restart");
}
try { if(opener) await child(); else await main(); }
catch(e) { await send("error",{error:String(e.stack || e)}); }
</script>"""

def capture(a, client, issuer):
    token, events, rows = secrets.token_hex(16), Queue(), {}
    class Host(handler(client,token,events)):
        def do_GET(self):
            if self.path == "/control/idb.html" and self.headers.get("Host")==f"127.0.0.1:{self.server.server_port}":
                return self.reply(200,PAGE,"text/html")
            return super().do_GET()

    flags = [*AUTOMATIC,"--headless=new","--disable-sync","--disable-component-update",
             "--no-proxy-server","--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1"]
    with tempfile.TemporaryDirectory(dir=a.out,prefix="profile-") as profile, ExitStack() as stack:
        log=stack.enter_context((a.out/"browser.log").open("xb"))
        # Close the server first to drain any idle browser connections.
        with serving(a.port,Host) as port:
            url=f"http://127.0.0.1:{port}/control/idb.html#{token}.{client.pin}"
            cmd=[a.chrome,*flags,f"--user-data-dir={profile}",url]
            process=stack.enter_context(subprocess.Popen(cmd,cwd=a.out,env=client.env,stdout=log,stderr=log))
            stack.callback(process.terminate)
            for label in ("first","staged","abort","next","unconfirmed","missing","confirm","restart"):
                row,done=events.get(timeout=120)
                try:
                    client.record("browser",report=row)
                    require(row["event"]==label, str(row))
                    rows[label]=row
                    if label=="first":
                        check_frame(row["receipt"]["result"],client.manifests["A"],1)
                        client.updates(issuer)
                    print(label, row.get("receipt",{}).get("version"),flush=True)
                finally:
                    done.set()
    result=dict(scope="Headless Chrome, original RFPORT-04 host, deliberate IndexedDB abort, no quota or offline test.",
                flags=flags,profileRemoved=not Path(profile).exists(),script=digest(Path(__file__)),browser=digest(a.chrome),
                site=client.pin, manifests=client.manifests, events=digest(a.out/"events.jsonl"), inputs=client.inputs, rows=rows)
    path=a.out/"result.json"
    path.write_text(json.dumps(result,indent=2)+"\n",encoding="utf-8")
    fault=rows["abort"]
    write,=fault["writes"]
    require(rows["staged"]["rejection"]=="signature","negative signature control")
    require(result["profileRemoved"] and write["attempt"] and write["pending"]==fault["before"]["pending"]
            and write["generation"]==fault["before"]["generation"]+1, "profile or selected transaction")
    require(write["putSucceeded"] and write["outcome"]=="aborted" and write["txError"] is None,"abort")
    require(fault["before"]==fault["after"]==rows["next"]["before"] and not fault["after"]["attempt"]
            and fault["after"]["pending"]==rows["staged"]["staged"]["id"]==rows["next"]["receipt"]["id"],"rollback")
    require("not_started" in fault["receipt"]["frameProbe"] and "stack" in fault["receipt"]["exception"],"failed launch")
    require(rows["next"]["after"]["attempt"]==rows["next"]["receipt"]["attempt"]
            and rows["next"]["after"]["attempt"]!=write["attempt"],"new attempt")
    require(rows["unconfirmed"]["receipt"]["reason"]=="unconfirmed" and
            rows["missing"]["receipt"]["reason"]=="missing_dependency","fallback")
    require(rows["confirm"]["confirmed"]==rows["restart"]["after"],"confirmed selection")
    instances=set()
    for label,name in (("first","A"),("next","B"),("unconfirmed","A"),("missing","A"),("confirm","B3"),("restart","B3")):
        receipt=rows[label]["receipt"]
        require(receipt["version"]==name and receipt["site"]==client.pin,"selection")
        check_frame(receipt["result"],client.manifests[name],1)
        instances.add(receipt["result"]["instance"])
    require(len(instances)==6 and snapshot(client.install)==client.frozen,"instances or changed installation")
    require(all(digest(a.root/k)==v for k,v in client.inputs.items()),"input changed")
    print("Reproduced",digest(path))

if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    for key in ("root","kit","chrome","out"):
        parser.add_argument("--"+key,required=True,type=lambda s:Path(s).resolve())
    parser.add_argument("--port",type=int,default=0)
    args=parser.parse_args()
    sys.path.insert(0,str(args.root/"tests/refactor/targets/web"))
    from run import AUTOMATIC, Client, boot, digest, handler, require, serving, snapshot
    from verify import check_frame
    require(not any(args.out.is_relative_to(p) for p in (args.root,args.kit,args.chrome.parent)),"use external output")
    args.out.mkdir(exist_ok=False)
    with (args.out/"build.log").open("x",encoding="utf-8") as log, (args.out/"stderr.log").open("x",encoding="utf-8") as errors:
        client=Client(args.out,log,errors,args.kit)
        client.env["NuGetAudit"]="false"
        with boot.pipe([client.prepare()],args.out,client.env,errors,1800) as issuer:
            client.client(issuer)
            capture(args,client,issuer)
