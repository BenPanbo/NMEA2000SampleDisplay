/* ============================================================================
 * WebPage.h  -  the page the display serves at http://n2kdisplay.local/
 *
 * One self-contained document: no external scripts, fonts or images, because
 * the boat it is read on often has no internet. It polls the JSON routes in
 * WebSrv.h and draws everything from them.
 *
 * Status is never carried by colour alone - each tone has its own mark
 * (dot, tick, triangle, cross) and always a word beside it. Everything that
 * came off the bus or from the repository goes through esc() before it is
 * put in the page: a device's model string is somebody else's text.
 *
 * To preview a change without flashing, serve this literal from any static
 * server with the /api routes mocked; the page only needs GET /api/status,
 * /api/files, /api/devices and /api/settings to come alive.
 *
 * The <div id=logo> in the header is the slot for a brand mark (inline SVG).
 * ============================================================================ */
#pragma once
#include <Arduino.h>

static const char INDEX_MIN[] PROGMEM = R"html(<!DOCTYPE html>
<html lang=en><head><meta charset=utf-8><meta name=viewport content="width=device-width,initial-scale=1">
<title>N2K Display</title><style>
:root{--bg:#0d1218;--card:#151b24;--line:#242d3a;--ink:#eef1f5;--mute:#98a2b1;--accent:#338ced;--track:#1a2f49;
--good:#0aac23;--warn:#fbb315;--serious:#f18a59;--crit:#dc3c3d;color-scheme:dark}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--ink);font:15px/1.45 system-ui,-apple-system,"Segoe UI",Roboto,sans-serif}
.wrap{max-width:1080px;margin:0 auto;padding:0 18px 40px}
header{display:flex;align-items:center;gap:14px;padding:18px 0 16px;border-bottom:1px solid var(--line);margin-bottom:18px}
#logo{height:34px;display:flex;align-items:center}#logo svg,#logo img{height:34px;width:auto;display:block}
header h1{font-size:19px;font-weight:600;margin:0;letter-spacing:.01em}
header .sub{color:var(--mute);font-size:13px}
header .sp{flex:1}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(230px,1fr));gap:14px}
.card{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:16px 18px}
.card.wide{grid-column:1/-1}
.lab{color:var(--mute);font-size:12.5px;margin-bottom:6px}
.val{font-size:26px;font-weight:600;line-height:1.15}
.val small{font-size:14px;font-weight:400;color:var(--mute);margin-left:4px}
.note{color:var(--mute);font-size:13px;margin-top:8px}
.meter{height:8px;border-radius:4px;background:var(--track);margin-top:12px;overflow:hidden}
.meter i{display:block;height:100%;width:0;background:var(--accent);border-radius:4px;transition:width .4s}
.meter i.w{background:var(--warn)}.meter i.c{background:var(--crit)}
.pill{display:inline-flex;align-items:center;gap:6px;font-size:12.5px;font-weight:600;padding:3px 10px;border-radius:99px;
border:1px solid var(--line);color:var(--ink);white-space:nowrap}
.pill b{font-size:11px;line-height:1}
.pill.good b{color:var(--good)}.pill.warn b{color:var(--warn)}.pill.crit b{color:var(--crit)}.pill.idle b{color:var(--mute)}
.pill.live b{color:var(--crit);animation:pulse 1.6s infinite}
@keyframes pulse{50%{opacity:.25}}
.rec{display:grid;grid-template-columns:minmax(220px,300px) 1fr;gap:22px;align-items:start}
@media(max-width:720px){.rec{grid-template-columns:1fr}}
.hero{font-size:54px;font-weight:600;line-height:1.05;margin:10px 0 2px;letter-spacing:-.01em}
.hero.off{color:var(--mute)}
.fname{font-size:13px;color:var(--mute);word-break:break-all}
.kpi{display:grid;grid-template-columns:repeat(auto-fit,minmax(118px,1fr));gap:14px 18px}
.kpi .val{font-size:21px}
.bar{display:flex;align-items:center;gap:12px;flex-wrap:wrap;margin-top:16px;padding-top:14px;border-top:1px solid var(--line)}
.bar .sp{flex:1}
button,.btn{font:inherit;font-weight:600;color:var(--ink);background:#222c3a;border:1px solid #33405a;border-radius:8px;
padding:8px 16px;cursor:pointer}
button:hover{background:#2a3648}
button.pri{background:var(--accent);border-color:var(--accent);color:#fff}button.pri:hover{background:#2478d4}
button.stop{background:transparent;border-color:var(--crit);color:var(--ink)}button.stop:hover{background:#3a1a1c}
button.sm{padding:4px 11px;font-size:13px;font-weight:500}
h2{font-size:15px;font-weight:600;margin:30px 0 10px;display:flex;align-items:center;gap:10px}
h2 .sp{flex:1}
.tw{background:var(--card);border:1px solid var(--line);border-radius:10px;overflow-x:auto}
table{border-collapse:collapse;width:100%;font-size:13.5px}
th{color:var(--mute);font-weight:500;font-size:12.5px;text-align:left;padding:9px 14px;border-bottom:1px solid var(--line);white-space:nowrap}
td{padding:8px 14px;border-bottom:1px solid #1d2531;vertical-align:middle}
tr:last-child td{border-bottom:0}
td.n,th.n{text-align:right;font-variant-numeric:tabular-nums;white-space:nowrap}
td.e{color:var(--mute)}
a{color:#6bb0f5;text-decoration:none}a:hover{text-decoration:underline}
.err{color:#ff8d8d}
form.card{display:grid;gap:12px;max-width:640px}
label{display:grid;gap:5px;font-size:13px;color:var(--mute)}
label.chk{display:flex;align-items:center;gap:8px}
input[type=text],input[type=password],input:not([type]){font:inherit;color:var(--ink);background:#0f141b;border:1px solid var(--line);
border-radius:7px;padding:8px 10px;width:100%}
input:focus{outline:2px solid var(--accent);outline-offset:1px}
input[type=file]{color:var(--mute);font:inherit}
pre{white-space:pre-wrap;font-size:12.5px;color:var(--mute);margin:0}
footer{color:var(--mute);font-size:12.5px;margin-top:28px;padding-top:14px;border-top:1px solid var(--line)}
</style></head><body><div class=wrap>
<header><div id=logo><!--LOGO--></div>
<div><h1>NMEA 2000 Display</h1><div class=sub id=fw>connecting...</div></div>
<span class=sp></span><span class="pill idle" id=link><b>&#9679;</b><span>connecting</span></span></header>

<div class=grid>
<div class="card wide"><div class=rec>
 <div><span class="pill idle" id=rpill><b>&#9679;</b><span>Not recording</span></span>
  <div class="hero off" id=rtime>0:00</div><div class=fname id=rname>&nbsp;</div>
  <div class=note id=rpart></div></div>
 <div><div class=kpi>
  <div><div class=lab>Messages</div><div class=val id=kmsg>-</div></div>
  <div><div class=lab>Average rate</div><div class=val id=kavg>-</div></div>
  <div><div class=lab>Rate now</div><div class=val id=know>-</div></div>
  <div><div class=lab>Size on card</div><div class=val id=ksz>-</div></div>
  <div><div class=lab>Devices heard</div><div class=val id=ksrc>-</div></div>
  <div><div class=lab>Message types</div><div class=val id=kpgn>-</div></div>
  <div><div class=lab>Dropped</div><div class=val id=kdrop>-</div></div>
  <div><div class=lab>Card lasts</div><div class=val id=klast>-</div></div>
 </div></div></div>
 <div class=bar><div><div id=auto></div><div class=note id=rlast style="margin-top:2px"></div></div><span class=sp></span>
  <span id=recmsg class=note style="margin:0"></span><button id=recbtn class=pri onclick=recToggle()>Record</button></div>
</div>

<div class=card><div class=lab>Bus traffic</div><div class=val id=cfps>-</div>
 <div class=meter><i id=cload></i></div><div class=note id=cnote></div></div>
<div class=card><div class=lab>Uploads</div><div><span class="pill idle" id=upill><b>&#9679;</b><span>-</span></span></div>
 <div class=meter><i id=ubar></i></div><div class=note id=unote></div></div>
<div class=card><div class=lab>Card</div><div class=val id=dfree>-</div>
 <div class=meter><i id=dbar></i></div><div class=note id=dnote></div></div>
<div class=card><div class=lab>Network</div><div class=val id=nip style="font-size:21px">-</div>
 <div class=note id=nnote></div></div>
</div>

<h2>Recordings on the card</h2><div class=tw><table id=files></table></div>
<h2>In the repository<span class=sp></span><button class=sm onclick=cloudls()>Refresh</button><button class=sm onclick=probe()>Test connection</button></h2>
<div class=tw><table id=cloudfiles><tr><td class=e>Press Refresh to ask the repository.</td></tr></table></div>
<h2>Devices on the bus</h2><div class=tw><table id=devs></table></div>

<h2>Repository settings</h2>
<form id=cfg class=card>
<label>Base URL<input name=cloudUrl placeholder="https://.../recordings/api"></label>
<label>Token<input name=cloudToken type=password placeholder="(unchanged)"></label>
<label>Note on uploads<input name=cloudNote placeholder="boat name"></label>
<label class=chk><input name=cloudDelete type=checkbox value=1> Delete the local copy after it has uploaded</label>
<div><button class=pri>Save</button> <span id=cfgmsg class=note></span></div></form>

<h2>Firmware update</h2>
<form id=ota class=card><input type=file name=fw accept=".bin" required>
<div><button>Install</button> <span id=otamsg class=note></span></div></form>
<footer id=foot></footer>
</div><script>
const $=i=>document.getElementById(i);
const esc=s=>String(s==null?'':s).replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]));
const num=n=>Number(n||0).toLocaleString();
function hms(s){s=Math.max(0,Math.floor(s));const h=Math.floor(s/3600),m=Math.floor(s%3600/60),x=s%60;
return (h?h+':'+String(m).padStart(2,'0'):m)+':'+String(x).padStart(2,'0');}
function dur(s){return s>=172800?Math.round(s/86400)+' days':s>=7200?(s/3600).toFixed(1)+' h':s>=120?Math.round(s/60)+' min':Math.round(s)+' s';}
function sz(b){return b>=1073741824?(b/1073741824).toFixed(1)+' GB':b>=1048576?(b/1048576).toFixed(1)+' MB':Math.round(b/1024)+' KB';}
function mb(m){return m>2048?(m/1024).toFixed(1)+' GB':m+' MB';}
// a status never rides on color alone: each tone has its own mark and always a label
const MARK={good:'&#10003;',warn:'&#9650;',crit:'&#10005;',idle:'&#9679;',live:'&#9679;'};
function pill(id,tone,text){const p=$(id);p.className='pill '+tone;p.innerHTML='<b>'+MARK[tone]+'</b><span>'+esc(text)+'</span>';}
function ptxt(tone,text){return '<span class="pill '+tone+'"><b>'+MARK[tone]+'</b><span>'+esc(text)+'</span></span>';}
function meter(id,pct,warnAt,critAt){const b=$(id);b.style.width=Math.max(0,Math.min(100,pct))+'%';
b.className=critAt&&pct>=critAt?'c':warnAt&&pct>=warnAt?'w':'';}
const AUTO={off:'Automatic recording is switched off',waiting:'Automatic: waiting for the boat to move',
starting:'Automatic: under way, recording starts in ',recording:'Automatic: recording this trip',
stopping:'Automatic: boat has stopped, recording closes in ',held:'Automatic: held off after a manual stop, until the boat has stopped',
blocked:'Automatic: waiting while another recording runs',retrying:'Automatic: recorder fault, trying again in '};
let recActive=false,recTrip=false,misses=0;
async function st(){let r;try{r=await(await fetch('/api/status')).json();misses=0;}
catch(e){if(++misses>1)pill('link','crit','No answer from the display');return;}
pill('link','good','Live');
$('fw').textContent=r.fw+'  -  up '+dur(r.uptimeS)+(r.ota===false?'  -  no WiFi update slot':'');
const c=r.rec;recActive=c.active;recTrip=c.active&&c.trip;
const b=$('recbtn');b.textContent=recActive?'Stop recording':'Record';b.className=recActive?'stop':'pri';
if(c.active){pill('rpill','live',c.trip?'Recording - automatic trip':'Recording - manual');
 $('rtime').textContent=hms(c.elapsedS);$('rtime').className='hero';$('rname').textContent=c.name;
 $('rpart').textContent=c.trip?'Part '+c.part+(c.nextPartS!==undefined?' - next part starts in '+hms(c.nextPartS):''):'';
 $('kmsg').textContent=num(c.frames);$('kavg').innerHTML=Math.round(c.avgFps)+'<small>msg/s</small>';
 $('know').innerHTML=num(c.fps)+'<small>msg/s</small>';$('ksz').innerHTML=sz(c.bytes)+'<small>'+(c.bps/1024).toFixed(1)+' KB/s</small>';
 $('ksrc').textContent=c.sources;$('kpgn').textContent=c.pgns;$('kdrop').textContent=num(c.drops);
 $('klast').textContent=c.cardLastsS?dur(c.cardLastsS):'-';
}else{pill('rpill','idle','Not recording');$('rtime').textContent='0:00';$('rtime').className='hero off';
 $('rname').innerHTML='&nbsp;';$('rpart').textContent='';
 ['kmsg','kavg','know','ksz','ksrc','kpgn','kdrop','klast'].forEach(k=>$(k).textContent='-');}
const a=r.auto;$('auto').textContent=(AUTO[a.state]||('Automatic: '+a.state))+(a.countdownS?hms(a.countdownS):'')
 +(a.restarts?'  (restarted '+a.restarts+' time'+(a.restarts>1?'s':'')+' after a fault)':'');
const le=c.lastEnd;$('rlast').innerHTML=le?'Last recording ended '+dur(le.agoS)+' ago: '+esc(le.why)+(le.error?' '+ptxt('crit','fault'):'')
 +' &middot; '+esc(le.name)+', '+num(le.frames)+' messages':(c.error?'<span class=err>'+esc(c.error)+'</span>':'');
$('cfps').innerHTML=num(r.can.rxFps)+'<small>msg/s</small>';meter('cload',r.can.loadPct,70,90);
$('cnote').textContent=r.can.loadPct+'% bus load - '+r.can.kbps+' kbit/s - '+r.can.state+(r.can.busOff?' - '+r.can.busOff+' bus-off':'');
const u=r.cloud;const ut=u.state=='uploading'?'live':u.state=='error'?'crit':u.pendingParts?'warn':'good';
pill('upill',ut,u.state=='uploading'?'Uploading':u.state=='error'?'Upload failed':u.pendingParts?u.pendingParts+' waiting':'Up to date');
meter('ubar',u.chunks?100*u.chunk/u.chunks:(u.state=='uploading'?2:0));
$('unote').innerHTML=(u.state=='uploading'&&u.file?esc(u.file)+(u.chunks?' - '+Math.round(100*u.chunk/u.chunks)+'%':'')+'<br>':'')
 +u.uploads+' uploaded since start-up, '+u.pendingParts+' waiting'+(u.err?'<br><span class=err>'+esc(u.err)+'</span>':'');
const f=r.fs;if(f.ready){$('dfree').innerHTML=mb(f.freeMB)+'<small>free</small>';const up=f.totalMB?100*f.usedMB/f.totalMB:0;
 meter('dbar',up,85,95);$('dnote').textContent=mb(f.usedMB)+' used of '+mb(f.totalMB);}
else{$('dfree').textContent='No card';meter('dbar',0);$('dnote').innerHTML=ptxt('crit','Card not mounted');}
const n=r.net;$('nip').textContent=n.ip;const q=n.rssi>=-60?'strong':n.rssi>=-72?'fair':'weak';
$('nnote').innerHTML=(n.sta?'WiFi signal '+q+' ('+n.rssi+' dBm)':'Own access point only')+'<br>'+esc(n.hostname)+'.local'+(n.ap?' - access point on':'');
if(r.mem)$('foot').textContent='Internal memory '+Math.round(r.mem.free/1024)+' KB free (largest block '+Math.round(r.mem.block/1024)
 +' KB, lowest since start-up '+Math.round(r.mem.minFree/1024)+' KB) - external '+Math.round(r.mem.psram/1024)+' KB free';
}
async function files(){try{const r=await(await fetch('/api/files')).json();
$('files').innerHTML='<tr><th>Name</th><th class=n>Length</th><th class=n>Messages</th><th class=n>Avg msg/s</th><th class=n>Size</th><th>Status</th><th></th></tr>'+
(r.files.length?r.files.slice().reverse().map(f=>'<tr><td>'+esc(f.name)+'</td><td class=n>'+(f.durationMs?hms(f.durationMs/1000):'')+
'</td><td class=n>'+(f.frames?num(f.frames):'')+'</td><td class=n>'+(f.durationMs>1000?Math.round(f.frames/(f.durationMs/1000)):'')+
'</td><td class=n>'+sz(f.size)+'</td><td>'+(f.recording?ptxt('live','Recording'):f.cloudId?ptxt('good','Uploaded'):ptxt('warn','Waiting'))+
'</td><td class=n><a href="/api/files/download?name='+encodeURIComponent(f.name)+'">Download</a>'+
(f.recording?'':' &nbsp; <a href=# onclick="del(\''+esc(f.name)+'\');return false">Delete</a>')+'</td></tr>').join('')
:'<tr><td class=e colspan=7>No recordings on the card yet.</td></tr>');
}catch(e){}}
async function del(n){if(!confirm('Delete '+n+' from the card?'))return;
await fetch('/api/files/delete?name='+encodeURIComponent(n),{method:'POST'});files();}
$('ota').addEventListener('submit',async ev=>{ev.preventDefault();
const m=$('otamsg');m.className='note';m.textContent='Uploading - leave this page open...';
const fd=new FormData(ev.target);
try{const r=await(await fetch('/api/ota',{method:'POST',body:fd})).json();
m.textContent=r.ok?'Installed - the display is restarting.':'Failed: '+r.error;
m.className=r.ok?'note':'err';}catch(e){m.textContent='Upload failed.';m.className='err';}});
async function cfg(){try{const r=await(await fetch('/api/settings')).json();
const f=$('cfg');
f.cloudUrl.value=r.cloudUrl;f.cloudNote.value=r.cloudNote;
f.cloudDelete.checked=r.cloudDelete;
f.cloudToken.placeholder=r.tokenSet?'(set - leave empty to keep)':'(not set)';
}catch(e){}}
$('cfg').addEventListener('submit',async ev=>{ev.preventDefault();
const f=ev.target,m=$('cfgmsg');
const b=new URLSearchParams();
b.set('cloudUrl',f.cloudUrl.value);b.set('cloudNote',f.cloudNote.value);
b.set('cloudDelete',f.cloudDelete.checked?'1':'0');
if(f.cloudToken.value)b.set('cloudToken',f.cloudToken.value);
const r=await(await fetch('/api/settings',{method:'POST',body:b})).json();
m.textContent=r.tokenSet?'Saved.':'Saved (no token yet).';f.cloudToken.value='';cfg();});
async function recToggle(){const m=$('recmsg');
if(recActive&&recTrip&&!confirm('This is the automatic trip recording. Stop it?\n\nAutomatic recording then stays off until the boat has been stopped for a few minutes.'))return;
m.textContent=recActive?'Stopping...':'Starting...';
const r=await(await fetch(recActive?'/api/record/stop':'/api/record/start',{method:'POST'})).json();
m.textContent=r.error||'';st();files();}
async function devs(){try{const r=await(await fetch('/api/devices')).json();
$('devs').innerHTML='<tr><th class=n>Address</th><th>Model</th><th>Serial</th><th>Software</th><th class=n>Maker code</th></tr>'+
(r.devices.length?r.devices.map(d=>'<tr><td class=n>'+d.sa+'</td><td>'+esc(d.model||'?')+'</td><td>'+esc(d.serial||'')+
'</td><td>'+esc(d.sw||'')+'</td><td class=n>'+d.mfr+'</td></tr>').join(''):'<tr><td class=e colspan=5>No devices heard yet.</td></tr>');
}catch(e){}}
async function cloudls(){const t=$('cloudfiles');
t.innerHTML='<tr><td class=e>Asking the repository...</td></tr>';
try{const q=await fetch('/api/cloud/list');const r=await q.json();
if(!q.ok){t.innerHTML='<tr><td class=err>'+esc(r.error||'failed')+'</td></tr>';return;}
const a=Array.isArray(r)?r:(r.recordings||[]);
t.innerHTML=a.length?'<tr><th>Name</th><th class=n>Messages</th><th class=n>Size</th><th>Uploaded</th><th>From</th><th>Notes</th></tr>'+
a.map(f=>'<tr><td>'+esc(f.name||f.id||'?')+'</td><td class=n>'+(f.frames?num(f.frames):'')+'</td><td class=n>'+(f.size?sz(f.size):'')+
'</td><td>'+esc(f.created?f.created.slice(0,16).replace('T',' '):'')+
'</td><td>'+esc(f.deviceId||'')+'</td><td>'+esc((f.notes||'')+(f.engine?' / '+f.engine:''))+'</td></tr>').join('')
:'<tr><td class=e>The repository is empty.</td></tr>';
}catch(e){t.innerHTML='<tr><td class=err>The repository did not answer.</td></tr>';}}
async function probe(){const t=$('cloudfiles');
t.innerHTML='<tr><td class=e>Testing...</td></tr>';
try{const r=await(await fetch('/api/cloud/probe')).json();
t.innerHTML='<tr><td><pre>'+esc(JSON.stringify(r,null,1))+'</pre></td></tr>';}
catch(e){t.innerHTML='<tr><td class=err>The test did not complete.</td></tr>';}}
st();files();cfg();devs();
setInterval(st,2000);setInterval(files,15000);setInterval(devs,15000);
</script></body></html>)html";
