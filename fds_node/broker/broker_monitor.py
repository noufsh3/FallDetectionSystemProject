"""Broker dashboard for the fall-detection system (Python 3.8+, standard library only).

Shows what the Mosquitto broker is doing:
  * who is connected, who publishes and who subscribes (and to which topics)
  * every message it receives and which clients it forwards it to
  * whether it is receiving / forwarding right now, plus its own $SYS statistics

Where the information comes from (see mosquitto.conf):
  * live, from $SYS/broker/log/... (log_dest topic): clients connecting, disconnecting,
    subscribing and unsubscribing
  * live, from this monitor's own subscription to "#" (client id "broker-monitor"):
    every message and its contents. Who it is forwarded to is worked out from the
    subscription table, exactly the way the broker routes it.
  * from mosquitto.log (log_type all): which client published each topic. Mosquitto on
    Windows writes that file in blocks, so this part can lag a few seconds.

Run from this folder:
    python broker_monitor.py --start      # starts Mosquitto with mosquitto.conf too
    python broker_monitor.py              # Mosquitto already running from this folder
then open http://localhost:8090
"""
import argparse
import collections
import json
import os
import re
import socket
import struct
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
MONITOR_ID = "broker-monitor"
LOCK = threading.Lock()

# ----------------------------------------------------------------- state ---
clients = {}        # client id -> dict
topics = {}         # topic -> dict
feed = collections.deque(maxlen=80)          # recent broker activity
rate_in = collections.deque()                # times of messages received by the broker
rate_out = collections.deque()               # times of copies forwarded to subscribers
sys_stats = {}      # $SYS topic -> value
status = {"log": "not found", "log_path": "", "mqtt": "connecting", "broker_started": None,
          "broker_version": "", "live_log": 0.0, "file_log": 0.0, "started_by_monitor": False}


def client(cid):
    c = clients.get(cid)
    if c is None:
        c = clients[cid] = {"id": cid, "addr": "", "connected": False, "since": None, "left": None,
                            "reason": "", "keepalive": None, "subs": {}, "pub_topics": {},
                            "published": 0, "received": 0, "bytes_in": 0, "bytes_out": 0, "last": None}
    return c


def topic(name):
    t = topics.get(name)
    if t is None:
        t = topics[name] = {"topic": name, "publishers": {}, "delivered": {}, "count": 0, "bytes": 0,
                            "last": None, "payload": None, "retained": False}
    return t


def kind_of(cid):
    if cid == MONITOR_ID:
        return "this broker dashboard"
    if cid.startswith("fds-room-"):
        return "ESP32 node"
    if cid.startswith("WPF-Subscriber"):
        return "WPF dashboard"
    if cid.startswith(("mosq", "auto-")):
        return "command-line client"
    return ""


def add_feed(ts, kind, cid, text, topic_name=""):
    feed.appendleft({"t": ts, "kind": kind, "client": cid, "topic": topic_name, "text": text})


def matches(flt, name):
    """MQTT topic filter matching (+ and #), as the broker does it."""
    if name.startswith("$") and not flt.startswith("$"):
        return False
    fp, tp = flt.split("/"), name.split("/")
    for i, part in enumerate(fp):
        if part == "#":
            return True
        if i >= len(tp) or (part != "+" and part != tp[i]):
            return False
    return len(fp) == len(tp)


# ------------------------------------------------------ log line parsing ---
TS = r"^(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d|\d+): "
RE = {
    "start": re.compile(TS + r"mosquitto version (\S+) (starting|running)"),
    "conn": re.compile(TS + r"New client connected from (\S+) as (\S+) \(p(\d), c(\d), k(\d+)"),
    "disc": re.compile(TS + r"Client (\S+) (?:\[[^\]]*\] )?(?:disconnected|closed its connection|has exceeded timeout)[:.]?\s*(.*)$"),
    "sock": re.compile(TS + r"Socket error on client (\S+), disconnecting"),
    "subhdr": re.compile(TS + r"Received SUBSCRIBE from (\S+)"),
    "sub": re.compile(TS + r"(\S+) (\d) (\S+)$"),
    "unsubhdr": re.compile(TS + r"Received UNSUBSCRIBE from (\S+)"),
    "unsub": re.compile(TS + r"(\S+) (\S+)$"),
    "pubin": re.compile(TS + r"Received PUBLISH from (\S+) \(d\d, q(\d), r(\d), m\d+, '([^']*)', \.\.\. \((\d+) bytes\)\)"),
}


def parse_ts(s):
    if s.isdigit():
        return float(s)
    return time.mktime(time.strptime(s, "%Y-%m-%dT%H:%M:%S"))


def on_connect(ts, addr, cid, keepalive):
    c = client(cid)
    c.update(addr=addr, connected=True, since=ts, left=None, reason="", keepalive=keepalive, last=ts)
    c["subs"] = {}
    add_feed(ts, "connect", cid, f"connected from {addr}")


def on_disconnect(ts, cid, reason):
    c = client(cid)
    c.update(connected=False, left=ts, reason=reason or "disconnected")
    add_feed(ts, "disconnect", cid, f"disconnected: {reason}")


def on_subscribe(ts, cid, qos, flt):
    client(cid)["subs"][flt] = qos
    add_feed(ts, "subscribe", cid, f"subscribed to {flt} (QoS {qos})", flt)


def learn_publisher(m):
    """A 'Received PUBLISH from <client> ... '<topic>'' line: remember who publishes what."""
    cid, tname = m[2], m[5]
    t = topic(tname)
    t["publishers"][cid] = t["publishers"].get(cid, 0) + 1
    c = client(cid)
    c["pub_topics"][tname] = c["pub_topics"].get(tname, 0) + 1


def handle_file_line(line, initial):
    """A line from mosquitto.log. On the first read it rebuilds the current state; after that
    only 'who published what' is taken from it (the rest arrives live via $SYS/broker/log)."""
    line = line.rstrip("\r\n")
    m = RE["pubin"].match(line)
    if m:
        learn_publisher(m)
        return
    if not initial:
        return
    m = RE["start"].match(line)
    if m:
        if m[3] == "starting":   # a new broker run: forget the previous one
            clients.clear(); topics.clear(); feed.clear()
            status["broker_started"] = parse_ts(m[1])
        status["broker_version"] = m[2]
        return
    m = RE["conn"].match(line)
    if m:
        on_connect(parse_ts(m[1]), m[2], m[3], int(m[6]))
        return
    m = RE["disc"].match(line) or RE["sock"].match(line)
    if m:
        on_disconnect(parse_ts(m[1]), m[2], (m[3] if m.re is RE["disc"] else "socket error").strip().rstrip("."))
        return
    m = RE["subhdr"].match(line)
    if m:
        handle_file_line.pending = ("sub", m[2])
        return
    m = RE["unsubhdr"].match(line)
    if m:
        handle_file_line.pending = ("unsub", m[2])
        return
    pending = getattr(handle_file_line, "pending", None)
    if pending:
        m = RE["sub"].match(line)
        if pending[0] == "sub" and m and m[2] == pending[1]:
            on_subscribe(parse_ts(m[1]), m[2], int(m[3]), m[4])
            return
        m = RE["unsub"].match(line)
        if pending[0] == "unsub" and m and m[2] == pending[1]:
            client(m[2])["subs"].pop(m[3], None)


def handle_live_log(kind, line):
    """A log line published by the broker on $SYS/broker/log/<kind> (arrives immediately)."""
    status["live_log"] = time.time()
    line = line.strip()
    if kind == "M/subscribe":
        m = RE["sub"].match(line)
        if m:
            on_subscribe(parse_ts(m[1]), m[2], int(m[3]), m[4])
        return
    if kind == "M/unsubscribe":
        m = RE["unsub"].match(line)
        if m:
            client(m[2])["subs"].pop(m[3], None)
            add_feed(parse_ts(m[1]), "subscribe", m[2], f"unsubscribed from {m[3]}", m[3])
        return
    m = RE["conn"].match(line)
    if m:
        on_connect(parse_ts(m[1]), m[2], m[3], int(m[6]))
        return
    m = RE["disc"].match(line) or RE["sock"].match(line)
    if m:
        on_disconnect(parse_ts(m[1]), m[2], (m[3] if m.re is RE["disc"] else "socket error").strip().rstrip("."))


def handle_message(tname, payload, size, from_store):
    """Every message the broker receives reaches this monitor through its "#" subscription."""
    t = topic(tname)
    t["payload"] = payload[:600]
    if from_store:                 # a retained copy handed to the monitor when it subscribed
        t["retained"] = True
        return
    now = time.time()
    t["count"] += 1
    t["bytes"] += size
    t["last"] = now
    rate_in.append(now)
    publisher = next(iter(t["publishers"])) if len(t["publishers"]) == 1 else None
    if publisher:
        c = client(publisher)
        c["published"] += 1
        c["bytes_in"] += size
        c["last"] = now
    # route it like the broker: every connected client with a matching subscription gets a copy
    n = 0
    for c in clients.values():
        if not c["connected"] or c["id"] == MONITOR_ID:
            continue
        if any(matches(f, tname) for f in c["subs"]):
            t["delivered"][c["id"]] = t["delivered"].get(c["id"], 0) + 1
            c["received"] += 1
            c["bytes_out"] += size
            c["last"] = now
            n += 1
            rate_out.append(now)
    if not tname.endswith("/people") or t["count"] % 25 == 1:   # the 5 Hz stream is sampled
        who = publisher or "publisher not known yet"
        add_feed(now, "in", who, f"{size} B received → forwarded to {n} subscriber(s)", tname)


def follow_log(path):
    status["log_path"] = path
    pos, initial = 0, True
    while True:
        try:
            size = os.path.getsize(path)
        except OSError:
            status["log"] = "not found"
            time.sleep(1)
            continue
        if size < pos:
            pos, initial = 0, True            # file was replaced (broker restarted with --start)
        if size > pos:
            with open(path, "r", encoding="utf-8", errors="replace") as f:
                if initial:
                    # start from the last broker start-up in the file (or the last ~4 MB)
                    f.seek(max(0, size - 4_000_000))
                    text = f.read()
                    idx = text.rfind("starting\n")
                    text = text[text.rfind("\n", 0, idx) + 1:] if idx >= 0 else text
                else:
                    f.seek(pos)
                    text = f.read()
                pos = f.tell()
            with LOCK:
                for ln in text.splitlines():
                    handle_file_line(ln, initial)
            status["file_log"] = time.time()
            initial = False
        status["log"] = "following"
        time.sleep(0.5)


# ------------------------------------------- tiny MQTT client (payloads) ---
def _str(s):
    b = s.encode()
    return struct.pack(">H", len(b)) + b


def _packet(kind, body):
    out, n = bytearray([kind]), len(body)
    while True:
        b, n = n % 128, n // 128
        out.append(b | (0x80 if n else 0))
        if not n:
            break
    return bytes(out) + body


def _read(sock, n):
    buf = b""
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise ConnectionError("broker closed the connection")
        buf += chunk
    return buf


def mqtt_loop(host, port):
    while True:
        try:
            status["mqtt"] = "connecting"
            sock = socket.create_connection((host, port), timeout=5)
            sock.sendall(_packet(0x10, _str("MQTT") + bytes([4, 0x02]) + struct.pack(">H", 30) + _str(MONITOR_ID)))
            if _read(sock, 4)[3] != 0:
                raise ConnectionError("broker refused the monitor")
            sock.sendall(_packet(0x82, struct.pack(">H", 1) + _str("#") + b"\x00" + _str("$SYS/#") + b"\x00"))
            status["mqtt"] = "connected"
            sock.settimeout(1.0)
            last_ping = time.time()
            while True:
                if time.time() - last_ping > 20:
                    sock.sendall(b"\xc0\x00")
                    last_ping = time.time()
                try:
                    h = _read(sock, 1)[0]
                except socket.timeout:
                    continue
                mult, length = 1, 0
                while True:
                    b = _read(sock, 1)[0]
                    length += (b & 0x7F) * mult
                    mult *= 128
                    if not b & 0x80:
                        break
                body = _read(sock, length) if length else b""
                if h >> 4 != 3:
                    continue
                tl = struct.unpack(">H", body[:2])[0]
                tname = body[2:2 + tl].decode(errors="replace")
                off = 2 + tl + (2 if (h >> 1) & 3 else 0)
                raw = body[off:]
                payload = raw.decode(errors="replace")
                with LOCK:
                    if tname.startswith("$SYS/broker/log/"):
                        handle_live_log(tname[len("$SYS/broker/log/"):], payload)
                    elif tname.startswith("$SYS/"):
                        sys_stats[tname] = payload
                    else:
                        handle_message(tname, payload, len(raw), from_store=bool(h & 1))
        except Exception as e:  # noqa: BLE001 - keep retrying whatever happened
            status["mqtt"] = f"not connected ({e.__class__.__name__}: {e})"
            time.sleep(3)


# ------------------------------------------------------------------ http ---
def snapshot():
    now = time.time()
    with LOCK:
        for dq in (rate_in, rate_out):
            while dq and now - dq[0] > 10:
                dq.popleft()
        cl = sorted(clients.values(), key=lambda c: (not c["connected"], c["id"] == MONITOR_ID, c["id"]))
        out_clients = []
        for c in cl:
            role = []
            if c["pub_topics"]:
                role.append("publisher")
            if c["subs"]:
                role.append("subscriber")
            out_clients.append({**c, "subs": dict(c["subs"]), "pub_topics": dict(c["pub_topics"]),
                                "kind": kind_of(c["id"]), "role": " + ".join(role) or "connected only"})
        tp = [{**t, "publishers": dict(t["publishers"]), "delivered": dict(t["delivered"])}
              for t in sorted(topics.values(), key=lambda t: t["topic"])]
        return {
            "now": now, "status": dict(status),
            "rate_in": len(rate_in) / 10.0, "rate_out": len(rate_out) / 10.0,
            "clients": out_clients, "topics": tp, "feed": list(feed)[:60],
            "sys": {k[len("$SYS/broker/"):]: v for k, v in sys_stats.items()
                    if k.startswith("$SYS/broker/") and not k.startswith("$SYS/broker/log/")},
        }


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        if self.path.startswith("/api/state"):
            body = json.dumps(snapshot()).encode()
            ctype = "application/json"
        elif self.path in ("/", "/index.html"):
            body = PAGE.encode()
            ctype = "text/html; charset=utf-8"
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def find_mosquitto():
    for p in (r"C:\Program Files\mosquitto\mosquitto.exe", r"C:\Program Files (x86)\mosquitto\mosquitto.exe",
              "/usr/sbin/mosquitto", "/usr/local/sbin/mosquitto", "/opt/homebrew/sbin/mosquitto"):
        if os.path.exists(p):
            return p
    return "mosquitto"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--start", action="store_true", help="start Mosquitto with mosquitto.conf from this folder")
    ap.add_argument("--log", default=os.path.join(HERE, "mosquitto.log"), help="Mosquitto log file to follow")
    ap.add_argument("--host", default="127.0.0.1", help="broker address for reading payloads and $SYS")
    ap.add_argument("--port", type=int, default=1883)
    ap.add_argument("--http", type=int, default=8090, help="port of this dashboard")
    a = ap.parse_args()

    if a.start:
        if os.path.exists(a.log):
            os.replace(a.log, a.log + ".old")   # keep one previous log, start clean
        exe = find_mosquitto()
        print(f"Starting {exe} -c mosquitto.conf")
        proc = subprocess.Popen([exe, "-c", "mosquitto.conf"], cwd=HERE,
                                stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
        status["started_by_monitor"] = True
        time.sleep(1.0)
        if proc.poll() is not None:
            sys.exit("Mosquitto exited straight away - is another broker already using port 1883? "
                     "(Stop the Mosquitto Windows service, or run without --start.)")

    threading.Thread(target=follow_log, args=(a.log,), daemon=True).start()
    threading.Thread(target=mqtt_loop, args=(a.host, a.port), daemon=True).start()
    srv = ThreadingHTTPServer(("0.0.0.0", a.http), Handler)
    print(f"Broker dashboard: http://localhost:{a.http}   (log: {a.log})   Ctrl+C to stop")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


PAGE = r"""<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Broker · Mosquitto</title>
<style>
:root{--bg:#0b1626;--card:#13243a;--line:#26394b;--text:#f2f6fc;--sub:#8ea3ba;--ok:#43e6a0;--warn:#ffb03a;--bad:#ff3855;--blue:#45b7ff;--pur:#b48cff}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--text);font:14px "Segoe UI",system-ui,sans-serif;padding:16px}
h1{font-size:20px;margin:0}
h2{font-size:12px;letter-spacing:.08em;color:var(--sub);margin:0 0 10px;font-weight:600;text-transform:uppercase}
header{display:flex;flex-wrap:wrap;gap:10px;align-items:center;margin-bottom:14px}
.pill{border:1px solid var(--line);border-radius:14px;padding:4px 10px;font-size:12px;background:var(--card)}
.dot{display:inline-block;width:9px;height:9px;border-radius:50%;margin-right:6px;vertical-align:middle}
.card{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:12px;margin-bottom:14px}
.stats{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:10px;margin-bottom:14px}
.stat{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:10px}
.stat b{display:block;font-size:22px}.stat span{color:var(--sub);font-size:12px}
.big{font-size:16px;font-weight:600;padding:12px;border-radius:8px;margin-bottom:14px}
.okbg{background:#123326;color:var(--ok);border:1px solid #2b6b50}
.badbg{background:#3a1520;color:#ff8a99;border:1px solid var(--bad)}
.warnbg{background:#3a2a12;color:var(--warn);border:1px solid #7a5a22}
.two{display:grid;grid-template-columns:repeat(auto-fit,minmax(480px,1fr));gap:14px}
.wrap{overflow-x:auto}
table{width:100%;border-collapse:collapse;font-size:12px}
th,td{text-align:left;padding:5px 4px;border-bottom:1px solid var(--line);vertical-align:top}
th{color:var(--sub);font-weight:500}
.mono{font-family:Consolas,monospace}
.sub{color:var(--sub);font-size:12px}
.tag{display:inline-block;border-radius:8px;padding:1px 7px;font-size:11px;margin:1px 2px 1px 0;border:1px solid var(--line)}
.pub{color:var(--ok);border-color:#2b6b50}.subs{color:var(--blue);border-color:#2a5a80}
pre{white-space:pre-wrap;word-break:break-all;background:#0a1624;border:1px solid var(--line);border-radius:6px;padding:5px;margin:3px 0 0;font-size:11px;max-height:90px;overflow:auto}
.in{color:var(--ok)}.out{color:var(--blue)}.connect{color:var(--pur)}.disconnect{color:#ff8a99}.subscribe{color:var(--warn)}
#flow{display:flex;align-items:center;gap:10px;flex-wrap:wrap;margin-top:4px}
.node{background:#0a1624;border:1px solid var(--line);border-radius:8px;padding:8px 10px;min-width:150px}
.arrow{color:var(--sub);font-size:20px}
</style></head><body>
<header><h1>Broker · Mosquitto</h1>
<span class="pill" id="ver"></span><span class="pill" id="livePill"></span><span class="pill" id="logPill"></span><span class="pill" id="mqttPill"></span></header>
<div id="banner" class="big">–</div>
<div class="stats" id="stats"></div>
<div class="card"><h2>Who talks to whom (right now)</h2><div id="flow"></div></div>
<div class="card"><h2>Clients – who is publishing and who is subscribing</h2><div class="wrap"><table>
<thead><tr><th>client</th><th>role</th><th>connected</th><th>publishes to</th><th>subscribed to</th><th title="published by this client / forwarded to this client">msgs sent / received</th></tr></thead>
<tbody id="clients"></tbody></table></div></div>
<div class="two">
<div class="card"><h2>Topics – what the broker is receiving</h2><div class="wrap"><table>
<thead><tr><th>topic</th><th>from</th><th>forwarded to</th><th>msgs</th><th>last</th></tr></thead><tbody id="topics"></tbody></table></div></div>
<div class="card"><h2>Live activity <span class="sub">(the 5 Hz people stream is sampled; the broker dashboard's own copy is not counted)</span></h2><div class="wrap"><table>
<thead><tr><th>time</th><th>what</th><th>client</th><th>topic</th></tr></thead><tbody id="feed"></tbody></table></div></div>
</div>
<script>
const $=id=>document.getElementById(id);
const esc=s=>String(s??"").replace(/[&<>]/g,c=>({"&":"&amp;","<":"&lt;",">":"&gt;"}[c]));
const t=s=>s?new Date(s*1000).toLocaleTimeString():"–";
const ago=s=>s==null?"never":s<1?"now":s<60?Math.round(s)+" s ago":Math.round(s/60)+" min ago";
const pill=(el,ok,txt)=>el.innerHTML=`<span class="dot" style="background:${ok?"#43e6a0":"#ff3855"}"></span>${txt}`;
const short=tp=>tp.replace(/^fds\/room\/\d+\//,"…/");
async function tick(){
 let s;try{s=await(await fetch("/api/state",{cache:"no-store"})).json()}catch(e){$("banner").className="big badbg";$("banner").textContent="Broker dashboard script not running";return}
 const st=s.status,sy=s.sys;
 $("ver").textContent="Mosquitto "+(st.broker_version||sy["version"]||"?");
 const live=st.live_log&&s.now-st.live_log<120;
 pill($("logPill"),st.log==="following",st.log==="following"?"mosquitto.log: who publishes what (written in blocks, can lag)":"mosquitto.log not found – publishers unknown");
 pill($("livePill"),live||st.mqtt==="connected",live?"live broker log ($SYS/broker/log)":"no live broker log yet – needs  log_dest topic  in mosquitto.conf");
 pill($("mqttPill"),st.mqtt==="connected",st.mqtt==="connected"?"monitor connected to broker":"monitor: "+st.mqtt);
 const ext=s.clients.filter(c=>c.connected&&c.id!=="broker-monitor");
 const pubs=ext.filter(c=>c.published),subs=ext.filter(c=>Object.keys(c.subs).length);
 const b=$("banner");
 if(st.mqtt!=="connected"){b.className="big badbg";b.textContent="Broker not reachable on 127.0.0.1:1883 – is Mosquitto running? (python broker_monitor.py --start)"}
 else if(s.rate_in>0){b.className="big okbg";b.textContent=`Broker running – receiving ${s.rate_in.toFixed(1)} msg/s from ${pubs.length} publisher(s), forwarding ${s.rate_out.toFixed(1)} msg/s to subscribers. Mosquitto only routes messages; the processing happens on the ESP32.`}
 else{b.className="big warnbg";b.textContent=`Broker running but idle – nothing received in the last 10 s (${ext.length} client(s) connected${pubs.length?"":", no publisher"}).`}
 const n=k=>sy[k]??"–";
 $("stats").innerHTML=[["clients connected",n("clients/connected")],["received / 10 s",(s.rate_in*10)|0],["forwarded / 10 s",(s.rate_out*10)|0],
  ["msgs received (total)",n("messages/received")],["msgs sent (total)",n("messages/sent")],["retained msgs",n("retained messages/count")],["uptime",n("uptime")]]
  .map(([k,v])=>`<div class="stat"><b>${esc(v)}</b><span>${k}</span></div>`).join("");
 const nodeBox=(c,col)=>`<div class="node"><div style="color:${col};font-weight:600">${esc(c.kind||"client")}</div><div class="mono sub">${esc(c.id)}</div><div class="sub">${esc(c.addr)}</div></div>`;
 $("flow").innerHTML=(pubs.length?pubs.map(c=>nodeBox(c,"#43e6a0")).join(""):'<div class="node sub">no publisher connected</div>')
  +`<span class="arrow">→</span><div class="node" style="border-color:#b48cff"><div style="color:#b48cff;font-weight:600">Mosquitto broker</div><div class="sub">${s.rate_in.toFixed(1)} in/s · ${s.rate_out.toFixed(1)} out/s</div></div><span class="arrow">→</span>`
  +(subs.length?subs.map(c=>nodeBox(c,"#45b7ff")).join(""):'<div class="node sub">no subscriber connected</div>');
 $("clients").innerHTML=s.clients.map(c=>`<tr style="${c.connected?"":"opacity:.5"}"><td><div class="mono">${esc(c.id)}</div><div class="sub">${esc(c.kind)}</div></td>
  <td>${esc(c.role)}</td>
  <td>${c.connected?`<span class="in">yes</span> <span class="sub">since ${t(c.since)}<br>${esc(c.addr)}</span>`:`<span class="disconnect">no</span> <span class="sub">${esc(c.reason)} ${t(c.left)}</span>`}</td>
  <td>${Object.entries(c.pub_topics).map(([k,v])=>`<span class="tag pub mono" title="${v} messages">${esc(short(k))}</span>`).join("")||'<span class="sub">–</span>'}</td>
  <td>${Object.entries(c.subs).map(([k,q])=>`<span class="tag subs mono">${esc(k)} q${q}</span>`).join("")||'<span class="sub">–</span>'}</td>
  <td>${c.published} / ${c.received}</td></tr>`).join("")||'<tr><td colspan="6" class="sub">no clients yet</td></tr>';
 $("topics").innerHTML=s.topics.map(tp=>`<tr><td class="mono">${esc(tp.topic)}${tp.retained?' <span class="tag">retained</span>':""}${tp.payload?`<pre>${esc(tp.payload)}</pre>`:""}</td>
  <td>${Object.keys(tp.publishers).map(k=>`<div class="mono in">${esc(k)}</div>`).join("")||'<span class="sub">not known yet</span>'}</td>
  <td>${Object.entries(tp.delivered).map(([k,v])=>`<div class="mono out">${esc(k)} <span class="sub">×${v}</span></div>`).join("")||'<span class="sub">nobody subscribed</span>'}</td>
  <td>${tp.count}</td><td>${ago(tp.last?s.now-tp.last:null)}</td></tr>`).join("")||'<tr><td colspan="5" class="sub">nothing received yet</td></tr>';
 const W={in:"received",out:"forwarded",connect:"connected",disconnect:"disconnected",subscribe:"subscribed"};
 $("feed").innerHTML=s.feed.map(f=>`<tr><td>${t(f.t)}</td><td class="${f.kind}">${W[f.kind]}</td><td class="mono">${esc(f.client)}</td><td class="mono">${esc(f.topic)}<div class="sub">${esc(f.text)}</div></td></tr>`).join("")||'<tr><td colspan="4" class="sub">waiting for activity</td></tr>';
}
setInterval(tick,1000);tick();
</script></body></html>"""

if __name__ == "__main__":
    main()
