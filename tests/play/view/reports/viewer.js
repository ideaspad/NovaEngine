"use strict";

const $=id=>document.getElementById(id);
const runs=JSON.parse($("data").textContent);
const states={presented:"已呈现",readback:"仅 GPU 读回",failed:"展示失败",rejected:"请求被拒"};
const labels={
  frame:"帧号",completion:"完成值",presented:"呈现",readback:"读回",submitted:"提交",drawCalls:"绘制调用",
  records:"绘制记录",active:"当前对象",scene:"场景",source:"来源",asset:"资产",action:"动作",status:"状态",
  layer:"层级",placement:"放置",target:"目标",field:"字段",value:"值",before:"修改前",after:"修改后",
  path:"字段路径",file:"文件",width:"宽度",pixelWidth:"像素宽度",height:"高度",clicked:"点击目标",
  clicks:"触发次数",held:"按住目标",consumed:"已消费",lines:"行数",reason:"原因",code:"诊断",generation:"代次"
};
const rows=[];
const lookups=runs.map((run,runId)=>{
  const byName=new Map();
  run.frames.forEach((frame,pos)=>{
    const row={id:rows.length,run,runId,frame,pos,size:frame.size.join(" × ")};
    row.search=JSON.stringify(frame).toLowerCase();
    byName.set(frame.name,row);
    rows.push(row);
  });
  return byName;
});
const games=[...new Set(runs.map(run=>run.game))];
const el=(tag,text,style)=>{
  const element=document.createElement(tag);
  if (text!==undefined) element.textContent=text;
  if (style) element.className=style;
  return element;
};
const related=(row,key)=>lookups[row.runId].get(row.frame[key]);
const nameOf=row=>row.frame.title||row.frame.name;
const section=row=>[row.run.title,row.run.profile].filter(Boolean).join(" · ");
const pressed=(node,value)=>node.setAttribute("aria-pressed",Boolean(value));
function choices(select,options) {
  select.replaceChildren();
  for (const [value,title] of options) {
    const item=el("option",title);
    item.value=String(value);
    select.append(item);
  }
  select.selectedIndex=0;
}
function summaries() {
  const counts=Object.keys(states).map(key=>[states[key],rows.filter(r=>r.frame.status===key).length]);
  for (const [title,n] of [["运行组",runs.length],...counts,["Agent 记录",rows.filter(r=>r.frame.agent).length]]) {
    if (!n) continue;
    const item=el("small");
    item.append(el("b",n),title);
    $("stats").append(item);
  }
}

// Keep pixel payloads outside the JSON. Decode only frames currently on screen.
async function decode(frame) {
  if (!globalThis.DecompressionStream) throw Error("浏览器缺少 DecompressionStream 解压支持");
  const encoded=$("ppm-"+frame.screen).textContent;
  const compressed=Uint8Array.fromBase64?Uint8Array.fromBase64(encoded):
    Uint8Array.from(atob(encoded),s=>s.charCodeAt(0));
  const stream=new Blob([compressed]).stream().pipeThrough(new DecompressionStream("deflate"));
  const raw=new Uint8Array(await new Response(stream).arrayBuffer());
  const [width,height]=frame.size,header="P6\n"+width+" "+height+"\n255\n";
  if (raw.length!==header.length+width*height*3||
      String.fromCharCode(...raw.subarray(0,header.length))!==header) throw Error("P6 文件头或尺寸不符");
  if (globalThis.crypto?.subtle) {
    const hash=new Uint8Array(await crypto.subtle.digest("SHA-256",raw));
    if (Array.from(hash,value=>value.toString(16).padStart(2,"0")).join("")!==frame.screen)
      throw Error("嵌入原件摘要不符");
  }
  const image=new ImageData(width,height);
  for (let src=header.length,dst=0;src<raw.length;src+=3,dst+=4) {
    image.data[dst]=raw[src];
    image.data[dst+1]=raw[src+1];
    image.data[dst+2]=raw[src+2];
    image.data[dst+3]=255;
  }
  return {image,raw};
}
function paint(canvas,image) {
  canvas.width=image.width;
  canvas.height=image.height;
  canvas.getContext("2d").putImageData(image,0,0);
}

// A short, plain-text projection keeps pixel evidence and facts together.
// Full values and unrecognized fields remain available in the disclosure.
function brief(value) {
  if (value===null||value===undefined) return "";
  if (typeof value==="boolean") return value?"是":"否";
  if (Array.isArray(value)) {
    if (value.some(v=>v!==null&&typeof v==="object")) return "";
    value=value.join(" · ");
  }
  if (typeof value==="object") return "";
  return String(value).slice(0,140)+(String(value).length>140?"…":"");
}
function flatten(data,prefix="",depth=0) {
  const values=[];
  if (data==null||depth>2) return values;
  if (typeof data!=="object") return [["记录",brief(data)]];
  for (const [key,value] of Object.entries(data)) {
    const label=prefix+(Object.hasOwn(labels,key)?labels[key]:key);
    const text=brief(value);
    if (text) values.push([label,text]);
    else if (value&&typeof value==="object") values.push(...flatten(value,label+" · ",depth+1));
  }
  return values;
}
function group(box,title,pairs,count=6) {
  if (!pairs.length) return;
  const list=el("dl");
  for (const [label,value] of pairs.slice(0,count)) {
    const line=el("div");
    line.append(el("dt",label),el("dd",value));
    list.append(line);
  }
  box.append(el("h3",title),list);
}
function observations(box,row) {
  const {run,frame:f}=row;
  const direct=[...flatten(f.facts),...flatten(f.fields)];
  const inputs=[];
  if (Array.isArray(f.mouse)&&f.mouse.length===3) {
    const [kind,x,y]=f.mouse;
    inputs.push(["鼠标",(kind==="down"?"按下":kind==="up"?"松开":kind)+" ("+x+", "+y+")"]);
  } else inputs.push(...flatten(f.mouse));
  if (f.rejected) group(box,"拒绝原因",flatten(f.rejected));
  group(box,"这一帧",[...inputs,...direct],8);
  if (f.agent) group(box,"Agent · 来源与操作",flatten(f.agent));
  const view=flatten(f.view).filter(([key])=>!["revision","catalog"].includes(key));
  group(box,"运行观测",view,direct.length?3:7);
  group(box,"提交回执",flatten(f.receipt),5);
  group(box,"本次运行",[...flatten(run.facts),...flatten(run.fields)],4);
  if (!box.children.length) group(box,"记录来源",[["清单摘录",run.sha256.slice(0,16)],["帧名",f.name]]);
}

let game=games[0], current, pinned, selected=[], cards=[], version=0;
function card(row,index,dual) {
  const shell=$("card").content.firstElementChild.cloneNode(true);
  const find=selector=>shell.querySelector(selector);
  const {frame:f,run}=row;
  const previous=related(row,"visible");
  const pixels=f.file?row:previous;
  const prefix=dual?(index?"B　":"A　"):"";
  const title=prefix+nameOf(row);
  shell.setAttribute("data-state",f.status);
  find(".origin").textContent=section(row)+"　·　第 "+(row.pos+1)+" / "+run.frames.length+" 条";
  find("h2").textContent=title;
  find(".badge").textContent=states[f.status];
  const warning=run.closed===false||run.exit?"此运行未正常结束。":"";
  find(".note").textContent=[warning,run.note,f.note].filter(Boolean).join("\n");
  observations(find(".facts"),row);
  const {frames,...metadata}=run;
  const details={run:metadata,frame:f};
  if (previous) details.visibleOrigin={name:previous.frame.name,file:previous.frame.file,
                                      screen:previous.frame.screen,size:previous.frame.size};
  find("pre").textContent=JSON.stringify(details,null,2);
  const condition=find(".condition");
  if (f.status==="failed"||f.status==="rejected") {
    condition.hidden=false;
    condition.textContent=f.file?"下图为事件发生时的采集画面。":
      previous?"本条未采图。下图取自先前确认帧「"+nameOf(previous)+"」。":"本条未采图。";
    if (previous&&f.file) condition.textContent+=" 当时仍显示「"+nameOf(previous)+"」。";
    if (previous&&!f.file&&row.size!==previous.size) condition.textContent+=" 本次请求尺寸为 "+row.size+"。";
  }
  const button=find(".image"),canvas=find("canvas"),link=find("a");
  link.hidden=true;
  button.disabled=true;
  button.hidden=!pixels;
  find(".empty").hidden=Boolean(pixels);
  const entry={row,pixels,link,button,canvas,title};
  if (pixels) {
    const p=pixels.frame;
    [canvas.width,canvas.height]=p.size;
    entry.title=prefix+nameOf(pixels)+" · "+pixels.size;
    button.setAttribute("aria-label","查看原始尺寸　"+entry.title);
    button.onclick=()=>zoom(index);
    find(".size").textContent=p.file+"　·　"+pixels.size;
  } else find(".size").textContent="记录视口　"+row.size;
  $("cards").append(shell);
  return entry;
}
function zoom(i) {
  const entry=cards[i];
  if (!entry?.image) return;
  paint($("full"),entry.image);
  $("fullTitle").textContent=entry.title;
  ["showA","showB"].forEach((id,j)=>{
    $(id).hidden=cards.length<2;
    $(id).disabled=!cards[j]?.image;
    pressed($(id),i===j);
  });
  if (!$("zoom").open) $("zoom").showModal();
}
async function show(row) {
  const revision=++version;
  if (current?.button) pressed(current.button,false);
  current=row;
  $("error").textContent="";
  $("notice").textContent="";
  for (const prior of cards) if (prior.link.href) URL.revokeObjectURL(prior.link.href);
  $("cards").replaceChildren();
  cards=[];
  const pos=selected.indexOf(row);
  $("index").textContent=(pos+1)+" / "+selected.length;
  $("prev").disabled=pos<=0;
  $("next").disabled=pos<0||pos===selected.length-1;
  $("pin").disabled=!row&&!pinned;
  $("pin").textContent=pinned?"解除固定":"固定此帧对照";
  pressed($("pin"),pinned);
  $("pair").hidden=!row||!(row.frame.compare||row.frame.visible);
  if (!row) {
    $("notice").textContent="当前筛选没有记录。可调整条件或重置。";
    return;
  }
  pressed(row.button,true);
  const list=$("steps"),btn=row.button;
  if (btn.offsetTop<list.scrollTop||btn.offsetTop+btn.offsetHeight>list.scrollTop+list.clientHeight)
    list.scrollTop=btn.offsetTop-list.clientHeight/3;
  if (btn.offsetLeft<list.scrollLeft||btn.offsetLeft+btn.offsetWidth>list.scrollLeft+list.clientWidth)
    list.scrollLeft=btn.offsetLeft-list.clientWidth/3;
  const dual=pinned&&pinned!==row;
  $("cards").classList.toggle("paired",Boolean(dual));
  if (pinned===row) $("notice").textContent="此帧已固定。选择另一条记录进行对照。";
  if (dual) {
    const left=pinned.frame,right=row.frame;
    $("notice").textContent=left.screen&&right.screen&&pinned.size===row.size?
      (left.screen===right.screen?"两份 PPM 原件完全一致。":"两份 PPM 原件存在差异。"):
      "请按卡片中的尺寸和画面来源分别核对。";
  }
  try {
    cards=(dual?[pinned,row]:[row]).map((item,i)=>card(item,i,dual));
    const images=await Promise.all(cards.map(c=>c.pixels?decode(c.pixels.frame):null));
    if (version!==revision) return;
    images.forEach((loaded,i)=>{
      if (!loaded) return;
      const entry=cards[i];
      paint(entry.canvas,loaded.image);
      entry.image=loaded.image;
      entry.button.disabled=false;
      entry.link.href=URL.createObjectURL(new Blob([loaded.raw],{type:"image/x-portable-pixmap"}));
      entry.link.download=entry.pixels.frame.file;
      entry.link.hidden=false;
    });
  } catch (error) {
    if (version!==revision) return;
    $("notice").textContent="";
    $("error").textContent="无法读取此记录。"+error.message;
  }
}

function filter(preferred=current) {
  const session=$("session").value,size=$("viewport").value,state=$("status").value;
  const query=$("query").value.trim().toLowerCase();
  selected=rows.filter(r=>r.run.game===game&&(!session||String(r.runId)===session)&&(!size||r.size===size)&&
    (!state||(state==="agent"?Boolean(r.frame.agent):r.frame.status===state))&&(!query||r.search.includes(query)));
  $("count").textContent=selected.length+" 条";
  const list=$("steps");
  list.replaceChildren();
  let prior;
  for (const row of selected) {
    if (prior!==row.runId) list.append(el("div",section(row),"group"));
    prior=row.runId;
    const button=el("button");
    button.setAttribute("data-state",row.frame.status);
    button.title=states[row.frame.status]+" · "+row.size+" · "+row.frame.name;
    button.append(el("span",String(row.pos+1).padStart(2,"0"),"mono"),el("span",nameOf(row)));
    button.onclick=()=>show(row);
    row.button=button;
    list.append(button);
  }
  const found=selected.includes(preferred)?preferred:selected.find(r=>r.frame.name===preferred?.frame.name);
  return show(found||selected.find(r=>r.run.focus===r.frame.name)||selected[0]);
}
function choose(value) {
  game=value;
  pinned=null;
  const subset=rows.filter(row=>row.run.game===game);
  [...$("games").children].forEach((button,i)=>pressed(button,games[i]===game));
  choices($("session"),[["","全部运行"],...runs.flatMap((r,i)=>r.game===game?[[i,section({run:r})]]:[])]);
  choices($("viewport"),[["","全部尺寸"],...[...new Set(subset.map(r=>r.size))].map(s=>[s,s])]);
  choices($("status"),[["","全部记录"],...Object.entries(states),["agent","Agent 来源"]]);
  $("query").value="";
  return filter(subset.find(r=>r.run.focus===r.frame.name)||subset[0]);
}
function advance(step) {
  const next=selected[selected.indexOf(current)+step];
  if (next) return show(next);
}
for (const game of games) {
  const button=el("button",game);
  button.onclick=()=>choose(game);
  $("games").append(button);
}
for (const id of ["session","viewport","status"]) $(id).onchange=()=>filter();
$("query").oninput=()=>filter();
$("reset").onclick=()=>choose(game);
$("prev").onclick=()=>advance(-1);
$("next").onclick=()=>advance(1);
$("pin").onclick=()=>{
  pinned=pinned?null:current;
  return show(current);
};
$("pair").onclick=()=>{
  pinned=related(current,"compare")||related(current,"visible");
  return show(current);
};
$("showA").onclick=()=>zoom(0);
$("showB").onclick=()=>zoom(1);
$("close").onclick=()=>$("zoom").close();
document.addEventListener("keydown",event=>{
  if (event.ctrlKey||event.metaKey||event.altKey||["SELECT","INPUT"].includes(event.target.tagName)) return;
  if (!["ArrowLeft","ArrowRight"].includes(event.key)) return;
  event.preventDefault();
  const step=event.key==="ArrowLeft"?-1:1;
  if ($("zoom").open) zoom(step<0?0:1);
  else advance(step);
});
summaries();
choose(game);
