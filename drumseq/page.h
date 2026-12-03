#pragma once
// phone UI for drumseq. Served at /. Talks to /state, /pos, /do.
static const char PAGE[] = R"HTML(<!doctype html><html><head>
<meta charset=utf-8><meta name=viewport content="width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no">
<meta name=apple-mobile-web-app-capable content=yes><meta name=theme-color content="#111">
<title>DrumSeq</title>
<style>
:root{--bg:#111;--panel:#1b1b1b;--line:#333;--tx:#eee;--dim:#888;--red:#c8102e}
*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}
body{margin:0;background:var(--bg);color:var(--tx);font:15px/1.3 system-ui,-apple-system,sans-serif;
 user-select:none;-webkit-user-select:none;-webkit-touch-callout:none;touch-action:manipulation}
main{max-width:760px;margin:0 auto;padding:10px}
button,input,select{font:inherit;color:var(--tx);background:#222;border:1px solid var(--line);border-radius:8px}
button{padding:9px 12px;cursor:pointer}
button:active{filter:brightness(1.4)}
.row{display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin:8px 0}
header{display:flex;align-items:center;gap:8px}
header h1{font-size:17px;letter-spacing:.12em;margin:0;flex:1}
#dot{width:10px;height:10px;border-radius:50%;background:#555}
#dot.on{background:#2c2}
#dirty{font-size:12px;color:#fb3;display:none}
#play{min-width:92px;font-weight:700;background:var(--red);border:0;font-size:17px}
#play.on{background:#2a2a2a;border:1px solid var(--red)}
.bpm{display:flex;align-items:center;gap:4px}
.bpm input{width:64px;text-align:center;padding:8px 2px;font-size:17px;font-weight:700}
.sw{display:flex;align-items:center;gap:6px;flex:1;min-width:150px}
.sw input{flex:1;accent-color:var(--red)}
.sw b{min-width:34px;font-weight:600}
#pats{display:grid;grid-template-columns:repeat(8,1fr);gap:5px}
#pats button{padding:9px 0;font-weight:700}
#pats button.cur{background:var(--red);border-color:var(--red)}
#pats button.q{animation:blink .5s steps(2) infinite;border-color:var(--red)}
@keyframes blink{50%{background:#5a0a16}}
#grid{display:grid;grid-template-columns:58px repeat(16,1fr);gap:4px 3px;margin:10px 0}
.lab{font-size:12px;font-weight:600;padding:0 4px;height:32px;border-radius:6px;overflow:hidden;white-space:nowrap;
 border:0;border-left:4px solid var(--c);background:#1c1c1c;text-align:left}
.lab.m{opacity:.35;text-decoration:line-through}
.cell{height:32px;border-radius:5px;background:#262626;border:1px solid #2e2e2e}
.cell.b4{background:#2e2e2e}
.cell.g{margin-left:4px}
.cell.x{opacity:.3}
.cell.v1{background:var(--c);opacity:.38}
.cell.v2{background:var(--c);opacity:.72}
.cell.v3{background:var(--c);box-shadow:0 0 0 2px #fff inset}
.cell.ph{outline:2px solid #fff;outline-offset:-1px}
.lab.ph{filter:brightness(1.8)}
#pads{display:grid;grid-template-columns:repeat(4,1fr);gap:8px;margin:12px 0}
.pad{height:66px;border-radius:12px;border:0;background:var(--c);opacity:.85;font-weight:700;color:#111;font-size:14px}
.pad.hit{opacity:1;filter:brightness(1.5)}
#rec.on{background:var(--red);border-color:var(--red)}
#snd.on{background:#245;border-color:#48a}
details{background:var(--panel);border-radius:10px;padding:8px 12px;margin:10px 0}
summary{cursor:pointer;color:var(--dim);padding:4px 0}
label{display:flex;align-items:center;gap:6px}
.notes{display:grid;grid-template-columns:repeat(4,1fr);gap:6px;margin:8px 0}
.notes label{font-size:12px;flex-direction:column;align-items:stretch;gap:2px}
.notes input,.set input,.set select{padding:7px;width:100%}
.set input[type=checkbox]{width:auto}
.hint{color:var(--dim);font-size:12px;margin:6px 0}
a{color:var(--dim)}
@media (max-width:420px){#grid{grid-template-columns:46px repeat(16,1fr);gap:3px 2px}.cell,.lab{height:30px}.lab{font-size:10px}.cell.g{margin-left:2px}}
</style></head><body><main>
<header><h1>DRUMSEQ</h1><span id=dirty>unsaved</span><button id=save>Save</button><span id=dot title=connection></span></header>
<div class=row>
 <button id=play>&#9654; Play</button>
 <div class=bpm><button id=bm>&minus;</button><input id=bpm type=number inputmode=numeric min=40 max=300><button id=bp>+</button><button id=tap>Tap</button></div>
</div>
<div class=row><div class=sw>Swing<input id=swing type=range min=50 max=75><b id=swv></b></div>
 <button id=snd title="play sounds on this phone too">&#128264; Phone</button></div>
<div id=pats></div>
<div id=grid></div>
<div class=row><button id=rec>&#9679; Rec</button><span class=hint>Tap a pad to play. With Rec on while playing, hits go into the pattern.</span></div>
<div id=pads></div>
<details class=set><summary>Settings</summary>
 <div class=row><label>MIDI ch <select id=chan></select></label><label><input id=clock type=checkbox> Send MIDI clock</label></div>
 <div class=row><label>Pattern length <select id=len></select></label>
  <label>Copy to <select id=cpto></select></label><button id=cp>Copy</button><button id=clr>Clear pattern</button></div>
 <div class=row><label>Solenoid strike <input id=sms type=number inputmode=numeric min=2 max=100 style="width:70px"> ms</label><button id=solmap>Rows 1-8 &rarr; ch 0-7</button><span id=solst class=hint></span></div>
 <div class=hint>Per track: MIDI note and solenoid channel (0-7 on the solenoid driver, -1 = none). Soft hits pulse 0.6x, accents 1.4x, never more than 100 ms. MIDI note (GM drums: 36 kick, 38 snare, 39 clap, 42 closed hat, 46 open hat, 45/50 toms, 49 crash, 51 ride, 37 rim, 56 cowbell)</div>
 <div class=notes id=notes></div>
 <div class=row><button id=panic>All notes off</button></div>
 <div class=hint>Tap a step to turn it on or off. Hold a step to cycle soft / normal / accent. Tap a track name to mute it.
 Pattern changes wait for the end of the bar. Save keeps everything after power-off.<br>
 MIDI out: USB (the S3's native USB port, device "DrumSeq") and DIN/TRS on GPIO17.<br>
 <a href=/update>firmware update</a> &middot; <a href=/wifi>wifi</a></div>
</details>
</main><script>
const COL=['#e8553e','#f2b134','#f07fb0','#55c6e0','#3f8fe0','#9b6ce0','#7ed26a','#e0e0e0'];
const GM={35:'Kick',36:'Kick',37:'Rim',38:'Snare',39:'Clap',40:'Snare',41:'Lo Tom',42:'C.Hat',43:'Lo Tom',44:'P.Hat',45:'Lo Tom',
46:'O.Hat',47:'Mid Tom',48:'Hi Tom',49:'Crash',50:'Hi Tom',51:'Ride',52:'China',53:'Bell',54:'Tamb',55:'Splash',56:'Cowbell',57:'Crash',59:'Ride'};
const $=id=>document.getElementById(id);
let S=null,P={p:0,s:0,n:0,a:0,c:0,q:0,r:0,v:0,sv:0,bpm:120,sw:50},base=null,lastCol=-1,lastK=-1,ac=null,snd=false,noise=null,busy=0;
const name=n=>GM[n]||('Note '+n);
const len=()=>S.len[P.c];
async function api(q){busy++;const t0=performance.now();
 try{const r=await fetch('/do?'+q,{cache:'no-store'});if(r.ok){const j=await r.json();if(S&&j.v>S.v)S.v=j.v;onPos(j,t0);}}
 catch(e){conn(false)}finally{busy--}}
async function load(){const j=await (await fetch('/state',{cache:'no-store'})).json();S=j;S.v=j.pos.v;build();onPos(j.pos,null)}
function conn(ok){$('dot').className=ok?'on':''}
function off(k){const pair=30000/P.bpm;return Math.floor(k/2)*pair+(k%2)*pair*P.sw/100}
function onPos(j,t0){
 const t1=performance.now(),was=P.p;P=j;conn(true);
 if(S&&j.v>S.v&&!busy){load();return}
 if(j.p&&t0!==null){const est=t1-(t1-t0)/2-j.a/1000-off(j.n);
  if(!was||base===null||Math.abs(est-base)>40)base=est;else base+=(est-base)*.15}
 if(!j.p){base=null;lastK=-1}
 ui();
}
async function poll(){const t0=performance.now();
 try{const r=await fetch('/pos',{cache:'no-store'});onPos(await r.json(),t0)}catch(e){conn(false)}
 setTimeout(poll,document.hidden?1000:200)}
function build(){
 const g=$('grid');g.innerHTML='';
 for(let t=0;t<8;t++){
  const l=document.createElement('button');l.className='lab';l.style.setProperty('--c',COL[t]);l.id='l'+t;
  l.onclick=()=>{S.mute[t]=S.mute[t]?0:1;api('a=mute&t='+t+'&v='+S.mute[t]);drawGrid()};g.appendChild(l);
  for(let s=0;s<16;s++){const c=document.createElement('div');c.className='cell';c.id='c'+t+'_'+s;c.style.setProperty('--c',COL[t]);
   let tm=null,long=false;
   c.onpointerdown=e=>{e.preventDefault();long=false;tm=setTimeout(()=>{long=true;const v=st(t,s);setSt(t,s,v==0?3:v==3?1:v+1)},350)};
   c.onpointerup=()=>{clearTimeout(tm);if(!long)setSt(t,s,st(t,s)?0:2)};
   c.onpointerleave=c.onpointercancel=()=>clearTimeout(tm);
   g.appendChild(c)}}
 const pd=$('pads');pd.innerHTML='';
 for(let t=0;t<8;t++){const b=document.createElement('button');b.className='pad';b.style.setProperty('--c',COL[t]);b.id='p'+t;
  b.onpointerdown=e=>{e.preventDefault();b.classList.add('hit');setTimeout(()=>b.classList.remove('hit'),90);
   if(snd)play(t,2,0);api('a=hit&t='+t+'&v=2')};pd.appendChild(b)}
 const pt=$('pats');pt.innerHTML='';
 for(let p=0;p<8;p++){const b=document.createElement('button');b.textContent='ABCDEFGH'[p];b.id='pt'+p;
  b.onclick=()=>api('a=pat&p='+p);pt.appendChild(b)}
 $('chan').innerHTML=[...Array(16)].map((_,i)=>`<option value=${i+1}>${i+1}</option>`).join('');
 $('len').innerHTML=[...Array(16)].map((_,i)=>`<option value=${i+1}>${i+1}</option>`).join('');
 $('cpto').innerHTML=[...'ABCDEFGH'].map((c,i)=>`<option value=${i}>${c}</option>`).join('');
 $('notes').innerHTML=S.note.map((n,t)=>`<label style="border-left:4px solid ${COL[t]};padding-left:5px">Track ${t+1}<input type=number min=0 max=127 value=${n} data-t=${t} data-k=note title="MIDI note"><input type=number min=-1 max=31 value=${S.sol[t]} data-t=${t} data-k=sol title="solenoid ch" placeholder="sol ch"></label>`).join('');
 $('notes').querySelectorAll('input').forEach(i=>i.onchange=()=>{const t=+i.dataset.t,k=i.dataset.k;
  if(k=='note'){S.note[t]=Math.max(0,Math.min(127,+i.value|0));api('a=note&t='+t+'&v='+S.note[t]);drawGrid()}
  else{S.sol[t]=i.value===''?-1:Math.max(-1,Math.min(31,+i.value|0));i.value=S.sol[t];api('a=sol&t='+t+'&v='+S.sol[t])}});
 $('sms').value=S.sms;
 drawGrid();ui();
}
const st=(t,s)=>+S.st[P.c][t*16+s];
function setSt(t,s,v){const a=S.st[P.c].split('');a[t*16+s]=v;S.st[P.c]=a.join('');drawGrid();
 if(snd&&v&&!P.p)play(t,v,0);api(`a=step&p=${P.c}&t=${t}&s=${s}&v=${v}`)}
function drawGrid(){if(!S)return;const L=len();
 for(let t=0;t<8;t++){const l=$('l'+t);l.textContent=name(S.note[t]);l.classList.toggle('m',!!S.mute[t]);$('p'+t).textContent=name(S.note[t]);
  for(let s=0;s<16;s++){const v=st(t,s);$('c'+t+'_'+s).className='cell'+(s%4==0?' b4':'')+(s&&s%4==0?' g':'')+(v?' v'+v:'')+(s>=L?' x':'')}}
 lastCol=-1}
let shownC=-1;
function ui(){if(!S)return;
 if(P.c!==shownC){shownC=P.c;drawGrid()}
 $('play').innerHTML=P.p?'&#9632; Stop':'&#9654; Play';$('play').classList.toggle('on',!!P.p);
 if(document.activeElement!==$('bpm'))$('bpm').value=P.bpm;
 if(document.activeElement!==$('swing'))$('swing').value=P.sw;$('swv').textContent=P.sw+'%';
 for(let p=0;p<8;p++){const b=$('pt'+p);b.className=(p==P.c?'cur':'')+(P.q!=P.c&&p==P.q?' q':'')}
 $('rec').classList.toggle('on',!!P.r);
 $('dirty').style.display=P.v!==P.sv?'inline':'none';
 $('solst').textContent=(P.k&4?'solenoid driver OK (ch 0-7)':'solenoid driver NOT FOUND')+(P.k&3?' + servo board'+(P.k&1?' 0x41':'')+(P.k&2?' 0x40':''):'');
 $('chan').value=S.ch;$('clock').checked=!!S.ck;$('len').value=len()}
function kAt(now){const pair=30000/P.bpm,d=now-base;let k=Math.floor(d/pair)*2;if(d-Math.floor(d/pair)*pair>=pair*P.sw/100)k++;return k}
function colOf(k){const L=len();return(((P.s+k-P.n)%L)+L)%L}
function frame(){requestAnimationFrame(frame);if(!S)return;
 let col=-1;const now=performance.now();
 if(P.p&&base!==null){const k=kAt(now);col=k>=P.n-1?colOf(k):P.s;
  if(snd&&ac){let k2=Math.max(lastK+1,k);
   while(base+off(k2)<now+120){const t=base+off(k2);
    if(t>now-25){const pos=P.s+k2-P.n,pat=pos>=len()&&P.q!=P.c?P.q:P.c,L=S.len[pat],c=((pos%L)+L)%L;
     for(let tr=0;tr<8;tr++){const v=+S.st[pat][tr*16+c];if(v&&!S.mute[tr])play(tr,v,(t-now)/1000)}}
    lastK=k2;k2++}}}
 if(col!==lastCol){if(lastCol>=0)for(let t=0;t<8;t++)$('c'+t+'_'+lastCol).classList.remove('ph');
  if(col>=0)for(let t=0;t<8;t++)$('c'+t+'_'+col).classList.add('ph');lastCol=col}}
// ---- phone sounds (preview only; real output is MIDI) ----
function initAudio(){ac=new (window.AudioContext||window.webkitAudioContext)();
 const n=ac.createBuffer(1,ac.sampleRate,ac.sampleRate),d=n.getChannelData(0);for(let i=0;i<d.length;i++)d[i]=Math.random()*2-1;noise=n}
function env(t,peak,dec){const g=ac.createGain();g.gain.setValueAtTime(peak,t);g.gain.exponentialRampToValueAtTime(.001,t+dec);g.connect(ac.destination);return g}
function nz(t,peak,dec,type,f,q){const s=ac.createBufferSource();s.buffer=noise;const fl=ac.createBiquadFilter();fl.type=type;fl.frequency.value=f;if(q)fl.Q.value=q;
 s.connect(fl);fl.connect(env(t,peak,dec));s.start(t);s.stop(t+dec+.05)}
function tone(t,peak,dec,f0,f1,type){const o=ac.createOscillator();o.type=type||'sine';o.frequency.setValueAtTime(f0,t);o.frequency.exponentialRampToValueAtTime(f1,t+dec*.6);
 o.connect(env(t,peak,dec));o.start(t);o.stop(t+dec+.05)}
function play(tr,v,dt){if(!ac)return;const t=ac.currentTime+Math.max(0,dt),g=[0,.35,.65,1][v],n=S.note[tr];
 if(n==35||n==36){tone(t,g,.4,160,42)}
 else if(n==38||n==40){nz(t,g*.6,.18,'highpass',1500);tone(t,g*.5,.1,200,170,'triangle')}
 else if(n==39){for(const d of[0,.011,.022])nz(t+d,g*.5,d<.02?.02:.18,'bandpass',1200,1.2)}
 else if(n==37){tone(t,g*.5,.05,1700,1600,'square')}
 else if(n==42||n==44){nz(t,g*.35,.05,'highpass',7500)}
 else if(n==46){nz(t,g*.3,.32,'highpass',7000)}
 else if(n==49||n==57||n==52||n==55){nz(t,g*.3,1.1,'highpass',4500)}
 else if(n==51||n==59||n==53){nz(t,g*.2,.6,'bandpass',8000,2);tone(t,g*.08,.6,3200,3100,'square')}
 else if(n==56){tone(t,g*.25,.18,800,800,'square');tone(t,g*.25,.18,540,540,'square')}
 else if(n==54){nz(t,g*.3,.12,'bandpass',9000,1)}
 else{const f=110*Math.pow(2,(n-45)/8);tone(t,g*.8,.3,f*1.6,f)}}
// ---- controls ----
$('play').onclick=()=>{if(snd&&ac)ac.resume();api(P.p?'a=stop':'a=play')};
const setBpm=b=>{b=Math.max(40,Math.min(300,Math.round(b)));P.bpm=b;$('bpm').value=b;api('a=bpm&v='+b)};
$('bm').onclick=()=>setBpm(P.bpm-1);$('bp').onclick=()=>setBpm(P.bpm+1);
$('bpm').onchange=()=>setBpm(+$('bpm').value||P.bpm);
let taps=[];$('tap').onclick=()=>{const n=performance.now();if(taps.length&&n-taps[taps.length-1]>2000)taps=[];taps.push(n);taps=taps.slice(-5);
 if(taps.length>=3){const iv=(taps[taps.length-1]-taps[0])/(taps.length-1);setBpm(60000/iv)}};
$('swing').oninput=()=>{$('swv').textContent=$('swing').value+'%'};
$('swing').onchange=()=>api('a=swing&v='+$('swing').value);
$('snd').onclick=()=>{snd=!snd;if(snd&&!ac)initAudio();if(ac)ac.resume();lastK=-1;$('snd').classList.toggle('on',snd)};
$('rec').onclick=()=>api('a=rec&v='+(P.r?0:1));
$('save').onclick=()=>api('a=save');
$('chan').onchange=()=>{S.ch=+$('chan').value;api('a=chan&v='+S.ch)};
$('clock').onchange=()=>{S.ck=$('clock').checked?1:0;api('a=clock&v='+S.ck)};
$('len').onchange=()=>{S.len[P.c]=+$('len').value;drawGrid();api(`a=len&p=${P.c}&v=${S.len[P.c]}`)};
$('cp').onclick=()=>{const to=+$('cpto').value;if(to==P.c)return;S.st[to]=S.st[P.c];S.len[to]=S.len[P.c];api(`a=copy&p=${P.c}&v=${to}`)};
$('clr').onclick=()=>{S.st[P.c]='0'.repeat(128);drawGrid();api('a=clear&p='+P.c)};
$('sms').onchange=()=>{S.sms=Math.max(2,Math.min(100,+$('sms').value|0));$('sms').value=S.sms;api('a=sms&v='+S.sms)};
$('solmap').onclick=()=>{S.sol=[0,1,2,3,4,5,6,7];build();api('a=solmap')};
$('panic').onclick=()=>api('a=panic');
document.addEventListener('contextmenu',e=>e.preventDefault());
load().then(()=>{poll();frame()}).catch(()=>{conn(false);setTimeout(()=>location.reload(),2000)});
</script></body></html>)HTML";
