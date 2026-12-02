// publisher_page.h - the publisher dashboard, served by the ESP32 at http://<node IP>/
// Self-contained (no internet needed). It polls /api/state and can send commands to /api/cmd.
#pragma once

static const char PUBLISHER_PAGE[] = R"PAGE(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Publisher · ESP32 node</title>
<style>
:root{--bg:#0b1626;--card:#13243a;--line:#26394b;--text:#f2f6fc;--sub:#8ea3ba;--ok:#43e6a0;--warn:#ffb03a;--bad:#ff3855;--blue:#45b7ff}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--text);font:14px "Segoe UI",system-ui,sans-serif;padding:16px}
h1{font-size:20px;margin:0}
h2{font-size:12px;letter-spacing:.08em;color:var(--sub);margin:0 0 10px;font-weight:600;text-transform:uppercase}
h3{font-size:14px;margin:0 0 8px}
header{display:flex;flex-wrap:wrap;gap:10px;align-items:center;margin-bottom:14px}
.pill{border:1px solid var(--line);border-radius:14px;padding:4px 10px;font-size:12px;background:var(--card)}
.dot{display:inline-block;width:9px;height:9px;border-radius:50%;margin-right:6px;vertical-align:middle}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(330px,1fr));gap:14px}
.col{display:flex;flex-direction:column;gap:12px}
.card{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:12px}
.kv{display:grid;grid-template-columns:auto 1fr;gap:4px 12px;font-size:13px}
.kv span:nth-child(odd){color:var(--sub)}
.big{font-size:16px;font-weight:600;padding:10px;border-radius:8px;text-align:center}
.okbg{background:#123326;color:var(--ok);border:1px solid #2b6b50}
.badbg{background:#3a1520;color:#ff8a99;border:1px solid var(--bad)}
.warnbg{background:#3a2a12;color:var(--warn);border:1px solid #7a5a22}
table{width:100%;border-collapse:collapse;font-size:12px}
th,td{text-align:left;padding:4px 4px;border-bottom:1px solid var(--line);vertical-align:top}
th{color:var(--sub);font-weight:500}
pre{white-space:pre-wrap;word-break:break-all;background:#0a1624;border:1px solid var(--line);border-radius:6px;padding:6px;margin:4px 0 0;font-size:11px;max-height:120px;overflow:auto}
.mono{font-family:Consolas,monospace}
canvas{width:100%;background:#0a1624;border-radius:8px;border:1px solid var(--line)}
button{background:#1e3a5f;color:var(--text);border:1px solid #34465a;border-radius:6px;padding:5px 10px;cursor:pointer;font-size:12px}
button:hover{background:#294968}
input{background:#0a1624;color:var(--text);border:1px solid #34465a;border-radius:6px;padding:5px;width:70px}
.row{display:flex;gap:6px;flex-wrap:wrap;align-items:center;margin-top:6px}
.sub{color:var(--sub);font-size:12px}
.ok{color:var(--ok)}.bad{color:#ff8a99}.warn{color:var(--warn)}
</style></head><body>
<header>
  <h1>Publisher · ESP32-S3 node</h1>
  <span class="pill" id="room">Room –</span>
  <span class="pill" id="wifiPill"><span class="dot"></span>Wi-Fi</span>
  <span class="pill" id="brokerPill"><span class="dot"></span>Broker</span>
  <span class="pill sub" id="uptime"></span>
</header>
<div id="unreach" class="big badbg" style="display:none;margin-bottom:12px">Node not answering – is it powered and on this network?</div>
<div class="grid">
  <!-- GETTING -->
  <div class="col">
    <h2>1 · Getting (sensors)</h2>
    <div class="card"><h3>RD-03D radar <span class="sub" id="radarMode"></span></h3>
      <div class="kv" id="radarKv"></div>
      <table style="margin-top:8px"><thead><tr><th>slot</th><th>x (mm)</th><th>y (mm)</th><th>speed (cm/s)</th></tr></thead><tbody id="rawTargets"></tbody></table>
    </div>
    <div class="card"><h3>HX711 + 4 load cells (couch)</h3><div class="kv" id="scaleKv"></div>
      <div class="row"><button onclick="cmd('tare')" title="Couch must be empty">Tare (couch empty)</button>
        <input id="calKg" type="number" value="20" min="1"> kg <button onclick="cmd('cal '+calKg.value)">Calibrate</button></div>
    </div>
    <div class="card"><h3>Room (top view) <span class="sub">○ raw radar · ● tracked person</span></h3>
      <canvas id="room2d" width="420" height="500"></canvas>
      <div class="row"><button id="pEdit" onclick="poseEdit()">Move the radar</button><span class="sub" id="pHelp"></span></div>
      <div id="pBox" style="display:none">
        <div class="row">x <input id="pX" type="number" step="0.05" oninput="poseRead()"> z <input id="pZ" type="number" step="0.05" oninput="poseRead()"> facing <input id="pY" type="number" step="5" oninput="poseRead()">&deg;</div>
        <div class="row"><span class="sub">Faces:</span><button onclick="poseFace(270)">up &uarr;</button><button onclick="poseFace(0)">right &rarr;</button><button onclick="poseFace(90)">down &darr;</button><button onclick="poseFace(180)">left &larr;</button>
          <button onclick="poseTurn(-15)">turn left 15&deg;</button><button onclick="poseTurn(15)">turn right 15&deg;</button></div>
        <div class="row"><label><input id="pF" type="checkbox" style="width:auto" onchange="poseRead()"> swap left and right</label></div>
        <div class="row"><button onclick="poseSave()"><b>Save position</b></button><button onclick="poseStop()">Cancel</button><button onclick="cmd('radar default');poseStop()">Back to default</button></div>
      </div></div>
  </div>
  <!-- CONNECTION -->
  <div class="col">
    <h2>2 · Connection</h2>
    <div class="card"><div id="brokerBig" class="big">–</div>
      <div class="kv" style="margin-top:10px" id="mqttKv"></div></div>
    <div class="card"><h3>Wi-Fi</h3><div class="kv" id="wifiKv"></div></div>
    <div class="card"><h3>Processing on the node</h3><div class="kv" id="procKv"></div>
      <table style="margin-top:8px"><thead><tr><th>#</th><th>x, z (m)</th><th>dist</th><th>speed</th><th>state</th><th>zone</th></tr></thead><tbody id="people"></tbody></table>
      <div class="row"><span class="sub">Track:</span><button onclick="cmd('people 1')">1</button><button onclick="cmd('people 2')">2</button><button onclick="cmd('people 3')">3</button>
        <button onclick="cmd('ack')">Acknowledge fall</button><button onclick="cmd('reset_offset')">Reset couch offset</button></div>
      <div class="sub" id="cmdMsg"></div>
    </div>
  </div>
  <!-- SENDING -->
  <div class="col">
    <h2>3 · Sending (MQTT)</h2>
    <div class="card"><table><thead><tr><th>topic</th><th>sent</th><th>not sent</th><th>last</th></tr></thead><tbody id="topics"></tbody></table>
      <div class="sub" style="margin-top:6px">"not sent" = the broker was offline at that moment (the message is lost; QoS needs a connection).</div></div>
    <div class="card"><h3>Last message on each topic</h3><div id="payloads"></div></div>
    <div class="card"><h3>Send log <span class="sub">(people stream: 5 per second, only failures listed)</span></h3>
      <table><thead><tr><th>when</th><th>topic</th><th>bytes</th><th>result</th></tr></thead><tbody id="log"></tbody></table></div>
  </div>
</div>
<script>
const $=id=>document.getElementById(id);
const kv=(el,rows)=>{el.innerHTML=rows.map(([k,v])=>`<span>${k}</span><span>${v}</span>`).join("")};
const esc=s=>String(s).replace(/[&<>]/g,c=>({"&":"&amp;","<":"&lt;",">":"&gt;"}[c]));
const ago=ms=>ms>=4e9?"never":ms<1000?ms+" ms ago":ms<60000?(ms/1000).toFixed(1)+" s ago":Math.round(ms/60000)+" min ago";
const pill=(el,ok,text)=>{el.innerHTML=`<span class="dot" style="background:${ok?"#43e6a0":"#ff3855"}"></span>${text}`};
const STATE_COL={walking:"#43e6a0",still:"#45b7ff",on_couch:"#45b7ff",fall_suspected:"#ffb03a",fallen:"#ff3855"};
async function cmd(c){try{const r=await fetch("/api/cmd",{method:"POST",body:c});$("cmdMsg").textContent=`"${c}" sent to the node (${await r.text()}); the answer goes out on .../reply`;}catch(e){$("cmdMsg").textContent="could not send: "+e}}
let pe=null,last=null;
function poseShow(){$("pBox").style.display=pe?"block":"none";$("pEdit").style.display=pe?"none":"";$("pHelp").textContent=pe?"Click the map to place the radar (yellow).":""}
function poseEdit(){if(!last)return;const q=last.radar.pose;pe={x:q.x,z:q.z,yaw:q.yaw,flip_x:q.flip_x};poseFill();poseShow()}
function poseFill(){$("pX").value=pe.x.toFixed(2);$("pZ").value=pe.z.toFixed(2);$("pY").value=Math.round(pe.yaw);$("pF").checked=!!pe.flip_x;if(last)draw(last)}
function poseRead(){if(!pe)return;const n=(id,o)=>{const v=parseFloat($(id).value);return isFinite(v)?v:o};pe.x=n("pX",pe.x);pe.z=n("pZ",pe.z);pe.yaw=n("pY",pe.yaw);pe.flip_x=$("pF").checked?1:0;if(last)draw(last)}
function poseFace(a){pe.yaw=a;poseFill()}
function poseTurn(a){pe.yaw=(pe.yaw+a+360)%360;poseFill()}
function poseStop(){pe=null;poseShow();if(last)draw(last)}
function poseSave(){poseRead();cmd(`radar ${pe.x.toFixed(3)} ${pe.z.toFixed(3)} ${pe.yaw.toFixed(1)} ${pe.flip_x?1:0}`);poseStop()}
$("room2d").onclick=e=>{if(!pe)return;const cv=$("room2d"),b=cv.getBoundingClientRect(),pad=20,sc=Math.min((cv.width-2*pad)/2.91,(cv.height-2*pad)/3.55);
  const k=cv.width/b.width,X=((e.clientX-b.left)*k-pad)/sc,Z=((e.clientY-b.top)*k-pad)/sc;
  pe.x=Math.min(2.91,Math.max(0,X));pe.z=Math.min(3.55,Math.max(0,Z));poseFill()};
function draw(s){
  last=s;
  const cv=$("room2d"),g=cv.getContext("2d"),W=2.91,L=3.55,pad=20,sc=Math.min((cv.width-2*pad)/W,(cv.height-2*pad)/L);
  const P=(x,z)=>[pad+x*sc,pad+z*sc];
  g.clearRect(0,0,cv.width,cv.height);
  g.strokeStyle="#34465a";g.lineWidth=2;g.strokeRect(pad,pad,W*sc,L*sc);
  const box=(x0,x1,z0,z1,col,label)=>{const[a,b]=P(x0,z0);g.fillStyle=col;g.fillRect(a,b,(x1-x0)*sc,(z1-z0)*sc);g.fillStyle="#dce6f2";g.font="11px Segoe UI";g.fillText(label,a+3,b+13)};
  box(2.0,2.9,1.15,2.2,"rgba(229,57,53,.35)","couch (bed)");
  box(0.95,1.55,0.48,1.05,"rgba(255,170,0,.35)","chair 1");
  box(1.4,2.1,2.5,3.15,"rgba(255,170,0,.35)","chair 2");
  box(2.4,2.91,0.1,1.25,"rgba(120,140,160,.25)","door");
  const p=pe||s.radar.pose,yaw=p.yaw*Math.PI/180,f=[Math.cos(yaw),Math.sin(yaw)];let l=[-Math.sin(yaw),Math.cos(yaw)];if(p.flip_x)l=[-l[0],-l[1]];
  const[rx,rz]=P(p.x,p.z);
  g.fillStyle=pe?"rgba(255,210,80,.14)":"rgba(69,183,255,.08)";g.beginPath();g.moveTo(rx,rz);
  for(let a=-60;a<=60;a+=5){const t=a*Math.PI/180,d=6*sc;g.lineTo(rx+(f[0]*Math.cos(t)+l[0]*Math.sin(t))*d,rz+(f[1]*Math.cos(t)+l[1]*Math.sin(t))*d)}
  g.closePath();g.fill();
  g.fillStyle=pe?"#ffd24f":"#ff3855";g.fillRect(rx-6,rz-6,12,12);g.fillStyle="#ff8a99";g.fillText("RD-03D",rx+8,rz-6);
  g.strokeStyle="#dce6f2";g.lineWidth=1.5;
  for(const t of s.radar.targets){if(!t.present)continue;const X=t.x/1000,Y=t.y/1000;
    const[a,b]=P(p.x+f[0]*Y+l[0]*X,p.z+f[1]*Y+l[1]*X);g.beginPath();g.arc(a,b,9,0,7);g.stroke()}
  for(const q of (s.people.people||[])){const[a,b]=P(q.x,q.z);g.fillStyle=STATE_COL[q.state]||"#fff";g.beginPath();g.arc(a,b,7,0,7);g.fill();
    g.fillStyle="#fff";g.fillText(q.src==="weight"?"couch":"#"+q.id,a+9,b+4)}
}
async function tick(){
  let s;try{const r=await fetch("/api/state",{cache:"no-store"});s=await r.json();$("unreach").style.display="none";}catch(e){$("unreach").style.display="block";return}
  if(!s.radar)return;
  $("room").textContent=`Room ${s.room} · floor ${s.floor} · ${s.fw}`;
  $("uptime").textContent=`up ${Math.floor(s.now/3600000)}h ${Math.floor(s.now/60000)%60}m · heap ${Math.round(s.heap/1024)} kB`;
  pill($("wifiPill"),s.wifi.connected,s.wifi.connected?`Wi-Fi ${s.wifi.ssid} (${s.wifi.rssi} dBm)`:"Wi-Fi not connected");
  pill($("brokerPill"),s.mqtt.connected,s.mqtt.connected?"Broker connected":"Broker NOT connected");
  const r=s.radar,ok=r.age_ms<2000;
  $("radarMode").textContent=r.multi?"(multi-target mode)":"(single-target mode)";
  kv($("radarKv"),[["frames/s",`<b class="${ok?"ok":"bad"}">${r.fps.toFixed(1)}</b>`],["last frame",`<span class="${ok?"":"bad"}">${ago(r.age_ms)}</span>`],["good / bad frames",`${r.good} / ${r.bad}`],["bytes on the wire",r.bytes?`${r.bytes} <span class="sub mono">${r.last_hex}</span>`:'<b class="bad">0 – nothing arrives (power / wiring)</b>'],["mounted at",`x ${r.pose.x} m, z ${r.pose.z} m, facing ${r.pose.yaw}°`]]);
  $("rawTargets").innerHTML=r.targets.map((t,i)=>t.present?`<tr><td>${i+1}</td><td>${t.x}</td><td>${t.y}</td><td>${t.v}</td></tr>`:`<tr class="sub"><td>${i+1}</td><td colspan="3">empty</td></tr>`).join("");
  const c=s.scale,cok=c.seen&&c.age_ms<2000;
  kv($("scaleKv"),[["HX711",cok?'<b class="ok">answering</b>':'<b class="bad">not answering</b> (check 3V3, GND, GPIO4/5)'],["raw / median",`${c.raw} / ${c.median}`],["tare (zero)",c.tare],["counts per kg",c.counts_per_kg],["couch load",`<b>${c.kg.toFixed(1)} kg</b> ${c.occupied?'<span class="ok">occupied</span>':'<span class="sub">empty</span>'}`]]);
  const m=s.mqtt,big=$("brokerBig");
  big.className="big "+(m.connected?"okbg":"badbg");
  big.textContent=m.connected?"Connected to the broker – sending":"NOT connected to the broker – nothing is being delivered";
  kv($("mqttKv"),[["broker",`<span class="mono">${esc(m.uri)}</span>`],["client id",`<span class="mono">${m.client_id}</span>`],["subscribed to",`<span class="mono">${m.subscribed}</span> (commands)`],["connects / drops",`${m.connects} / ${m.drops}`],["last error",m.error?`<span class="bad">${esc(m.error)}</span>`:'<span class="sub">none</span>']]);
  const w=s.wifi;
  kv($("wifiKv"),[["network",esc(w.ssid)],["IP",w.ip||"–"],["signal",w.connected?`${w.rssi} dBm`:"–"],["drops",w.drops+(w.last_reason?` (last reason ${w.last_reason})`:"")]]);
  const pp=s.people,rs=s.room_status;
  kv($("procKv"),[["room status",`<b class="${rs==="FallRisk"?"bad":rs==="InBed"?"ok":"warn"}">${rs}</b>${s.attention?' <span class="warn">(checking a possible fall)</span>':""}`],["tracking",`up to ${pp.max_people} people`],["couch offset",`${pp.offset.x.toFixed(2)}, ${pp.offset.z.toFixed(2)} m`]]);
  $("people").innerHTML=(pp.people||[]).map(q=>`<tr><td>${q.src==="weight"?"couch":q.id}</td><td>${q.x.toFixed(2)}, ${q.z.toFixed(2)}</td><td>${q.dist.toFixed(2)} m</td><td>${q.speed.toFixed(2)}</td><td style="color:${STATE_COL[q.state]}">${q.state}</td><td>${q.zone}</td></tr>`).join("")||'<tr><td colspan="6" class="sub">nobody detected</td></tr>';
  $("topics").innerHTML=s.topics.map(t=>`<tr><td class="mono">${t.topic.split("/").pop()}</td><td>${t.sent}</td><td class="${t.offline+t.failed?"bad":""}">${t.offline+t.failed}</td><td>${ago(t.age_ms)}</td></tr>`).join("");
  $("payloads").innerHTML=s.topics.filter(t=>t.last).map(t=>`<div class="sub mono">${t.topic}</div><pre>${esc(t.last)}</pre>`).join("")||'<span class="sub">nothing sent yet</span>';
  const RES=['<span class="ok">sent</span>','<span class="bad">broker offline</span>','<span class="bad">failed</span>'];
  $("log").innerHTML=s.log.map(e=>`<tr><td>${ago(e.ago_ms)}</td><td class="mono">${e.topic}</td><td>${e.bytes}</td><td>${RES[e.result]}</td></tr>`).join("")||'<tr><td colspan="4" class="sub">nothing yet</td></tr>';
  draw(s);
}
setInterval(tick,500);tick();
</script></body></html>)PAGE";
