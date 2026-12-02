"""Sensor test page   ->  http://localhost:8095
  python radar_view.py [board-ip]     Wi-Fi: relays the fds_node board's /api/state
  python radar_view.py COM3           USB: reads up to 3 targets from radar_usb (needs pyserial)
"""
import collections, json, sys, threading, time, urllib.request, webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from fall import FallWatch
from tracker import Follower, Speed, calibrate, correct

ARGS = [a for a in sys.argv[1:] if not a.startswith("--")]
BOARD = ARGS[0] if ARGS else "192.168.8.22"
PAGE = Path(__file__).with_name("radar.html")
CAL_FILE = Path(__file__).with_name("calibration.json")
SPOT_FILE = Path(__file__).with_name("ignored_spots.json")
FALL_FILE = Path(__file__).with_name("fall_settings.json")
ROOM_FILE = Path(__file__).with_name("room.json")
ROOM = {"depth": 3.6, "width": 3.0, "left": 1.5}   # m; left = from the radar to the wall on its left
MARGIN = 0.30   # m, readings this far past a wall are pulled back inside, further ones are ignored
SPOT_R = 0.45   # m, size of an ignored spot

USB = BOARD.upper().startswith("COM")


def in_room(x, y, room):
    """Position pulled inside the walls, or None if it is clearly outside."""
    x0, x1 = -room["left"], room["width"] - room["left"]
    if x < x0 - MARGIN or x > x1 + MARGIN or y < 0 or y > room["depth"] + MARGIN:
        return None
    return min(max(x, x0), x1), min(y, room["depth"])


class UsbRadar:
    """Reads the radar_usb lines in the background and answers like the board's /api/state."""
    def __init__(self, port):
        self.port, self.good, self.bad, self.bytes, self.last = port, 0, 0, 0, 0.0
        self.target, self.times, self.open = None, collections.deque(maxlen=60), False
        self.raw, self.hidden = None, 0
        self.how, self.age = "none", 0.0
        self.watch, self.falls = FallWatch(), collections.deque(maxlen=5)
        try:
            f = json.loads(FALL_FILE.read_text())
            self.watch.door, self.watch.confirm = tuple(float(q) for q in f["door"]), float(f["confirm"])
        except (OSError, ValueError, KeyError, TypeError):
            pass
        self.room = dict(ROOM)
        try:
            self.room.update({k: float(v) for k, v in json.loads(ROOM_FILE.read_text()).items() if k in ROOM})
        except (OSError, ValueError):
            pass
        self.tracker, self.speed, self.lock = Follower(), Speed(), threading.Lock()
        self.pts = collections.deque(maxlen=110)      # (raw x, raw y, filtered x, filtered y), about 10 s
        self.job, self.cal_msg = None, "Not calibrated."
        try:
            self.cal = {k: float(v) for k, v in json.loads(CAL_FILE.read_text()).items()}
            self.cal_msg = "Calibrated."
        except (OSError, ValueError):
            self.cal = {}
        try:
            self.spots = [(float(a), float(b)) for a, b in json.loads(SPOT_FILE.read_text())]
        except (OSError, ValueError, TypeError):
            self.spots = []
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        import serial
        while True:
            try:
                s = serial.Serial()
                s.port, s.baudrate, s.timeout, s.dtr, s.rts = self.port, 115200, 1, False, False
                s.open()
                self.open = True
                with s:
                    while True:
                        self.line(s.readline())
            except (serial.SerialException, OSError):
                self.open = False
                time.sleep(1)

    def line(self, raw):
        self.bytes += len(raw)
        if not raw.strip():
            return
        try:
            v = [float(q) for q in raw.decode("ascii").strip().split(",")]
            if len(v) != 9:
                raise ValueError("fields")
        except ValueError:
            self.bad += 1
            return
        self.good += 1
        self.last = time.time()
        self.times.append(self.last)
        with self.lock:
            self.process([(v[i] / 1000, v[i + 1] / 1000, v[i + 2]) for i in (0, 3, 6)])

    def process(self, seen):
        now = time.time()
        seen = [p for p in seen if p[0] != 0 or p[1] != 0]
        good = []
        for x, y, v in seen:
            inside = in_room(*correct(x, y, self.cal), self.room)
            if inside is None:
                continue
            cx, cy = inside
            if not any(((cx - a) ** 2 + (cy - b) ** 2) ** .5 < SPOT_R for a, b in self.spots):
                good.append((cx, cy, x, y, v))
        if self.job and good:
            near = min(good, key=lambda p: abs((p[0] ** 2 + p[1] ** 2) ** .5 - self.job["distance"]) + abs(p[0]))
            self.job["pts"].append((near[2], near[3]))
        if self.job and now > self.job["end"]:
            job, self.job = self.job, None
            cal, self.cal_msg = calibrate(job["pts"], job["distance"])
            if cal:
                self.cal = cal
                self.tracker.reset()
                CAL_FILE.write_text(json.dumps(cal))
        o, self.how, self.age = self.tracker.update([(p[0], p[1], p[4] / 100) for p in good], now)
        walk = self.speed.update(o if self.how == "live" else None, now)
        before = self.watch.state
        self.watch.update(o, self.how, now, self.tracker.machines, self.tracker.raw)
        if self.watch.state == "fall" and before != "fall":
            self.falls.appendleft({"time": time.strftime("%H:%M:%S"), "why": self.watch.reason, "pos": list(self.watch.fall_pos or (0, 0))})
        spot = o if self.how == "live" else self.watch.pos      # when still, stay at the last place
        none = {"present": False, "x": 0, "y": 0, "v": 0, "res": 0}
        self.raw = ([{"present": True, "x": round(p[0] * 1000), "y": round(p[1] * 1000), "v": p[4], "res": 0} for p in good] + [none] * 3)[:3]
        self.target = {"present": spot is not None, "x": round(spot[0] * 1000) if spot else 0, "y": round(spot[1] * 1000) if spot else 0,
                       "v": 0, "res": 0, "speed": round(walk, 2), "how": self.how, "age": round(self.age, 1)}
        self.hidden = len(seen) - len(good)
        if o and good and self.how == "live":
            n = min(good, key=lambda p: (p[0] - o[0]) ** 2 + (p[1] - o[1]) ** 2)
            self.pts.append((n[0], n[1], o[0], o[1]))

    def command(self, c):
        with self.lock:
            if c.get("ack"):
                self.watch.clear()
                self.tracker.reset()
                return
            if "confirm" in c or c.get("door_here"):
                w = self.watch
                if "confirm" in c:
                    v = float(c["confirm"])
                    if not 2 <= v <= 120:
                        raise ValueError("confirm")
                    w.confirm = v
                if c.get("door_here"):
                    if self.how != "live" or not w.pos:
                        raise ValueError("nobody is being followed")
                    w.door = (w.pos[0], w.pos[1], 0.7)
                FALL_FILE.write_text(json.dumps({"door": list(w.door), "confirm": w.confirm}))
                return
            if "room" in c:
                r = {k: float(c["room"][k]) for k in ROOM}
                if not (1 <= r["depth"] <= 8 and 1 <= r["width"] <= 12 and 0 <= r["left"] <= r["width"]):
                    raise ValueError("room")
                self.room = r
                ROOM_FILE.write_text(json.dumps(r))
                self.tracker.reset()
                return
            if c.get("ignore"):
                if self.target and self.target["present"] and self.how == "live":
                    self.spots.append((self.target["x"] / 1000, self.target["y"] / 1000))
                    SPOT_FILE.write_text(json.dumps(self.spots))
                    self.tracker.reset()
                return
            if c.get("clear_spots"):
                self.spots = []
                SPOT_FILE.unlink(missing_ok=True)
                return
            if c.get("reset"):
                self.cal, self.job, self.cal_msg = {}, None, "Calibration removed."
                CAL_FILE.unlink(missing_ok=True)
                self.tracker.reset()
                return
            d = float(c["distance"])
            if not 0.5 <= d <= 8:
                raise ValueError("distance")
            self.job = {"distance": d, "end": time.time() + 10, "pts": []}

    @staticmethod
    def jump(p):
        d = [((b[0] - a[0]) ** 2 + (b[1] - a[1]) ** 2) ** .5 for a, b in zip(p, p[1:])]
        return sum(d) / len(d) if d else 0.0

    def state(self):
        now = time.time()
        with self.lock:
            pts, target, raw = list(self.pts), self.target, self.raw
            job, msg, cal = self.job, self.cal_msg, bool(self.cal)
        if job:
            msg = f"Calibrating, {max(0, round(job['end'] - now))} s left. Sway gently."
        none = {"present": False, "x": 0, "y": 0, "v": 0, "res": 0}
        return {"mode": "usb", "cal": {"message": msg, "on": cal, "busy": bool(job)},
                "jump_raw": self.jump([p[:2] for p in pts]), "jump_filtered": self.jump([p[2:] for p in pts]),
                "raw": raw or [none] * 3, "spots": list(self.spots), "hidden": self.hidden, "false": dict(self.tracker.counts), "fall": self.watch.info(now), "falls": list(self.falls), "room": dict(self.room), "radar": {
            "bytes": self.bytes, "good": self.good, "bad": self.bad,
            "fps": sum(1 for t in list(self.times) if now - t < 2) / 2,
            "age_ms": int((now - self.last) * 1000) if self.last else 4294967295,
            "targets": [target or none, none, none]}}


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        code, kind = 200, "text/html; charset=utf-8"
        if self.path == "/":
            body = PAGE.read_bytes()
        elif self.path == "/api/state":
            kind = "application/json"
            try:
                if USB:
                    if not RADAR.open:
                        raise OSError("port not open")
                    body = json.dumps(RADAR.state()).encode()
                else:
                  with urllib.request.urlopen(f"http://{BOARD}/api/state", timeout=3) as r:
                      body = r.read()
            except OSError:
                code, body = 502, b"{}"
        else:
            code, body = 404, b"not found"
        try:
            self.send_response(code)
            self.send_header("Content-Type", kind)
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except ConnectionError:
            pass

    def do_POST(self):
        code, body = 200, b"{}"
        if self.path != "/api/cal" or not USB:
            code = 404
        elif self.headers.get("Content-Type") != "application/json":
            code = 415
        else:
            try:
                n = min(int(self.headers.get("Content-Length", 0)), 1000)
                RADAR.command(json.loads(self.rfile.read(n)))
            except (ValueError, KeyError, TypeError, AttributeError):
                code = 400
        self.send_response(code)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *a):
        pass


if __name__ == "__main__":
    server = ThreadingHTTPServer(("127.0.0.1", 8095), Handler)
    if USB:
        RADAR = UsbRadar(BOARD)
    print(f"Radar page: http://localhost:8095   (board {BOARD})   Ctrl+C to stop", flush=True)
    if "--no-open" not in sys.argv:
        webbrowser.open("http://localhost:8095")
    server.serve_forever()
