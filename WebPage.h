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
 * The Panbo logo in the header is a 268x92 PNG as a data URI (5 KB), made
 * from the supplied artwork with its navy lettering turned light so it reads
 * on the dark page; the wave colours are untouched. Replace the <img> in
 * <div id=logo> to change it.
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
#logo{display:flex;align-items:center;padding-right:16px;margin-right:2px;border-right:1px solid var(--line)}#logo img{height:46px;width:auto;display:block}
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
<header><div id=logo><img alt="Panbo - Marine Technology Hub" width=134 height=46 src="data:image/png;base64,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"></div>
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
