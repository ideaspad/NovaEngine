'use strict';
// The only program-specific inputs are data. No second page, GL context or WASM instance.
const canvas = document.querySelector('#game');
const now = () => performance.now();
const nextFrame = () => new Promise(resolve => requestAnimationFrame(resolve));
const assert = (ok, message) => { if (!ok) throw Error(message); };
const read = async url => {
  const result = await fetch(url);
  assert(result.ok, url);
  return new Uint8Array(await result.arrayBuffer());
};
const encode = s => new TextEncoder().encode(s);
const decode = b => new TextDecoder('utf8', {fatal:true}).decode(b);
async function digest(bytes) {
  return Array.from(new Uint8Array(await crypto.subtle.digest('SHA-256', bytes)),
                    x => x.toString(16).padStart(2,'0')).join('');
}
const trace = {loads:[], frames:[], errors:[], draws:[], memory:[], timing:{}};
trace.origin=performance.timeOrigin;
trace.visibility=[];
let gl, mod, key, ui, binding, program, generation=0, sequence=0, lastId=0, pending=0, suspended=false;
let touchResolve;
let wake;
document.addEventListener('visibilitychange',()=>{
  suspended=document.hidden;
  if(suspended) pending=0;
  trace.visibility.push({hidden:suspended,ms:now(),blocked:suspended && !route(++sequence)});
  if(!suspended && wake) wake();
});
function memory(stage) {
  const heap = performance.memory;
  return {stage, ms:now(), wasm:mod.HEAPU8.byteLength, foundation:mod._active_bytes(),
          jsUsed:heap?.usedJSHeapSize, jsTotal:heap?.totalJSHeapSize};
}
function checkGL(stage) {
  const err = gl.getError();
  if (err) trace.errors.push({stage,err});
  assert(!err && !gl.isContextLost(), stage+' GL '+err);
}
function pass(bytes, fn) {
  const ptr = mod._malloc(bytes.length+1);
  assert(ptr, 'allocation failed');
  try {
    mod.HEAPU8.set(bytes, ptr);
    mod.HEAPU8[ptr+bytes.length] = 0;
    return fn(ptr,bytes.length);
  } finally { mod._free(ptr); }
}
function state() {
  const [tick,score,x,y,actions,events] = Array.from({length:6},(_,i)=>mod._nova_read(i));
  const raw = mod._source_load ? mod._nova_read(6) : 0;
  const view = raw & 15;
  const title = program.views[view];
  assert(title !== undefined, 'missing view');
  return {tick,score,x,y,actions,events,total:mod._nova_event_count(),generation,view,
          slot:(raw>>>4)&4095, counter:raw>>>16, text:title.replace('%d',score)};
}
function pixel(x,y,w=1,h=1) {
  const data = new Uint8Array(w*h*4);
  gl.readPixels(x,1280-y-h,w,h,gl.RGBA,gl.UNSIGNED_BYTE,data);
  return data;
}
function frame(label) {
  const s=state();
  mod._scene(s.x,s.y);
  if (ui) {
    s.uiDraws = pass(encode(s.text),p=>mod._ui_render(p));
    assert(s.uiDraws >= 2, 'RmlUi draws '+s.uiDraws);
    const region = pixel(180,192,360,72);
    let hash=2166136261, white=0;
    for (let i=0; i<region.length; i+=4) {
      hash=Math.imul(hash^region[i],16777619);
      if(region[i]>210 && region[i+1]>210) ++white;
    }
    assert(white>50,'empty text raster');
    s.ink=white;
    s.hud=hash>>>0;
    const blue=pixel(246,314);
    assert(blue[2]>145 && blue[0]<80, 'button background '+blue);
  }
  const left=pixel(s.x-32,s.y), right=pixel(s.x+31,s.y), outside=pixel(s.x-33,s.y);
  assert(left[1]>190 && right[1]>190 && outside[1]<60, 'sprite bounds '+left+' '+right+' '+outside);
  checkGL(label);
  trace.frames.push({label,ms:now(),...s});
  return s;
}
async function load(name, fault='', empty=false) {
  const start=now();
  const record={name,fault,start,before:memory('before')};
  trace.loads.push(record);
  const bundle=JSON.parse(decode(await read(name+'.json')));
  const source=mod._source_load ? await read(name+'.das') : null;
  if (fault==='corrupt') source[0]^=1;
  if (fault==='binding') bundle.binding='invalid';
  let result=0;
  if (bundle.binding!==binding) result=-65;
  else if (source && await digest(source)!==bundle.hash) result=-66;
  else if (mod._source_load) {
    const bytes = fault==='compile' ? encode('options gen2\ninvalid token !') : source;
    result=pass(bytes,p=>mod._source_load(p));
  } else if (mod._nova_select_program) {
    result=mod._nova_select_program(bundle.hash===programHash ? 0 : -1);
  } else if (mod._nova_restore_load && bundle.hash!==programHash) result=-30;
  else if (mod._nova_restore_load) {
    const blob=await read('A.nvprog');
    if (fault==='envelope') blob[32]^=1;
    result=pass(blob,(p,n)=>mod._nova_restore_load(p,n,0));
    trace.restore={compiler:mod._nova_compiler_entry_count(),source:mod._nova_source_read_count()};
    assert(!trace.restore.compiler && !trace.restore.source, 'reader compiled source');
  }
  if (result===0) {
    assert(mod._nova_reset()===0,'reset');
    program=bundle;
    ++generation;
    pending=0;
    suspended=false;
    if (ui && !empty) assert(pass(encode(program.button),p=>mod._ui_open(p)), 'open HUD');
  }
  Object.assign(record,{result,ms:now()-start,after:memory('after')});
  return result;
}
function route(id,x=360,y=350) {
  if (suspended || id<=lastId) return 0;
  lastId=id;
  const hits=ui ? mod._ui_click(x,y) : 1;
  assert(hits===0 || hits===1,'duplicate UI listener');
  pending+=hits;
  return hits;
}
canvas.addEventListener('pointerdown',e=>{
  const r=canvas.getBoundingClientRect();
  const id=++sequence;
  const hit=route(id,Math.round((e.clientX-r.left)*720/r.width),Math.round((e.clientY-r.top)*1280/r.height));
  const duplicate=route(id);
  if (touchResolve) touchResolve({hit,duplicate,trusted:e.isTrusted,kind:e.pointerType});
});
async function touch() {
  const start=now();
  const event=await new Promise(resolve=>{ touchResolve=resolve; window.signal('touch'); });
  touchResolve=null;
  assert(event.hit===1 && event.duplicate===0 && event.trusted && event.kind==='touch', JSON.stringify(event));
  return {...event,dispatchMs:now()-start};
}
function advance(tick,count=0) {
  assert(!suspended && tick>mod._nova_read(0), 'non-monotonic tick');
  for(let step=mod._nova_read(0)+1;step<=tick;++step) {
    if(step===tick) for(let i=0;i<count;++i) assert(route(++sequence)===1,'replay hit');
    const clicks=pending;
    pending=0;
    assert(mod._nova_step(step,clicks)===0,'tick '+step);
    assert(mod._nova_read(0)===step, 'script tick');
  }
}
let programHash;
async function run(config) {
  key=config.key;
  ui=key.endsWith('1');
  const start=now();
  const contract=JSON.parse(decode(await read('lock.json')));
  binding=contract.binding;
  programHash=contract.a;
  const caps=NovaHostBridge.probeHost({createCanvas:()=>canvas}).capabilities;
  assert(caps.webgl2, 'WebGL2 unavailable');
  gl=canvas.getContext('webgl2');
  trace.device={userAgent:navigator.userAgent,renderer:caps.webglRenderer,version:caps.webglVersion,
                hostApi:caps.hasSystemInfo,wxWasm:caps.wxWebAssembly};
  assert(/Chrome\/158\./.test(navigator.userAgent) && gl instanceof WebGL2RenderingContext,'Chrome 158 required');
  await new Promise((resolve,reject)=>{
    const script=document.createElement('script');
    script.onload=resolve; script.onerror=reject;
    script.src=key+'.js'; document.head.append(script);
  });
  mod=await Nova({canvas});
  const original=mod;
  trace.timing.wasm=now();
  const rc=mod._boot();
  assert(rc===0,'boot '+rc);
  if(ui) assert(mod._ui_init(),'UI services');
  trace.timing.services=now();
  assert(await load('A','',config.empty)===0,'A load');
  trace.timing.world=now();
  assert(mod._active_bytes()>0, 'Foundation allocation missing');
  trace.memory.push(memory('start'));
  if (config.empty) {
    const begin=now();
    do {
      await new Promise(r=>setTimeout(r,250));
      trace.memory.push(memory('idle'));
    } while(now()-begin<30000);
    trace.emptyMs=now()-begin;
  } else {
    const first=frame('initial');
    if(config.join && ui) trace.initialPng=canvas.toDataURL();
    assert(first.x===360 && first.y===640 && !first.score && !first.actions && !first.tick,'initial');
    trace.timing.first=now();
    await nextFrame();
    if(ui) assert(route(++sequence,12,12)===0,'miss accepted');
    trace.touch=await touch();
    advance(1);
    const score=frame('feedback');
    if(config.join && ui) trace.feedbackPng=canvas.toDataURL();
    assert(score.score===10 && score.events===1 && score.total===1 && score.actions===1 &&
           score.x===376 && score.y===640 && score.text==='得分 10' && (!ui || score.hud!==first.hud),'feedback');
    await nextFrame(); await nextFrame();
    trace.timing.visible=now();
    trace.timing.fromEntry=now()-start;
    window.signal('visible');
    if(config.join) {
      assert(route(++sequence)===1,'queue');
      await new Promise((resolve,reject)=>{
        const timeout=setTimeout(()=>reject(Error('no foreground transition')),8000);
        wake=()=>{clearTimeout(timeout); resolve();};
        window.signal('background');
      });
      assert(trace.visibility.some(e=>e.hidden && e.blocked),'inactive input');
      advance(2);
      const resumed=frame('resumed');
      assert(resumed.score===10 && !resumed.events && resumed.actions===1,'stale input');
      assert(!mod._nova_reset(),'restart');
      const reset=frame('restart');
      assert(!reset.score && !reset.actions && !reset.tick && reset.x===360 && reset.y===640,'restart leaks');
      if(mod._nova_restore_load) {
        assert(await load('A','envelope')===-65,'restore binding check');
        advance(1,1); assert(frame('after-bad-binding').score===10, 'reader lost A');
      }
    }
    for(const item of config.steps||[]) {
      if(item.load) {
        const before=JSON.stringify(state());
        const result=await load(item.load,item.fault);
        assert(result===item.rc, 'reload '+item.load+' '+result);
        if(result) assert(JSON.stringify(state())===before,'failed reload changed world');
      }
      if(item.queue) route(++sequence);
      if(item.touch) {
        trace.feedbackStart=now(); trace.secondTouch=await touch();
      }
      if(item.tick) advance(item.tick,item.clicks);
      const current=frame(item.label);
      if(item.touch) {
        await nextFrame(); await nextFrame();
        trace.feedbackMs=now()-trace.feedbackStart;
      }
      for(const [k,v] of Object.entries(item.expect||{})) assert(current[k]===v,item.label+' '+JSON.stringify(current));
      trace.memory.push(memory(item.label));
    }
    if(config.draw) await drawCost();
  }
  assert(mod===original && gl===canvas.getContext('webgl2') && performance.getEntriesByType('navigation').length===1,
         'instance changed');
  trace.instances=1;
  trace.memory.push(memory('end'));
  assert(!mod._nova_shutdown(),'shutdown');
  if(ui) assert(mod._ui_close()===0,'Rml geometry leaks');
  checkGL('shutdown');
  trace.leaks=mod._release_graphics();
  assert(trace.leaks===0,'Foundation leak');
  return trace;
}
async function drawCost() {
  for(const count of [1000,5000,20000]) {
    const samples=[];
    for(let i=0;i<35;++i) {
      await nextFrame();
      const start=now();
      assert(!mod._batch(count,i),'batch');
      const submitted=now();
      const p=pixel(i+1,i+1);
      const end=now();
      checkGL('batch');
      assert(p[1]>190,'sprite readback');
      samples.push({warmup:i<5,cpu:submitted-start,sync:end-start});
    }
    trace.draws.push({count,samples});
  }
}
