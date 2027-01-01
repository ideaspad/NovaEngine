// Exercise the repository's viewer in Node without opening a window or executing
// scripts from the supplied report. The stand-ins do not test browser layout.
"use strict";
const fs=require("node:fs");
const path=require("node:path");
const vm=require("node:vm");
const assert=require("node:assert/strict");
const crypto=require("node:crypto");

const page=fs.readFileSync(process.argv[2],"utf8");
const hash=(value,encoding="hex")=>crypto.createHash("sha256").update(value).digest(encoding);
const source=file=>fs.readFileSync(path.join(__dirname,file),"utf8").replaceAll("\r\n","\n");
const program=source("viewer.js"), sheet=source("viewer.css");
for (const [type,text] of [["script",program],["style",sheet]]) {
  assert(page.includes("<"+type+">"+text+"</"+type+">"),"viewer source differs");
  assert(page.includes(type+"-src 'sha256-"+hash(text,"base64")+"'"),"missing CSP digest");
}
const data=page.split('id="data">')[1].split("</script>")[0];
const runs=JSON.parse(data);
const layout=source("viewer.html").replace("@@CSS_HASH@@",hash(sheet,"base64"))
  .replace("@@JS_HASH@@",hash(program,"base64")).replace("@@CSS@@",()=>sheet)
  .replace("@@JS@@",()=>program).replace("@@DATA@@",()=>data);
const [head,tail]=layout.split("@@PPM@@");
assert(page.startsWith(head)&&page.endsWith(tail),"markup differs from the checked-in viewer");

class Element {
  constructor(tag="div") {
    this.tagName=tag.toUpperCase();
    this.children=[];
    this.parts={};
    this.classList={toggle(){}};
    this.selectedIndex=0;
    this.input="";
  }
  append(...children){this.children.push(...children)}
  replaceChildren(...children){this.children=children}
  cloneNode(){return new Element("article")}
  querySelector(key){return this.parts[key]??=new Element(key)}
  setAttribute(k,v){this[k]=String(v)}
  removeAttribute(k){delete this[k]}
  set value(value){
    if (this.tagName==="SELECT") {
      this.selectedIndex=this.children.findIndex(c=>c.value===value);
      assert.notEqual(this.selectedIndex,-1,value);
    } else this.input=value;
  }
  get value(){return this.tagName==="SELECT"?this.children[this.selectedIndex]?.value:this.input}
  getContext(kind){assert.equal(kind,"2d");return {putImageData:image=>this.drawn=image}}
  showModal(){this.open=true}
  close(){this.open=false}
}
const elements=new Map();
for (const [,tag,id] of source("viewer.html").matchAll(/<(\w+)\b[^>]*\bid="([^"]+)"/g))
  elements.set(id,new Element(tag));
function $(id) {
  assert(elements.has(id),"unknown element "+id);
  return elements.get(id);
}
$("card").content={firstElementChild:new Element("article")};
$("data").textContent=data;
const media=page.slice(head.length,page.length-tail.length);
let length=0;
for (const [block,id,encoded] of media.matchAll(/<script type="application\/x-ppm" id="(ppm-[a-f0-9]{64})">([A-Za-z0-9+/=]+)<\/script>\n/g)) {
  assert(!elements.has(id),"repeated payload");
  elements.set(id,{textContent:encoded});
  length+=block.length;
}
assert.equal(length,media.length,"unexpected content between the template sections");
const handlers={};
const document={
  getElementById:$,createElement:tag=>new Element(tag),
  addEventListener:(key,fn)=>{handlers[key]=fn}
};
class ImageData {
  constructor(width,height){
    this.width=width;this.height=height;
    this.data=new Uint8ClampedArray(width*height*4);
  }
}
let urlNumber=0;
const blobs=new Map();
const URL={
  createObjectURL(blob){const key=String(++urlNumber);blobs.set(key,blob);return key},
  revokeObjectURL(key){blobs.delete(key)}
};
const context=vm.createContext({document,ImageData,URL,crypto:crypto.webcrypto,
                                atob,Blob,Response,DecompressionStream});
const buttons=()=>$("steps").children.filter(item=>item.tagName==="BUTTON");
const stats={observations:0,images:0,priorImages:0,withoutImage:0,pairs:0,filters:0};

async function check(row) {
  const {frame,run}=row;
  const [card]=$("cards").children;
  const part=key=>card.querySelector(key);
  assert.equal($("error").textContent,"");
  assert.equal(card["data-state"],frame.status);
  assert.equal(part("h2").textContent,frame.title||frame.name);
  assert.deepEqual(JSON.parse(part("pre").textContent).frame,frame);
  stats.observations++;
  const pixels=frame.file?frame:run.frames.find(f=>f.name===frame.visible);
  if (!pixels) {
    assert(part(".empty").hidden===false&&part(".image").hidden&&part("a").hidden);
    assert.equal(blobs.size,0);
    stats.withoutImage++;
    return;
  }
  if (!frame.file) {
    assert(part(".condition").textContent.includes(pixels.title||pixels.name));
    stats.priorImages++;
  }
  const link=part("a");
  assert.equal(blobs.size,1);
  assert.equal(link.download,pixels.file);
  const raw=Buffer.from(await blobs.get(link.href).arrayBuffer());
  assert.equal(hash(raw),pixels.screen);
  const {width,height,data}=part("canvas").drawn;
  assert.deepEqual([width,height],pixels.size);
  const header=Buffer.from("P6\n"+width+" "+height+"\n255\n");
  assert(raw.subarray(0,header.length).equals(header));
  assert.equal(raw.length,header.length+width*height*3);
  for (let a=header.length,b=0;a<raw.length;a+=3,b+=4) {
    if (raw[a]!==data[b]||raw[a+1]!==data[b+1]||raw[a+2]!==data[b+2]||data[b+3]!==255)
      throw Error("canvas RGB mismatch at "+pixels.file);
  }
  part(".image").onclick();
  assert($("zoom").open);
  assert.equal($("full").drawn,part("canvas").drawn);
  $("close").onclick();
  assert(!$("zoom").open);
  stats.images++;
}

async function main() {
  await vm.runInContext(program,context,{filename:"viewer.js"});
  for (const game of $("games").children) {
    await game.onclick();
    const group=runs.filter(r=>r.game===game.textContent);
    const rows=group.flatMap(run=>run.frames.map(frame=>({run,frame})));
    const list=buttons();
    assert.equal(list.length,rows.length);
    const initial=rows.findIndex(r=>r.run.focus===r.frame.name);
    assert.equal(list[Math.max(0,initial)]["aria-pressed"],"true");
    for (const [i,row] of rows.entries()) {
      await list[i].onclick();
      await check(row);
      if (row.frame.visible||row.frame.compare) {
        await $("pair").onclick();
        assert.equal($("cards").children.length,2);
        await $("pin").onclick();
        stats.pairs++;
      }
    }
    if (list.length>1) {
      await list[0].onclick();
      await $("pin").onclick();
      await $("next").onclick();
      assert.equal($("cards").children.length,2);
      assert.equal($("error").textContent,"");
      const [a,b]=$("cards").children;
      if (!a.querySelector(".image").hidden&&!b.querySelector(".image").hidden) {
        a.querySelector(".image").onclick();
        const move=key=>handlers.keydown({target:$("zoom"),key,preventDefault(){}});
        move("ArrowRight");
        assert.equal($("full").drawn,b.querySelector("canvas").drawn);
        move("ArrowLeft");
        assert.equal($("full").drawn,a.querySelector("canvas").drawn);
        $("close").onclick();
      }
      await $("pin").onclick();
      await Promise.all([list[0].onclick(),list[1].onclick()]);
      assert.equal(list[1]["aria-pressed"],"true");
      assert.equal($("error").textContent,"");
      stats.pairs++;
    }
    for (const [id,match] of [
      ["session",(r,v)=>r.run===runs[Number(v)]],
      ["viewport",(r,v)=>r.frame.size.join(" × ")===v],
      ["status",(r,v)=>v==="agent"?Boolean(r.frame.agent):r.frame.status===v]
    ]) {
      for (const option of $(id).children.slice(1)) {
        $(id).value=option.value;
        await $(id).onchange();
        assert.equal(buttons().length,rows.filter(r=>match(r,option.value)).length,id);
        assert.equal($("error").textContent,"");
        stats.filters++;
      }
      await $("reset").onclick();
    }
    $("query").value="no-such-frame-"+hash(data);
    await $("query").oninput();
    assert.equal(buttons().length,0);
    assert.equal(blobs.size,0);
    await $("reset").onclick();
  }
  console.log(JSON.stringify({ok:true,method:"Node DOM stand-ins",pageSha256:hash(page),...stats}));
}
main().catch(error=>{console.error(error);process.exitCode=1});
