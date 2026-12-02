"""One-person radar tracker (pure Python). Units: metres, seconds.

For every radar message:
  1. correct    range and angle offsets from the calibration
  2. validate   drop points outside the radar's range or view
  3. gate       compare with the prediction; far points are ignored until they repeat
  4. Kalman     position + velocity; angle is trusted less than range, more so when far away
  5. adapt      if recent readings are noisy, trust them less
"""
import math

RANGE_SIGMA = 0.07          # m
ANGLE_SIGMA = math.radians(3)
ACCEL = 4.0                 # m/s2, how hard a person may change speed
MAX_RANGE, MIN_RANGE = 8.0, 0.2
MAX_ANGLE = math.radians(65)
MAX_SPEED = 2.5             # m/s, nobody walks faster indoors
NEAR = 0.5                  # m, points this close to the prediction are always used
GATE = 11.8                 # squared, about 99.7 %
REACQUIRE = 3               # far points in a row (about 0.3 s) before the track jumps
HOLD_S = 2.0                # keep the last position this long without readings


class Tracker:
    def __init__(self):
        self.reset()

    def reset(self):
        self.s = None       # [x, y, vx, vy]
        self.P = None
        self.t = self.seen = None
        self.far = []
        self.noise = 1.0
        self.rejected = 0

    @staticmethod
    def _cov(x, y, scale):
        r = max(math.hypot(x, y), 0.3)
        ux, uy = x / r, y / r
        a, b = RANGE_SIGMA ** 2 * scale, (max(r, 0.8) * ANGLE_SIGMA) ** 2 * scale
        return a * ux * ux + b * uy * uy, (a - b) * ux * uy, a * uy * uy + b * ux * ux

    def _start(self, x, y, t):
        self.s = [x, y, 0.0, 0.0]
        rxx, rxy, ryy = self._cov(x, y, 1.0)
        self.P = [[rxx, rxy, 0, 0], [rxy, ryy, 0, 0], [0, 0, 0.5, 0], [0, 0, 0, 0.5]]
        self.t = self.seen = t
        self.far = []

    def _predict(self, t):
        dt = min(max(t - self.t, 0.0), 1.0)
        self.t = t
        s, P = self.s, self.P
        s[0] += s[2] * dt
        s[1] += s[3] * dt
        F = [[1, 0, dt, 0], [0, 1, 0, dt], [0, 0, 1, 0], [0, 0, 0, 1]]
        FP = [[sum(F[i][k] * P[k][j] for k in range(4)) for j in range(4)] for i in range(4)]
        P = [[sum(FP[i][k] * F[j][k] for k in range(4)) for j in range(4)] for i in range(4)]
        q = ACCEL ** 2
        for i in (0, 1):
            P[i][i] += q * dt ** 4 / 4
            P[i][i + 2] += q * dt ** 3 / 2
            P[i + 2][i] += q * dt ** 3 / 2
            P[i + 2][i + 2] += q * dt ** 2
        self.P = P

    def update(self, x, y, t):
        """Feed one reading (x, y may be None = nobody). Returns (x, y, vx, vy) or None."""
        ok = x is not None
        if ok:
            r = math.hypot(x, y)
            ok = MIN_RANGE <= r <= MAX_RANGE and abs(math.atan2(x, y)) <= MAX_ANGLE
        if self.s is None:
            if ok:
                self._start(x, y, t)
            return tuple(self.s) if self.s else None
        if t - self.seen > HOLD_S:
            self.reset()
            if ok:
                self._start(x, y, t)
            return tuple(self.s) if self.s else None
        if not ok:
            # nobody seen: hold still instead of coasting away
            self.s[2] *= 0.8
            self.s[3] *= 0.8
            self.t = t
            return tuple(self.s)
        self._predict(t)
        rxx, rxy, ryy = self._cov(x, y, self.noise)
        P, s = self.P, self.s
        dx, dy = x - s[0], y - s[1]
        a, b, d = P[0][0] + rxx, P[0][1] + rxy, P[1][1] + ryy
        det = a * d - b * b
        m2 = (d * dx * dx - 2 * b * dx * dy + a * dy * dy) / det
        self.noise += 0.03 * (min(max(m2 * self.noise / 2, 0.5), 6.0) - self.noise)
        if m2 > GATE and math.hypot(dx, dy) > NEAR:
            self.rejected += 1
            if self.far and math.hypot(x - self.far[-1][0], y - self.far[-1][1]) > 0.6:
                self.far = []
            self.far.append((x, y))
            s[2] *= 0.7
            s[3] *= 0.7
            self.seen = t
            if len(self.far) >= REACQUIRE:
                pts = self.far
                self._start(sorted(p[0] for p in pts)[len(pts) // 2], sorted(p[1] for p in pts)[len(pts) // 2], t)
            return tuple(self.s)
        self.far = []
        self.seen = t
        K = [[(P[i][0] * d - P[i][1] * b) / det, (P[i][1] * a - P[i][0] * b) / det] for i in range(4)]
        for i in range(4):
            s[i] += K[i][0] * dx + K[i][1] * dy
        self.P = [[P[i][j] - K[i][0] * P[0][j] - K[i][1] * P[1][j] for j in range(4)] for i in range(4)]
        self._limit()
        return tuple(s)

    def _limit(self):
        v = math.hypot(self.s[2], self.s[3])
        if v > MAX_SPEED:
            self.s[2] *= MAX_SPEED / v
            self.s[3] *= MAX_SPEED / v


class Speed:
    """Walking speed in any direction: straight-line fit through the last second of positions."""
    WINDOW, STILL = 1.0, 0.15       # s, m/s (below this counts as standing still)

    def __init__(self):
        self.h = []
        self.v = 0.0

    def update(self, pos, t):
        if pos is None:
            self.h, self.v = [], 0.0
            return 0.0
        if self.h and (t - self.h[-1][0] > 0.5 or math.hypot(pos[0] - self.h[-1][1], pos[1] - self.h[-1][2]) > 0.6):
            self.h = []             # gap or jump to another spot: not walking
        self.h.append((t, pos[0], pos[1]))
        self.h = [p for p in self.h if t - p[0] <= self.WINDOW]
        if len(self.h) < 5:
            return 0.0 if self.v < self.STILL else self.v
        n = len(self.h)
        mt, mx, my = (sum(p[k] for p in self.h) / n for k in range(3))
        d = sum((p[0] - mt) ** 2 for p in self.h)
        vx = sum((p[0] - mt) * (p[1] - mx) for p in self.h) / d
        vy = sum((p[0] - mt) * (p[2] - my) for p in self.h) / d
        self.v += 0.4 * (min(math.hypot(vx, vy), 3.0) - self.v)
        return 0.0 if self.v < self.STILL else self.v



class Follower:
    """Follows one person and throws out the radar's two kinds of false target.

    Machine (fan, AC, lamp): strong Doppler speed, but the position does not move with it.
    Frozen: the radar repeats an old position with zero speed. It could be a very still
            person or an empty place, so it is reported as "last seen", not as live.
    """
    JOIN, LOST = 0.8, 1.0           # m, s
    MIN_AGE = 1.0                   # s a new target is watched before it is shown
    MACHINE = 0.35                  # share of mismatching frames that marks a machine
    FRESH = 0.45                    # share of changing frames needed to count as live
    WALKED, STAYED = 0.6, 0.3       # m in 2 s, for switching to another target
    KEEP = 15.0                     # s to show "last seen"

    def __init__(self):
        self.reset()

    def reset(self):
        self.tracks, self.pick, self.ids = [], None, 0
        self.last = None            # (position, time) of the last live sighting
        self.counts = {"machine": 0, "frozen": 0}
        self.raw = None             # latest changed radar reading of the followed target, or None
        self.machines = []          # positions of machine-like targets

    @staticmethod
    def _travel(tr, t, look=2.0):
        h = [p for p in tr["h"] if t - p[0] <= look]
        return math.hypot(h[-1][1] - h[0][1], h[-1][2] - h[0][2]) if len(h) > 5 else 0.0

    def _judge(self, tr, t):
        far = [p for p in tr["h"] if t - p[0] <= 3.0]
        near = [p for p in tr["h"] if t - p[0] <= 1.5]
        tr["machine"] = sum(p[3] for p in far) / len(far) > self.MACHINE
        fresh = sum(p[4] for p in near) / len(near)
        if tr["frozen"]:
            tr["frozen"] = not (len(near) > 8 and fresh > 0.6 and (self._travel(tr, t) > 0.15 or sum(p[5] for p in near) > 3))
        else:
            tr["frozen"] = fresh < self.FRESH

    def update(self, pts, t):
        """pts: (x, y, doppler m/s). Returns (position or None, "live" / "last" / "none", seconds since seen)."""
        pairs = []
        for i, p in enumerate(pts):
            for k, tr in enumerate(self.tracks):
                d = math.hypot(p[0] - tr["o"][0], p[1] - tr["o"][1])
                if d < self.JOIN:
                    pairs.append((d + (0.3 if (abs(p[2]) > 0.6) != tr["machine"] else 0.0), i, k))
        used_p, used_t = set(), set()
        for d, i, k in sorted(pairs):
            if i in used_p or k in used_t:
                continue
            used_p.add(i)
            used_t.add(k)
            tr, (x, y, v) = self.tracks[k], pts[i]
            o = tr["f"].update(x, y, t)
            if not o:
                continue
            if math.hypot(o[0] - x, o[1] - y) > 0.6:    # the filter overshot: go back to the radar's reading
                tr["f"]._start(x, y, t)
                o = tuple(tr["f"].s)
            # how fast did the distance really change over about half a second?
            old = next((q for q in tr["h"] if t - q[0] <= 0.6), tr["h"][-1])
            dt = t - old[0]
            real = abs(math.hypot(o[0], o[1]) - math.hypot(old[1], old[2])) / dt if dt > 0.15 else abs(v)
            mism = abs(v) > 0.6 and abs(abs(v) - real) > 0.5
            fresh = math.hypot(x - tr["raw"][0], y - tr["raw"][1]) > 0.003
            tr["raw"], tr["o"], tr["t"] = (x, y), o, t
            tr["h"] = [q for q in tr["h"] if t - q[0] < 3.2] + [(t, o[0], o[1], mism, fresh, 0.05 < abs(v) < 2.4)]
            self._judge(tr, t)
        for i, (x, y, v) in enumerate(pts):
            if i not in used_p:
                f = Tracker()
                o = f.update(x, y, t)
                if o:
                    self.ids += 1
                    self.tracks.append({"id": self.ids, "f": f, "o": o, "t": t, "t0": t, "raw": (x, y), "machine": False,
                                        "frozen": True, "h": [(t, o[0], o[1], abs(v) > 0.6, False, False)]})
        self.tracks = [tr for tr in self.tracks if t - tr["t"] < self.LOST]
        seen = [tr for tr in self.tracks if t - tr["t0"] >= self.MIN_AGE]
        self.machines = [tr["o"][:2] for tr in self.tracks if tr["machine"]]
        self.counts = {"machine": sum(tr["machine"] for tr in seen), "frozen": sum(tr["frozen"] and not tr["machine"] for tr in seen)}
        live = [tr for tr in seen if not tr["machine"] and not tr["frozen"]]
        now = next((tr for tr in live if tr["id"] == self.pick), None)
        best = max(live, key=lambda tr: self._travel(tr, t), default=None)
        if now is None or (best is not now and self._travel(best, t) > self.WALKED and self._travel(now, t) < self.STAYED):
            now = best
        # also while the target counts as frozen, so new movement is noticed at once
        mine = now or next((tr for tr in seen if tr["id"] == self.pick and not tr["machine"]), None)
        if mine is None:    # the person was lost: a new target that really walks counts at once
            mine = next((tr for tr in self.tracks if not tr["machine"] and t - tr["t0"] >= 0.4
                         and sum(q[3] for q in tr["h"]) < 0.2 * len(tr["h"]) and self._travel(tr, t) > 0.2), None)
        self.raw = mine["raw"] if mine and mine["t"] == t and mine["h"][-1][4] else None
        if now:
            self.pick, self.last = now["id"], (now["o"], t)
            return now["o"], "live", 0.0
        if self.last and t - self.last[1] < self.KEEP:
            return self.last[0], "last", t - self.last[1]
        self.last = None
        return None, "none", 0.0


def correct(x, y, cal):
    r = math.hypot(x, y)
    if r == 0:
        return x, y
    a = math.atan2(x, y) + cal.get("angle", 0.0)
    r = max(r + cal.get("range", 0.0), 0.0)
    return r * math.sin(a), r * math.cos(a)


def calibrate(points, distance):
    """points: raw (x, y) while one person stood straight ahead at `distance`. -> (cal or None, message)"""
    if len(points) < 40:
        return None, "Not enough readings. Stay in front of the radar, sway gently and try again."
    med = lambda v: sorted(v)[len(v) // 2]
    rs = [math.hypot(x, y) for x, y in points]
    an = [math.atan2(x, y) for x, y in points]
    r, a = med(rs), med(an)
    sr, sa = med([abs(v - r) for v in rs]), med([abs(v - a) for v in an])
    info = f"Radar saw {r:.2f} m at {math.degrees(a):+.0f} degrees."
    if abs(math.degrees(a)) > 25:
        return None, info + " That is too far to the side: turn the radar so its gold squares face you. Nothing was changed."
    if sr > 0.3 or math.degrees(sa) > 15:
        return None, info + " The readings were too jumpy. Clear the area and try again. Nothing was changed."
    if abs(distance - r) > 0.8:
        return None, info + " That is too far from the true distance to be a small error. Nothing was changed."
    return {"range": distance - r, "angle": -a}, info + f" Corrected by {distance - r:+.2f} m and {-math.degrees(a):+.0f} degrees."


if __name__ == "__main__":  # self-test on simulated data
    import random
    random.seed(4)

    def run(name, path, seconds, ghost=0.12, miss=0.1):
        tr, er, ef, sr, sf, pr, pf = Tracker(), [], [], [], [], None, None
        for i in range(int(seconds * 11)):
            t = i / 11
            tx, ty = path(t)
            r, a = math.hypot(tx, ty) + random.gauss(0, .10), math.atan2(tx, ty) + random.gauss(0, math.radians(7))
            m = (r * math.sin(a), r * math.cos(a))
            if random.random() < ghost:
                m = (random.uniform(-2, 2), random.uniform(.4, 5))
            o = tr.update(None, None, t) if random.random() < miss else tr.update(m[0], m[1], t)
            if i < 22 or not o:
                continue
            er.append(math.hypot(m[0] - tx, m[1] - ty)); ef.append(math.hypot(o[0] - tx, o[1] - ty))
            if pr:
                sr.append(math.hypot(m[0] - pr[0], m[1] - pr[1])); sf.append(math.hypot(o[0] - pf[0], o[1] - pf[1]))
            pr, pf = m, o
        av, hi = lambda v: sum(v) / len(v), max
        print(f"{name:14s} error raw {av(er):.2f} -> {av(ef):.2f} m (worst {hi(er):.2f} -> {hi(ef):.2f}), jump raw {av(sr):.2f} -> {av(sf):.3f} m")

    run("standing 2 m", lambda t: (0, 2), 60)
    run("standing 4 m", lambda t: (1, 4), 60)
    run("walking", lambda t: (1.2 * math.sin(t * .6), 2.5 + math.cos(t * .4)), 60)
    run("fast sideways", lambda t: (1.4 * math.sin(t * .9), 2.5), 60)
    # a fan, plus a person who walks, then leaves at 25 s while the radar keeps a frozen copy
    fo, st = Follower(), []
    ok = tot = empty = 0
    for i in range(660):
        t = i / 11
        px, py = 1.2 * math.sin(t * .6), 2.3 + .6 * math.cos(t * .4)
        pts = [(-0.71 + random.gauss(0, .02), 1.38 + random.gauss(0, .02), random.choice([1.19, -1.19, .72, -2.39, 0]))]
        if t < 25: last = (px + random.gauss(0, .03), py + random.gauss(0, .03), random.choice([0, .08, .16, -.16]))
        if random.random() > .1: pts.append(last if t < 25 else (last[0], last[1], 0))
        o, how, age = fo.update(pts, t)
        if 3 < t < 25:
            tot += 1; ok += how == "live" and math.hypot(o[0] - px, o[1] - py) < .4
        if t > 45: empty += how != "none"
    print(f"person followed {ok/tot:.0%} of the time; shown 20 s after leaving: {empty} frames")
    tr = Tracker()
    for i in range(30): tr.update(0, 1.5, i / 11)
    n = 0
    while math.hypot(tr.s[0], tr.s[1] - 3.5) > .3 and n < 50: tr.update(0, 3.5, (30 + n) / 11); n += 1
    print("jump to a new place accepted after", round(n / 11, 1), "s")
    print("cleared when nobody is there:", tr.update(None, None, 100.0) is None)
    print(calibrate([(0.2, 2.2)] * 50, 2.0), calibrate([(2, .5)] * 50, 2.0)[0])
