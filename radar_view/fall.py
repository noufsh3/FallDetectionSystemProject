"""Possible-fall rule on top of the one-person tracker. Units: metres, seconds.

  walking  -> still or vanished, suddenly   = "checking"
  burst    -> much faster than this person usually walks, then a sudden stop that lasts = "fall"
  straight -> walking a straight line, then gone in under 1 s (no slowing down), no movement for CONFIRM s = "fall"
  checking -> no movement for CONFIRM s     = "fall" (stays until acknowledged)
  checking -> walks on                      = cancelled
  vanished or still in the door zone        = "left"
  no movement in any other case             = "still", the character stays where it was last seen
"""
import math

WALK = 0.45         # m/s that counts as walking
STOP = 0.20         # m/s that counts as stopped
SUDDEN = 0.6        # s from 70 % of the walking speed down to STOP
CANCEL = 0.6        # m walked away from the spot cancels the check
FAST = 1.3          # m/s, never call anything slower than this a burst
IRREGULAR = 1.8     # times this person's usual walking speed
USUAL = 0.7         # m/s, assumed until enough walking has been seen
BURST_STOP = 1.0    # s, the burst must end this quickly
BURST_HOLD = 1.5    # s stopped within 0.35 m = fall
FREEZE = 0.6        # s without any changed reading = disappeared (under 1 s)
STRAIGHT = 0.85     # net distance / walked distance
VIEW = math.radians(56)     # beyond this angle the person simply left the radar's view
LEFT_AFTER = 2.0    # s without movement in the door zone = left the room


class FallWatch:
    def __init__(self, door=(1.2, 2.87, 0.7), confirm=5.0):
        self.door, self.confirm = door, confirm
        self.clear()

    def clear(self):
        self.state, self.pos, self.live_t = "none", None, None
        self.h, self.speeds, self.walked, self.check = [], [], False, None
        self.fall_t = self.fall_pos = None
        self.reason, self.burst, self.usual = "", None, []
        self.f, self.freeze, self.away = [], None, False

    def at_door(self, p):
        return p is not None and math.hypot(p[0] - self.door[0], p[1] - self.door[1]) < self.door[2]

    def _speed(self, t):
        h = [p for p in self.h if t - p[0] <= 0.5]
        dt = h[-1][0] - h[0][0] if len(h) > 1 else 0
        return math.hypot(h[-1][1] - h[0][1], h[-1][2] - h[0][2]) / dt if dt > 0.25 else 0.0

    def _straight_walk(self):
        """The last readings before a freeze: (speed, unit x, unit y) of a steady straight walk, or None."""
        h = self.f
        if len(h) < 8:
            return None
        end = h[-1][0]
        a = [p for p in h if end - p[0] <= 1.3]
        if a[-1][0] - a[0][0] < 0.8:
            return None
        sm = [(sum(q[0] for q in a[i:i + 3]) / 3, sum(q[1] for q in a[i:i + 3]) / 3, sum(q[2] for q in a[i:i + 3]) / 3) for i in range(len(a) - 2)]
        net = math.hypot(sm[-1][1] - sm[0][1], sm[-1][2] - sm[0][2])
        path = sum(math.hypot(q[1] - p[1], q[2] - p[2]) for p, q in zip(sm, sm[1:]))
        dt = sm[-1][0] - sm[0][0]
        if net < 0.4 or dt <= 0 or net / max(path, 0.01) < STRAIGHT:
            return None
        last = [q for q in sm if sm[-1][0] - q[0] <= 0.35]
        if len(last) < 3:
            return None
        v = net / dt
        vl = math.hypot(last[-1][1] - last[0][1], last[-1][2] - last[0][2]) / (last[-1][0] - last[0][0])
        if v < WALK or vl < 0.7 * v:        # slow, or already slowing down: a normal stop
            return None
        return v, (sm[-1][1] - sm[0][1]) / net, (sm[-1][2] - sm[0][2]) / net

    def _check_freeze(self, raw, t, machines):
        if raw is not None:
            if self.f and math.hypot(raw[0] - self.f[-1][1], raw[1] - self.f[-1][2]) > 0.5:
                self.f = []
            if self.f and t - self.f[-1][0] > 0.45:
                self.f = []
            self.f = [p for p in self.f if t - p[0] < 2] + [(t, raw[0], raw[1])]
            z = self.freeze
            if z and math.hypot(raw[0] - z["pos"][0], raw[1] - z["pos"][1]) > 0.3:
                self.freeze = None          # moving again
            elif z:
                z["moves"] += 1
                if z["moves"] > 8:
                    self.freeze = None      # small movements: standing there
            self.away = False
            return False
        if self.f and self.freeze is None and t - self.f[-1][0] >= FREEZE:
            w = self._straight_walk()
            x, y = self.f[-1][1], self.f[-1][2]
            t0 = self.f[-1][0]
            self.f = []
            if w:
                v, ux, uy = w
                ahead = [(x + ux * d, y + uy * d) for d in (0, 0.4, 0.8)]
                if any(self.at_door(q) for q in ahead):
                    return False
                if any(abs(math.atan2(q[0], q[1])) > VIEW for q in ahead[:2]):
                    self.away = True
                    self.check = None
                    return False
                if not self._at_machine((x, y), machines):
                    self.freeze = {"t": t0, "pos": (x, y), "v": v, "to": (x + ux * 0.3, y + uy * 0.3), "moves": 0}
        z = self.freeze
        if z and self._at_machine(z["pos"], machines):
            self.freeze = None
        elif z and t - z["t"] >= self.confirm:
            self.reason = f"Walking straight at {z['v']:.1f} m/s, then disappeared. No movement for {self.confirm:.0f} s"
            self.fall_pos, self.freeze = z["to"], None
            return True
        return False

    def usual_speed(self):
        u = sorted(self.usual)
        return u[len(u) // 2] if len(u) >= 20 else USUAL

    def _burst_speed(self, t):
        """Speed over the last 0.35 s, or 0 if it came from one or two radar jumps instead of real movement."""
        h = [p for p in self.h if t - p[0] <= 0.36]
        if len(h) < 4:
            return 0.0
        total = math.hypot(h[-1][1] - h[0][1], h[-1][2] - h[0][2])
        steps = sorted((math.hypot(b[1] - a[1], b[2] - a[2]) for a, b in zip(h, h[1:])), reverse=True)
        if total < 0.3 or steps[0] > 0.55 * sum(steps):
            return 0.0
        return total / (h[-1][0] - h[0][0])

    def _check_burst(self, live, v, t):
        b = self.burst
        if live:
            q = self._burst_speed(t)
            if q > max(FAST, IRREGULAR * self.usual_speed()):
                self.burst = {"t": t, "peak": max(q, b["peak"] if b else 0.0), "stop": None, "pos": None}
                return False
        if not b or self.at_door(self.pos):
            self.burst = None
            return False
        if b["stop"] is None:
            if v < STOP:
                b["stop"], b["pos"] = t, self.pos
            elif t - b["t"] > BURST_STOP:
                self.burst = None       # slowed down normally
            return False
        if math.hypot(self.pos[0] - b["pos"][0], self.pos[1] - b["pos"][1]) > 0.35:
            self.burst = None           # kept moving
            return False
        if t - b["stop"] >= BURST_HOLD:
            self.reason = f"Moved at {b['peak']:.1f} m/s (usual {self.usual_speed():.1f}), then stopped suddenly"
            self.burst = None
            return True
        return False

    def _forget(self):
        self.speeds, self.walked = [], False

    def _at_machine(self, pos, machines):
        return pos is not None and any(math.hypot(pos[0] - a, pos[1] - b) < 0.7 for a, b in machines)

    def update(self, o, how, t, machines=(), raw=None):
        """machines: places where the radar sees a fan or AC. Movement ending there is the radar switching target."""
        live = how == "live" and o is not None
        v = 0.0
        if live:
            if self.h and (t - self.h[-1][0] > 0.7 or math.hypot(o[0] - self.h[-1][1], o[1] - self.h[-1][2]) > 0.6):
                self.h = []         # gap or jump: not walking
                self._forget()
                self.burst = None
            self.h = [p for p in self.h if t - p[0] < 2] + [(t, o[0], o[1])]
            self.pos, self.live_t = (o[0], o[1]), t
            v = self._speed(t)
            far = [p for p in self.h if t - p[0] <= 1.5]
            if v > WALK and math.hypot(far[-1][1] - far[0][1], far[-1][2] - far[0][2]) > 0.4:
                self.walked = True
        if self.fall_t is None and self._check_freeze(raw, t, machines):
            self.fall_t, self.check, self.burst = t, None, None
        if self.burst and self._at_machine(self.burst["pos"], machines):
            self.burst = None
        if self.check and self._at_machine(self.check["pos"], machines):
            self.check = None
        if live and WALK < v < 1.3 and not self.burst:
            self.usual = (self.usual + [v])[-300:]
        if self.fall_t is None and self._check_burst(live, v, t):
            self.fall_t, self.fall_pos, self.check = t, self.pos, None
        self.speeds = [s for s in self.speeds if t - s[0] < 2.5] + [(t, v)]

        # did the walk just end, and how quickly?
        if self.walked and v < STOP:
            peak = max(s[1] for s in self.speeds)
            fast = [s[0] for s in self.speeds if s[1] >= 0.7 * peak]
            sudden = bool(fast) and t - fast[-1] <= SUDDEN
            self._forget()
            if sudden and self.fall_t is None and not self.at_door(self.pos):
                self.check = {"t": t, "pos": self.pos, "n": 0, "quiet": 0}

        if self.check:
            c = self.check
            c["n"] += 1
            c["quiet"] += not live
            if live and math.hypot(o[0] - c["pos"][0], o[1] - c["pos"][1]) > CANCEL:
                self.check = None
            elif t - c["t"] >= self.confirm:
                if c["quiet"] / c["n"] >= 0.6:
                    self.fall_t, self.fall_pos = t, c["pos"]
                    self.reason = "Stopped suddenly and has not moved since"
                self.check = None

        if self.fall_t is not None:
            self.state = "fall"
        elif self.check or self.freeze:
            self.state = "checking"
        elif self.away and not live:
            self.state = "away"
        elif live:
            self.state = "walking" if v > WALK else "here"
        elif self.pos is None:
            self.state = self.state if self.state == "left" else "none"
        elif self.at_door(self.pos) and t - self.live_t > LEFT_AFTER:
            self.state, self.pos = "left", None
        else:
            self.state = "still"
        return self.state

    def info(self, t):
        left = max(0.0, self.confirm - (t - self.freeze["t"])) if self.freeze else max(0.0, self.confirm - (t - self.check["t"])) if self.check else 0.0
        return {"state": self.state, "still_s": round(t - self.live_t, 1) if self.live_t else 0.0, "left_s": round(left, 1),
                "fall_s": round(t - self.fall_t) if self.fall_t is not None else 0, "door": list(self.door), "confirm": self.confirm,
                "reason": self.reason, "pos": list(self.fall_pos) if self.fall_pos else None, "usual": round(self.usual_speed(), 2)}


if __name__ == "__main__":  # self-test: whole chain, simulated radar messages
    import json, random, sys
    from tracker import Follower
    random.seed(7)

    def run(path, seconds, note):
        """path(t) -> (x, y, mode); mode: live, frozen (radar repeats a point) or gone"""
        f, w, seen, last = Follower(), FallWatch(), [], None
        for i in range(int(seconds * 11)):
            t = i / 11
            x, y, mode = path(t)
            if mode == "live":
                last = (x + random.gauss(0, .02), y + random.gauss(0, .02), random.choice([0, .08, -.08]))
            pts = [] if mode == "gone" or last is None else [last if mode == "live" else (last[0], last[1], 0.0)]
            o, how, _ = f.update(pts, t)
            s = w.update(o, how, t, f.machines, f.raw)
            if not seen or seen[-1][1] != s:
                seen.append((round(t, 1), s))
        print(f"{note:44s}", "FALL" if any(s == "fall" for _, s in seen) else "no alarm", "|", " ".join(f"{t}:{s}" for t, s in seen))

    walk = lambda t: (1 - .9 * t, 1.6)
    run(lambda t: (*walk(min(t, 2.5)), "live" if t < 2.5 else "frozen"), 14, "walk, sudden stop, no movement")
    run(lambda t: (*walk(min(t, 2.0)), "live" if t < 2.0 else "gone"), 14, "walk, vanish in the room")
    run(lambda t: (*walk(min(t, 2.5)), "live"), 14, "walk, stop, standing and swaying")
    run(lambda t: (*walk(min(t, 2.5) if t < 5 else t - 2.5), "live" if t < 2.5 or t > 5 else "frozen") if t < 5.8 else (*walk(3.3), "live"), 14, "walk, pause 2.5 s, walk on")
    run(lambda t: (-1 + (.9 * t - .15 * t * t if t < 3 else 1.35), 2.2, "live" if t < 3.4 else "frozen"), 16, "walk, slow down gently, stay still")
    run(lambda t: (-.6 + .7 * t, 2.8, "live" if t < 2.7 else "gone"), 14, "walk out of the door")
    def fall(t):        # walks at 0.6 m/s, lurches 0.8 m in 0.4 s, then stays there
        return 1.2 - .6 * min(t, 4), 1.2 + .8 * min(max(t - 4, 0) / .4, 1)
    run(lambda t: (*fall(t), "live"), 12, "lurch fast, then stop (still moving a little)")
    run(lambda t: (*fall(t), "live" if t < 4.5 else "frozen"), 12, "lurch fast, then no movement")
    run(lambda t: (1.2 - .6 * min(t, 4), 1.2 + .6 * max(t - 4, 0) if t < 6 else 2.4, "live"), 12, "normal walk, turn, stop")
    run(lambda t: (.3 * (int(t * 2) % 2) * 1.2, 2.0, "live"), 20, "radar jumping 0.36 m back and forth")
    run(lambda t: (0, 1.0 + (1.6 * t if t < 1.2 else 1.92 + .4 * min(t - 1.2, 3)), "live") if t > .0 else (0, 1, "live"), 10, "hurry, then slow to a walk")
    run(lambda t: (1 - .7 * min(t, 3), 2.0, "live" if t < 3 else "frozen"), 12, "straight walk, radar freezes mid-walk")
    run(lambda t: (0, 1 + .7 * min(t, 3), "live" if t < 3 else "gone"), 12, "straight walk away, vanishes mid-walk")
    run(lambda t: (.8 * math.cos(t), 2 + .8 * math.sin(t), "live" if t < 4.3 else "frozen"), 12, "gentle curve, freezes (counts as straight)")
    run(lambda t: (.2 + .7 * min(t, 2.2), 1.0, "live" if t < 2.2 else "gone"), 12, "walks sideways out of the radar's view")
    run(lambda t: (1 - .7 * t if t < 2 else -.4 if t < 6 else max(-.4 - .7 * (t - 6), -1.2), 2.0, "live" if t < 2 or t > 6 else "gone"), 12, "straight walk, gone 4 s, walks on")
    run(lambda t: (1 - .7 * t if t < 2 else -.4 if t < 6 else max(-.4 - .7 * (t - 6), -1.2), 2.0, "live" if t < 2 or t > 6 else "frozen"), 12, "straight walk, frozen 4 s, walks on")
    run(lambda t: (1 - .7 * t, 2.0, "live" if not 2 < t < 3 else "frozen"), 3.9, "straight walk, 1 s radar dropout, walks on")
    run(lambda t: (0.2, 2 + .02 * math.sin(t), "live" if t < 4 else "frozen"), 30, "standing, then still for a long time")
