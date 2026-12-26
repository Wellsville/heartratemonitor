#pragma once
#include <pgmspace.h>

// Single-page web interface. Polls /api/status once a second; all rendering
// and the heart rate history graph happen in the browser.
static const char WEB_PAGE[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="en"><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Heart Rate Monitor</title>
<style>
:root{--bg:#111418;--card:#1b2027;--fg:#e8ebef;--dim:#8a939e;--acc:#e5484d;--ok:#3fb950;--warn:#d29922;--bad:#e5484d}
*{box-sizing:border-box}
body{margin:0;font:16px/1.4 system-ui,sans-serif;background:var(--bg);color:var(--fg)}
main{max-width:560px;margin:0 auto;padding:16px}
h1{font-size:20px;margin:0 0 2px}
.sub{color:var(--dim);font-size:13px;margin-bottom:16px}
.card{background:var(--card);border-radius:12px;padding:16px;margin-bottom:12px}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(120px,1fr));gap:12px}
.metric .v{font-size:34px;font-weight:600;font-variant-numeric:tabular-nums}
.metric .l{color:var(--dim);font-size:13px}
.metric .u{font-size:15px;color:var(--dim);font-weight:400}
canvas{width:100%;height:110px;display:block}
.bar{height:8px;background:#2a313a;border-radius:4px;overflow:hidden;margin:8px 0}
.bar>div{height:100%;background:var(--acc);width:0;transition:width .5s}
label{display:block;color:var(--dim);font-size:13px;margin-bottom:6px}
.row{display:flex;gap:8px}
input{flex:1;min-width:0;padding:10px;border-radius:8px;border:1px solid #333b45;background:#0e1115;color:var(--fg);font-size:16px}
button{padding:10px 16px;border:0;border-radius:8px;background:#2f3742;color:var(--fg);font-size:16px;cursor:pointer}
button.primary{background:var(--acc);color:#fff}
button:disabled{opacity:.5;cursor:default}
.status{display:flex;justify-content:space-between;color:var(--dim);font-size:13px}
.dot{display:inline-block;width:8px;height:8px;border-radius:50%;margin-right:6px;background:var(--dim)}
.msg{font-size:14px}
</style></head><body><main>
<h1 id="title">Heart Rate Monitor</h1>
<div class="sub"><span id="dev"></span> <button id="ident" style="padding:4px 10px;font-size:13px;margin-left:8px">Blink light</button></div>

<div class="card grid">
 <div class="metric"><div class="l">Heart rate</div><div class="v"><span id="bpm">–</span> <span class="u">bpm</span></div></div>
 <div class="metric"><div class="l">Reaction</div><div class="v" id="reaction">–</div></div>
 <div class="metric"><div class="l">Stress</div><div class="v" id="stress">–</div></div>
 <div class="metric"><div class="l">HRV</div><div class="v"><span id="hrv">–</span> <span class="u">ms</span></div></div>
</div>

<div class="card">
 <div class="row"><input id="mtext" maxlength="120" placeholder="What happened? (optional)" autocomplete="off"><button class="primary" id="mark">Mark moment</button></div>
 <div class="msg" id="mmsg" style="color:var(--dim);margin-top:6px;min-height:1.4em"></div>
</div>

<div class="card"><label>Heart rate, last 2 minutes</label><canvas id="chart"></canvas></div>

<div class="card">
 <label>Calibration</label>
 <div class="msg" id="calmsg">–</div>
 <div class="bar"><div id="calbar"></div></div>
 <button class="primary" id="calbtn">Start calibration</button>
</div>

<div class="card">
 <label for="name">Viewer name</label>
 <div class="row"><input id="name" maxlength="31" autocomplete="off"><button id="save">Save</button></div>
</div>

<div class="card status">
 <span><span class="dot" id="cdot"></span><span id="contact">–</span></span>
 <span id="signal"></span>
 <span id="conn"></span>
</div>
<div class="card status"><span id="fixes"></span></div>
</main>
<script>
const $=id=>document.getElementById(id);
const hist=[];let savedName=null,ready=false;

function color(s){return s<30?'var(--ok)':s<50?'#9be564':s<70?'var(--warn)':'var(--bad)'}

function draw(){
 const c=$('chart'),d=devicePixelRatio||1,w=c.clientWidth,h=c.clientHeight;
 c.width=w*d;c.height=h*d;const g=c.getContext('2d');g.scale(d,d);
 const v=hist.filter(x=>x!=null);if(!v.length)return;
 let lo=Math.min(...v)-5,hi=Math.max(...v)+5;
 g.strokeStyle='#2a313a';g.fillStyle='#8a939e';g.font='11px system-ui';
 [lo,hi].forEach((y,i)=>{g.fillText(Math.round(y),2,i?10:h-2)});
 g.strokeStyle='#e5484d';g.lineWidth=2;g.beginPath();let pen=false;
 hist.forEach((b,i)=>{
  if(b==null){pen=false;return}
  const x=24+(w-26)*i/119,y=h-4-(h-8)*(b-lo)/(hi-lo);
  pen?g.lineTo(x,y):g.moveTo(x,y);pen=true});
 g.stroke();
}

async function poll(){
 try{
  const r=await fetch('/api/status',{cache:'no-store'});const s=await r.json();
  $('conn').textContent='';
  $('dev').textContent=s.host;
  if(savedName===null||document.activeElement!==$('name')){$('name').value=s.name}
  savedName=s.name;
  $('title').textContent=s.name||'Heart Rate Monitor';
  $('bpm').textContent=s.bpm??'–';
  $('hrv').textContent=s.hrv??'–';
  const rc=$('reaction');rc.textContent=s.reaction??'–';rc.style.color=s.reaction==null?'':color(s.reaction);
  const st=$('stress');st.textContent=s.stress??'–';st.style.color=s.stress==null?'':color(s.stress);
  $('contact').textContent=s.contact?'Sensor on':'Sensor off';
  $('cdot').style.background=s.contact?'var(--ok)':'var(--dim)';
  $('signal').textContent=(s.motionPause?'Paused: hand moving  ':s.moving?'Moving  ':'')+(s.contact&&s.quality!=null?'Signal '+s.quality+'%':'')+(s.spo2!=null?'  SpO2 '+s.spo2+'%':s.spo2R!=null?'  R '+s.spo2R:'');
  $('fixes').textContent='Rate corrections since power-up: '+s.halfFixes+' half, '+s.doubleFixes+' double';
  const c=s.calibration;ready=c.ready;
  $('calbar').style.width=c.progress+'%';
  $('calbar').style.background=c.ready?'var(--ok)':'var(--acc)';
  $('calmsg').textContent=
   c.ready?'Done. Your resting HRV is '+c.baseline+' ms.':
   !s.contact?'Waiting for the sensor to go on.':
   c.beats<c.beatsNeeded?'Sit still and relax. Collecting beats ('+c.beats+'/'+c.beatsNeeded+')':
   c.paused?'Paused: signal too noisy. Keep your hand still.':
   'Sit still and relax. '+c.progress+'% (about '+Math.ceil(c.secondsLeft/60)+' min left)';
  $('calbtn').textContent=c.ready?'Recalibrate':'Restart calibration';
  hist.push(s.bpm);if(hist.length>120)hist.shift();draw();
 }catch(e){$('conn').textContent='Device not responding'}
}

async function post(url,body){
 const r=await fetch(url,{method:'POST',body:body?new URLSearchParams(body):null});
 if(!r.ok)alert(await r.text());
}
$('calbtn').onclick=async()=>{
 if(ready&&!confirm('Start a new 5-minute calibration? Sit still and relaxed while it runs.'))return;
 await post('/api/calibrate');hist.length=0;poll();
};
async function saveName(){
 const n=$('name').value.trim();if(n===savedName)return;
 await post('/api/name',{name:n});
 if(ready&&confirm('New viewer? Start calibration for '+(n||'this viewer')+' now?')){await post('/api/calibrate');hist.length=0}
 $('name').blur();poll();
}
async function mark(){
 const b=$('mark');b.disabled=true;
 try{
  const r=await fetch('/api/mark',{method:'POST',body:new URLSearchParams({text:$('mtext').value})});
  if(r.ok){$('mmsg').textContent='Marked at '+new Date().toLocaleTimeString()+(($('mtext').value.trim())?': '+$('mtext').value.trim():'');$('mtext').value=''}
  else $('mmsg').textContent=await r.text();
 }catch(e){$('mmsg').textContent='Device not responding; not marked.'}
 b.disabled=false;
}
$('mark').onclick=mark;
$('ident').onclick=()=>post('/api/identify');
$('mtext').onkeydown=e=>{if(e.key==='Enter')mark()};
$('save').onclick=saveName;
$('name').onkeydown=e=>{if(e.key==='Enter')saveName()};
poll();setInterval(poll,1000);
</script></body></html>)HTML";
