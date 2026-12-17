// Isolated loopback harness. One fresh profile and one Chrome process per launch.
const fs = require('node:fs');
const path = require('node:path');
const http = require('node:http');
const {spawn} = require('node:child_process');
const {setTimeout:delay} = require('node:timers/promises');
const [chrome,site,bundles] = process.argv.slice(2);
const config = JSON.parse(fs.readFileSync('plan.json','utf8'));
const profile=path.resolve('profile');
const server=http.createServer((req,res)=>{
  const name=req.url==='/'?'index.html':req.url.slice(1);
  const file=path.join(bundles && !fs.existsSync(path.join(site,name)) ? bundles : site,name);
  if (!/^[\w-]+\.(html|js|json|wasm|nvprog|das)$/.test(name) || !fs.existsSync(file)) {
    res.writeHead(404); res.end(); return;
  }
  const type=({'.html':'text/html','.js':'application/javascript','.wasm':'application/wasm'})[path.extname(file)];
  res.writeHead(200,{'Content-Type':type||'application/octet-stream','Cache-Control':'no-store',
                     'Cross-Origin-Opener-Policy':'same-origin','Cross-Origin-Embedder-Policy':'require-corp'});
  fs.appendFileSync('requests.txt', name+'\n');
  fs.createReadStream(file).pipe(res);
});
let child, ws, start, timer, send, pageSocket;
const output={console:[]};
async function main(){
  await new Promise(resolve=>server.listen(0,'127.0.0.1',resolve));
  const url='http://127.0.0.1:'+server.address().port+'/';
  const flags=['--headless=new','--enable-webgl','--ignore-gpu-blocklist','--enable-precise-memory-info',
    '--disable-background-networking','--no-first-run','--no-default-browser-check','--window-size=800,900',
    '--remote-debugging-port=0','--user-data-dir='+profile,'about:blank'];
  output.flags=flags;
  start=performance.now();
  child=spawn(chrome,flags,{stdio:['ignore','ignore',fs.openSync('chrome.log','w')],windowsHide:true});
  fs.writeFileSync('pid.txt',String(child.pid));
  const active=path.join(profile,'DevToolsActivePort');
  let port;
  while(!port){
    if(child.exitCode!==null) throw Error('Chrome exited '+child.exitCode);
    await delay(10);
    try {
      const lines=fs.readFileSync(active,'utf8').split(/\r?\n/);
      if(lines[1] && /^\d+$/.test(lines[0])) port=lines[0];
    } catch(err) {
      if(!['ENOENT','EBUSY','EPERM'].includes(err.code)) throw err;
    }
  }
  const base='127.0.0.1:'+port;
  let page;
  while(!page) {
    page=(await (await fetch('http://'+base+'/json/list')).json()).find(p=>p.type==='page');
    if(!page) await delay(10);
  }
  pageSocket=page.webSocketDebuggerUrl;
  ws=new WebSocket(pageSocket);
  await new Promise((ok,fail)=>{ws.onopen=ok;ws.onerror=fail;});
  let id=0;
  const callbacks=new Map();
  send=(method,params={})=>new Promise((ok,fail)=>{
    callbacks.set(++id,{ok,fail});
    ws.send(JSON.stringify({id,method,params}));
  });
  let loaded;
  const ready=new Promise(resolve=>{loaded=resolve;});
  ws.onmessage=async msg=>{
    const {id,error,result,method,params}=JSON.parse(msg.data);
    if(id){
      const cb=callbacks.get(id);
      callbacks.delete(id);
      if(error) cb.fail(Error(JSON.stringify(error))); else cb.ok(result);
    } else if(method==='Runtime.bindingCalled'){
      if(params.payload==='touch'){
        await send('Input.dispatchTouchEvent',{type:'touchStart',touchPoints:[{x:180,y:175,id:1}]});
        await send('Input.dispatchTouchEvent',{type:'touchEnd',touchPoints:[]});
      } else if(params.payload==='visible'){
        output.processToFeedbackMs=performance.now()-start;
        output.initialRequests=fs.readFileSync('requests.txt','utf8').trim().split('\n');
      } else if(params.payload==='background'){
        const other=await send('Target.createTarget',{url:'about:blank'});
        await delay(180);
        await send('Page.bringToFront');
        await send('Target.closeTarget',{targetId:other.targetId});
      }
    } else if(method==='Page.loadEventFired') loaded();
    else if(method==='Runtime.consoleAPICalled') output.console.push(params.args.map(x=>x.value||x.description));
    else if(method==='Runtime.exceptionThrown') output.console.push(params.exceptionDetails);
  };
  output.browser=await send('Browser.getVersion');
  await send('Runtime.enable');
  await send('Page.enable');
  await send('Runtime.addBinding',{name:'signal'});
  await send('Emulation.setTouchEmulationEnabled',{enabled:true});
  await send('Page.navigate',{url});
  await ready;
  output.before=await send('Runtime.getHeapUsage');
  output.preEngineEpoch=Date.now();
  if(config.empty || config.steps) {
    fs.writeFileSync('baseline.txt',String(output.preEngineEpoch));
    await delay(350);
  }
  const reply=await send('Runtime.evaluate',{expression:'run('+JSON.stringify(config)+').catch(e=>({error:String(e),stack:e.stack,trace}))',
                                             awaitPromise:true,returnByValue:true});
  if(reply.exceptionDetails) throw Error(JSON.stringify(reply.exceptionDetails));
  output.result=reply.result.value;
  for(const key of ['initialPng','feedbackPng']) {
    if(output.result[key]) {
      fs.writeFileSync(key+'.png',Buffer.from(output.result[key].split(',')[1],'base64'));
      delete output.result[key];
    }
  }
  output.after=await send('Runtime.getHeapUsage');
  if(output.result.error) throw Error(output.result.stack);
  if(!config.empty && !output.processToFeedbackMs) throw Error('no visible frame');
}
const timeout=new Promise((_,reject)=>{timer=setTimeout(()=>reject(Error('Chrome timeout')),100000);});
Promise.race([main(),timeout]).catch(e=>{
  console.error(e,output.console);
  output.failure=String(e);process.exitCode=1;
}).finally(async()=>{
  clearTimeout(timer);
  fs.writeFileSync('raw.json',JSON.stringify(output,null,2));
  if(ws?.readyState===1 && send) {
    ws.send(JSON.stringify({id:999999,method:'Browser.close'}));
    ws.onmessage=null;
    ws.close();
  }
  server.closeAllConnections(); server.close();
  if(child?.exitCode===null) {
    for(let i=0;i<50 && child.exitCode===null;++i) await delay(50);
    if(child.exitCode===null) child.kill();
  }
});
