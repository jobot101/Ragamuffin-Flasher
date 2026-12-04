// simple.cpp: the simple phone page at "/" (2026-11-22, Joseph: the full page is too much to navigate).
// Big buttons only: the stored shows, the walk-up intros, the four saved beats, STOP, mute. The full page moved to /full.
#include "chimes.h"

const char SIMPLE_PAGE[] PROGMEM = R"HTML(<!doctype html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1">
<title>Hall Drums</title>
<style>
:root{--red:#c62b29;--yel:#fdcd09;--blue:#60b6e5;--grn:#8dad3e;--ink:#060709;--paper:#fff}
*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}
body{margin:0;background:var(--paper);color:var(--ink);font:18px/1.3 system-ui,-apple-system,Segoe UI,Roboto,sans-serif}
main{max-width:520px;margin:0 auto;padding:14px 16px 28px}
h1{font-size:26px;margin:4px 0 2px}
#st{font-size:17px;margin:0 0 14px;min-height:1.3em}
#st b{padding:2px 8px;border:2px solid var(--ink);border-radius:8px}
h2{font-size:15px;text-transform:uppercase;letter-spacing:.06em;margin:18px 0 8px}
button{display:block;width:100%;border:3px solid var(--ink);border-radius:14px;background:var(--paper);color:var(--ink);
 font-family:inherit;font-weight:700;font-size:21px;line-height:1.2;padding:18px 14px;margin:0 0 10px;text-align:left}
button small{display:block;font-weight:400;font-size:15px;margin-top:3px}
button:active{transform:translateY(2px)}
.intro{background:var(--yel)}
.beat.on,.show.on{background:var(--grn)}
.show{background:var(--blue)}
.intro.on{background:var(--grn)}
#stop{background:var(--red);color:#fff;text-align:center;font-size:30px;padding:24px;margin-top:6px}
#mute{text-align:center}
#mute.m{background:var(--blue)}
.grid{display:grid;grid-template-columns:1fr 1fr;gap:10px}
.grid button{margin:0}
a{color:var(--ink);display:block;text-align:center;margin-top:22px;font-size:16px}
</style></head><body><main>
<h1>Hall Drums</h1>
<p id="st">…</p>
<button id="stop">STOP</button>
<h2>Shows (whole songs)</h2>
<div id="shows"></div>
<h2>Walk-up (starts slow, builds)</h2>
<div id="intros"></div>
<h2>Beats</h2>
<div class="grid" id="beats"></div>
<h2>&nbsp;</h2>
<button id="mute">Mute</button>
<a href="/full">Full controls</a>
</main><script>
const $=id=>document.getElementById(id);
const J=u=>fetch(u,{cache:'no-store'}).then(r=>r.json());
let S={},names=['','','',''];
function btn(cls,label,sub,fn){const b=document.createElement('button');b.className=cls;
 b.innerHTML=label+(sub?'<small>'+sub+'</small>':'');b.onclick=fn;return b}
function build(){
 const I=$('intros'),B=$('beats');I.innerHTML='';B.innerHTML='';
 for(let s=0;s<4;s++){
  if(!names[s])continue;
  const nm=names[s].replace(/[<>&]/g,'');
  if(s==1||s==2){const b=btn('intro','▶ '+nm+' walk-up','kick first, then everything joins',()=>J('/seqbuild?go=1&s='+s).then(show));b.dataset.s=s;I.append(b)}
  const b=btn('beat',nm,'slot '+(s+1),()=>J('/mute?on=0').then(()=>J('/seqplay?s='+s)).then(show));b.dataset.s=s;B.append(b)}
}
const mmss=t=>Math.floor(t/60000)+':'+String(Math.floor(t/1000)%60).padStart(2,'0');
let SH=[];
function shows(a){if(!a||!a.shows)return;SH=a.shows;const d=$('shows');d.innerHTML='';
 if(!SH.length){d.innerHTML='<p>No shows yet. Add them on <a href="/full#play" style="display:inline;margin:0">Full controls</a>.</p>';return}
 SH.forEach(x=>{const b=btn('show',x.name.replace(/[<>&]/g,''),mmss(x.len),()=>(S.show&&S.show.on==x.i?J('/song/stop'):
  J('/mute?on=0').then(()=>fetch('/song/play?i='+x.i,{cache:'no-store'})).then(r=>r.ok?r.json():r.text().then(t=>{throw new Error(t)}))).then(()=>J('/status')).then(show).catch(e=>alert(e.message||e)));
  b.dataset.sh=x.i;d.append(b)})}
function show(j){if(!j||!j.seq)return;S=j;
 const sl=j.seq.slot,m=j.muted,sh=j.show||{on:-1};
 $('st').innerHTML=m?'<b>Muted</b> – nothing will play':(sh.on>=0?'Show: <b>'+String(sh.name).replace(/[<>&]/g,'')+'</b> '+mmss(sh.pos)+' of '+mmss(sh.len):sl>=0?'Playing: <b>'+(names[sl]||('slot '+(sl+1))).replace(/[<>&]/g,'')+'</b>':(j.demo?'Playing a song':'Ready'));
 document.querySelectorAll('button[data-sh]').forEach(b=>b.classList.toggle('on',+b.dataset.sh==sh.on));
 document.querySelectorAll('button[data-s]').forEach(b=>b.classList.toggle('on',+b.dataset.s==sl));
 $('mute').textContent=m?'Unmute':'Mute';$('mute').classList.toggle('m',!!m)}
$('stop').onclick=()=>J('/seqstop').then(()=>J('/song/stop')).then(()=>J('/demo?n=0')).then(show);
J('/songs').then(shows).catch(()=>{});
$('mute').onclick=()=>J('/mute?on='+(S.muted?0:1)).then(show);
Promise.all([0,1,2,3].map(s=>J('/seq?s='+s).then(p=>p.name).catch(()=>''))).then(n=>{names=n;build();J('/status').then(show)});
setInterval(()=>J('/status').then(show).catch(()=>{$('st').textContent='BOX not answering…'}),1000);
</script></body></html>)HTML";
