#pragma once
// The page the board serves at /. One file, no other request, no library. It holds nothing
// about the house: everything comes from /api/ after sign-in. Written as it is served.

namespace vhome {

inline constexpr char kWebPage[] = R"PAGE(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Alarm</title>
<style>
:root{color-scheme:light dark;--bg:#f4f5f7;--card:#fff;--ink:#1b1f24;--dim:#5b6570;--line:#d9dde2;--go:#0b63ce;--bad:#b3261e;--ok:#1b7f3b;--warn:#8a5a00}
@media(prefers-color-scheme:dark){:root{--bg:#14171a;--card:#1e2327;--ink:#e8ebee;--dim:#a2abb4;--line:#343b42;--go:#6db1ff;--bad:#ff8a80;--ok:#6fd08c;--warn:#f0b849}}
*{box-sizing:border-box}[hidden]{display:none!important}
body{margin:0;font:16px/1.45 system-ui,sans-serif;background:var(--bg);color:var(--ink)}
main{max-width:46rem;margin:0 auto;padding:1rem}
section{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:1rem;margin:0 0 1rem}
h1{font-size:1.5rem;margin:0}h2{font-size:1.1rem;margin:0 0 .6rem}p{margin:.4rem 0}
.dim{color:var(--dim)}.bad{color:var(--bad)}.ok{color:var(--ok)}.warn{color:var(--warn)}
button,input,select{font:inherit;color:inherit;border:1px solid var(--line);border-radius:8px;padding:.5rem .8rem;background:var(--card);min-height:2.75rem}
button{cursor:pointer}button.go{background:var(--go);border-color:var(--go);color:var(--card)}button:disabled{opacity:.5;cursor:default}
:focus-visible{outline:3px solid var(--go);outline-offset:2px}
.row{display:flex;flex-wrap:wrap;gap:.5rem;align-items:center}.grow{flex:1 1 9rem;min-width:0}
ul{list-style:none;margin:0;padding:0}li{padding:.55rem 0;border-top:1px solid var(--line)}li:first-child{border-top:0}
img{max-width:100%;border-radius:8px;margin-top:.5rem;display:block}
#say{position:sticky;bottom:0;padding:.7rem 1rem;margin:0;border-radius:10px;background:var(--ink);color:var(--bg)}
</style></head><body><main>
<section id="in"><h1>Alarm</h1><form id="f"><p><label for="pw">Password of this board</label></p>
<div class="row"><input id="pw" type="password" autocomplete="current-password" class="grow" required><button class="go">Sign in</button></div></form></section>
<div id="app" hidden>
<section><div class="row"><h1 id="mode" class="grow">...</h1><span id="link"></span></div><p id="more" class="dim"></p>
<div class="row"><button id="stay">Arm home</button><button id="away">Arm away</button><button id="off" class="go">Disarm</button><button id="mute">Mute</button></div></section>
<section><h2>Zones</h2><ul id="zones"></ul></section>
<section id="cfg"><h2>Panel settings</h2>
<p class="dim">Read a group from the panel first. The panel must be disarmed. Codes are never shown or changed here.</p>
<form id="sf" class="row"><label>Group <select id="kind"><option>panel</option><option>zone</option><option>keypad</option><option>keyfob</option><option>pendant</option><option>siren</option><option>user</option></select></label>
<label>Number <input id="num" type="number" min="0" max="64" value="0" style="width:5.5rem"></label><button class="go">Show</button><button type="button" id="read">Read from panel</button></form>
<p><label>Find <input id="find" type="search" class="grow" autocomplete="off"></label></p><ul id="set"></ul></section>
<section id="dev"><h2>Add or remove a device</h2>
<form id="ef"><p class="row"><label>Zone <input name="zone" type="number" min="1" max="64" required style="width:5.5rem"></label>
<label>Enrol ID <input name="enrol_id" pattern="[0-9]{3}-?[0-9]{4}" placeholder="123-4567" required style="width:8rem"></label></p>
<p class="row"><label>Type <input name="zone_type" placeholder="perimeter" style="width:9rem"></label><label>Location <input name="location" style="width:9rem"></label><label>Chime <input name="chime" style="width:9rem"></label></p>
<button class="go">Add</button></form>
<form id="rf"><p class="row"><label>Remove <select name="kind"><option>zone</option><option>keypad</option><option>keyfob</option><option>pendant</option><option>siren</option></select></label>
<label>Number <input name="number" type="number" min="1" max="64" required style="width:5.5rem"></label><button>Remove</button></p></form></section>
<section><h2>This board</h2><p id="board" class="dim"></p><div class="row"><button id="forget">Forget Apple Home</button><button id="restart">Restart</button><button id="out">Sign out</button></div></section>
</div><p id="say" role="status" hidden></p></main>
<script>
'use strict';
const $=i=>document.getElementById(i),E=new TextEncoder();
const K=[],H0=[];(()=>{let n=2,c=0;const f=x=>(x-Math.floor(x))*4294967296|0;while(c<64){let p=1;for(let i=2;i*i<=n;i++)if(n%i==0){p=0;break}
if(p){if(c<8)H0.push(f(Math.sqrt(n)));K.push(f(Math.cbrt(n)));c++}n++}})();
function sha(m){const l=m.length,b=new Uint8Array((l+72)&~63);b.set(m);b[l]=128;const v=new DataView(b.buffer);v.setUint32(b.length-4,l*8);v.setUint32(b.length-8,Math.floor(l/536870912));
const h=H0.slice(),w=new Int32Array(64),r=(x,n)=>x>>>n|x<<32-n;
for(let o=0;o<b.length;o+=64){for(let i=0;i<16;i++)w[i]=v.getInt32(o+i*4);for(let i=16;i<64;i++){const x=w[i-15],y=w[i-2];w[i]=w[i-16]+(r(x,7)^r(x,18)^x>>>3)+w[i-7]+(r(y,17)^r(y,19)^y>>>10)}
let [a,B,c,d,e,f,g,k]=h;for(let i=0;i<64;i++){const t=k+(r(e,6)^r(e,11)^r(e,25))+(e&f^~e&g)+K[i]+w[i]|0,u=(r(a,2)^r(a,13)^r(a,22))+(a&B^a&c^B&c)|0;k=g;g=f;f=e;e=d+t|0;d=c;c=B;B=a;a=t+u|0}
[a,B,c,d,e,f,g,k].forEach((x,i)=>h[i]=h[i]+x|0)}
const o=new Uint8Array(32),q=new DataView(o.buffer);h.forEach((x,i)=>q.setInt32(i*4,x));return o}
const cat=(a,b)=>{const o=new Uint8Array(a.length+b.length);o.set(a);o.set(b,a.length);return o};
function mac(k,m){if(k.length>64)k=sha(k);const p=new Uint8Array(64);p.set(k);return sha(cat(p.map(x=>x^92),sha(cat(p.map(x=>x^54),m))))}
function stretch(p,s,n){let u=mac(p,cat(E.encode(s),new Uint8Array([0,0,0,1]))),o=u.slice();for(let i=1;i<n;i++){u=mac(p,u);for(let j=0;j<32;j++)o[j]^=u[j]}return o}
const hex=b=>Array.from(b,x=>x.toString(16).padStart(2,'0')).join('');
let S=null,busy=Promise.resolve(),timer=0,state={},items=[];
function say(t,bad){const s=$('say');s.textContent=t;s.hidden=!t;clearTimeout(say.t);if(t)say.t=setTimeout(()=>s.hidden=true,bad?9000:4000)}
async function login(pw){const h=await(await fetch('/api/hello')).json(),c=hex(crypto.getRandomValues(new Uint8Array(16)));
const k=stretch(E.encode(pw),h.salt,h.rounds),r=await fetch('/api/login',{method:'POST',body:JSON.stringify({nonce:h.nonce,cnonce:c,proof:hex(mac(k,E.encode('login'+h.nonce+c)))})}),j=await r.json();
if(!r.ok)throw Error(j.error);const key=mac(k,E.encode('session'+h.nonce+c));
if(hex(mac(key,E.encode('board')))!==j.proof)throw Error('This is not the board it says it is.');S={id:j.session,key,n:0}}
// One request at a time: the counter must rise in the order the board sees.
function call(a,b,get){const run=async()=>{if(!S)throw Error('Sign in first.');const m=get?'GET':'POST',body=get?'':JSON.stringify(b||{}),n=++S.n,q=get?'zone='+b:'';
const r=await fetch('/api/'+a+(q?'?'+q:''),{method:m,body:get?undefined:body,headers:{'X-Visonic-Auth':S.id+':'+n+':'+hex(mac(S.key,E.encode(m+' /api/'+a+'?'+q+'\n'+n+'\n'+body)))}});
if(r.status==401){leave();throw Error('Signed out. Sign in again.')}
if(get){if(!r.ok)throw Error((await r.json()).error);return r.blob()}const t=await r.text(),j=t?JSON.parse(t):{};if(!r.ok)throw Error(j.error||'That did not work.');return j};
const p=busy.then(run,run);busy=p.catch(()=>{});return p}
function leave(){S=null;clearTimeout(timer);$('app').hidden=true;$('in').hidden=false;$('pw').focus()}
const act=(a,b,done)=>call(a,b).then(r=>{if(done)say(done);refresh();return r}).catch(e=>say(e.message,1));
async function job(p,done){let r=await p;while(r.state=='queued'||r.state=='running'){say('The panel is working on it...');await new Promise(x=>setTimeout(x,2000));r=await call('job_status',{job_id:r.job_id})}
if(r.state=='error')throw Error(r.error);say(done);return r}
function el(t,x,c){const e=document.createElement(t);if(x!=null)e.textContent=x;if(c)e.className=c;return e}
const W={disarmed:'Disarmed',stay:'Armed home',away:'Armed away',triggered:'ALARM',unknown:'Not known'};
const shown={};
function draw(){const s=state,a=s.allow;$('mode').textContent=(W[s.mode]||s.mode)+(s.target!=s.mode&&s.target!='unknown'&&s.mode!='triggered'?' (going to '+(W[s.target]||'').toLowerCase()+')':'');
$('mode').className='grow '+(s.mode=='triggered'?'bad':'');$('link').textContent=s.link?'Panel connected':'Panel not reached';$('link').className=s.link?'ok':'bad';$('more').textContent=s.last||'';
$('stay').hidden=$('away').hidden=!a.arm;$('off').hidden=!a.disarm;$('mute').hidden=!a.mute;$('cfg').hidden=!a.config;$('dev').hidden=!a.enrol;$('forget').hidden=!s.home;
$('board').textContent=(s.home?'Apple Home: '+(s.home.paired?s.home.paired+' paired. ':'not paired yet. Add it in the Home app with its setup code. '):'')+'Version '+s.version+'.'+(s.restart?' Restart the board to show the new list of zones.':'');
const u=$('zones');u.textContent='';if(!s.zones.length)u.append(el('li','No zones read yet.','dim'));
for(const z of s.zones){const li=el('li'),r=el('div','','row'),n=el('span','','grow');n.append(el('strong',z.name),' ');
const w=[!z.known?'not known':z.on?({contact:'open',motion:'motion'}[z.kind]||'ALARM'):({contact:'closed',motion:'clear'}[z.kind]||'clear')];
if(z.bypassed)w.push('bypassed');if(z.battery_low)w.push('battery low');if(z.tamper)w.push('tamper');if(z.fault)w.push('fault');
n.append(el('span',w.join(', '),z.on||z.battery_low||z.tamper||z.fault?'warn':'dim'));r.append(n);
if(a.bypass){const b=el('button',z.bypassed?'Use again':'Bypass');b.setAttribute('aria-label',b.textContent+' '+z.name);b.onclick=()=>act('set_bypass',{zone:z.zone,bypass:!z.bypassed},'Sent.');r.append(b)}
if(z.camera){if(a.capture){const b=el('button','Take picture');b.onclick=()=>act('request_capture',{zone:z.zone},'Asked the camera. It takes up to a minute.');r.append(b)}
if(z.picture){const b=el('button','Show picture');b.onclick=()=>call('picture',z.zone,1).then(x=>{if(shown[z.zone])URL.revokeObjectURL(shown[z.zone]);shown[z.zone]=URL.createObjectURL(x);draw()}).catch(e=>say(e.message,1));r.append(b)}}
li.append(r);if(shown[z.zone]){const i=el('img');i.src=shown[z.zone];i.alt='Last picture from '+z.name;li.append(i)}u.append(li)}}
async function refresh(){clearTimeout(timer);if(!S)return;try{const f=document.activeElement;const typing=f&&$('zones').contains(f);state=await call('state');if(!typing)draw()}catch(e){say(e.message,1)}if(S)timer=setTimeout(refresh,3000)}
function settings(){const q=$('find').value.toLowerCase(),u=$('set');u.textContent='';let n=0;for(const s of items){if(q&&!(s.name+' '+s.key+' '+(s.menu||'')).toLowerCase().includes(q))continue;if(++n>200){u.append(el('li','More than 200. Use Find.','dim'));break}
const li=el('li'),r=el('div','','row'),t=el('span','','grow');t.append(el('strong',s.name),el('br'),el('span',(s.menu?s.menu+' · ':'')+s.key,'dim'));r.append(t);
if(!s.known)r.append(el('span','not read','dim'));else if(!s.writable||!state.allow.config_write)r.append(el('span',s.label||s.value));else{let i;if(s.options&&s.options.length&&!s.truncated){i=el('select');for(const o of s.options){const p=el('option',o[1]||o[0]);p.value=o[0];p.selected=o[0]==s.value;i.append(p)}}else{i=el('input');i.type='number';i.value=s.value;i.style.width='6rem'}
i.setAttribute('aria-label',s.name);const b=el('button','Save');b.onclick=async()=>{b.disabled=true;try{const x=await job(call('set_setting',{key:s.key,value:String(i.value)}),'Saved, and read back from the panel.');s.value=+i.value;void x}catch(e){say(e.message,1)}b.disabled=false};r.append(i,b)}
li.append(r);u.append(li)}if(!n)u.append(el('li','Nothing here yet.','dim'))}
async function load(){items=[];settings();let at=0;const k=$('kind').value,num=k=='panel'?0:+$('num').value;while(at>=0){const r=await call('get_settings',{kind:k,number:num,cursor:at,detail:1});items.push(...r.settings);at=r.next;settings()}}
$('f').onsubmit=async e=>{e.preventDefault();try{await login($('pw').value);$('pw').value='';$('in').hidden=true;$('app').hidden=false;say('');refresh()}catch(x){say(x.message,1)}};
$('stay').onclick=()=>act('arm',{mode:'home'},'Arming home.');$('away').onclick=()=>act('arm',{mode:'away'},'Arming away.');$('off').onclick=()=>act('disarm',{},'Disarmed.');$('mute').onclick=()=>act('mute',{},'Muted.');
$('sf').onsubmit=e=>{e.preventDefault();load().catch(x=>say(x.message,1))};$('find').oninput=settings;
$('read').onclick=()=>{const k=$('kind').value;job(call('refresh_start',{scope:k=='zone'&&+$('num').value?'zone:'+$('num').value:'panel'}),'Read.').then(load).catch(x=>say(x.message,1))};
const form=f=>Object.fromEntries(new FormData(f));
$('ef').onsubmit=e=>{e.preventDefault();const d=form(e.target);d.zone=+d.zone;job(call('enrol_start',d),'Added.').then(refresh).catch(x=>say(x.message,1))};
$('rf').onsubmit=e=>{e.preventDefault();const d=form(e.target);d.number=+d.number;if(confirm('Remove '+d.kind+' '+d.number+' from the panel?'))job(call('remove_start',d),'Removed.').then(refresh).catch(x=>say(x.message,1))};
$('forget').onclick=()=>{if(confirm('Remove this board from Apple Home? You can add it again with its setup code.'))act('forget_home',{},'Forgotten.')};
$('restart').onclick=()=>{if(confirm('Restart the board?'))act('restart',{},'Restarting.')};$('out').onclick=()=>call('sign_out').catch(()=>{}).then(leave);
</script></body></html>
)PAGE";

}  // namespace vhome
