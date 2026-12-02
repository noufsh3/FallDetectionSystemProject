// person.h - follows ONE person and decides whether they fell. Plain C++ (no SDK calls).
// Port of radar_view/tracker.py and radar_view/fall.py; keep them in step.
// Coordinates: metres in the radar's own frame (x = right, y = ahead). Time: seconds.
#pragma once
#include <math.h>
#include <stdio.h>

#include <algorithm>
#include <vector>

namespace person {

inline double dist(double ax, double ay, double bx, double by) { return hypot(ax - bx, ay - by); }

struct Pt { double x, y; };
struct Meas { double x, y, v; };   // v = Doppler speed, m/s

// ------------------------------------------------------------ position filter
class Kalman {
 public:
  bool on = false;
  double s[4] = {0, 0, 0, 0};      // x, y, vx, vy

  void start(double x, double y, double t) {
    on = true;
    s[0] = x; s[1] = y; s[2] = s[3] = 0;
    double a, b, d;
    cov(x, y, 1.0, a, b, d);
    for (auto &r : P_) for (double &q : r) q = 0;
    P_[0][0] = a; P_[0][1] = P_[1][0] = b; P_[1][1] = d; P_[2][2] = P_[3][3] = 0.5;
    t_ = seen_ = t;
    far_.clear();
  }

  bool update(double x, double y, double t) {
    double r = hypot(x, y);
    bool ok = r >= 0.2 && r <= 8.0 && fabs(atan2(x, y)) <= 65 * M_PI / 180;
    if (!on) { if (ok) start(x, y, t); return on; }
    if (t - seen_ > 2.0) { on = false; noise_ = 1.0; if (ok) start(x, y, t); return on; }
    if (!ok) { s[2] *= 0.8; s[3] *= 0.8; t_ = t; return true; }
    predict(t);
    double ra, rb, rd;
    cov(x, y, noise_, ra, rb, rd);
    double dx = x - s[0], dy = y - s[1];
    double a = P_[0][0] + ra, b = P_[0][1] + rb, d = P_[1][1] + rd, det = a * d - b * b;
    double m2 = (d * dx * dx - 2 * b * dx * dy + a * dy * dy) / det;
    noise_ += 0.03 * (std::min(std::max(m2 * noise_ / 2, 0.5), 6.0) - noise_);
    if (m2 > 11.8 && hypot(dx, dy) > 0.5) {   // far jump: believe it only when repeated
      if (!far_.empty() && dist(x, y, far_.back().x, far_.back().y) > 0.6) far_.clear();
      far_.push_back({x, y});
      s[2] *= 0.7; s[3] *= 0.7;
      seen_ = t;
      if (far_.size() >= 3) {
        std::vector<double> xs, ys;
        for (auto &p : far_) { xs.push_back(p.x); ys.push_back(p.y); }
        std::sort(xs.begin(), xs.end()); std::sort(ys.begin(), ys.end());
        start(xs[xs.size() / 2], ys[ys.size() / 2], t);
      }
      return true;
    }
    far_.clear();
    seen_ = t;
    double K[4][2], N[4][4];
    for (int i = 0; i < 4; i++) {
      K[i][0] = (P_[i][0] * d - P_[i][1] * b) / det;
      K[i][1] = (P_[i][1] * a - P_[i][0] * b) / det;
    }
    for (int i = 0; i < 4; i++) s[i] += K[i][0] * dx + K[i][1] * dy;
    for (int i = 0; i < 4; i++)
      for (int j = 0; j < 4; j++) N[i][j] = P_[i][j] - K[i][0] * P_[0][j] - K[i][1] * P_[1][j];
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) P_[i][j] = N[i][j];
    double v = hypot(s[2], s[3]);
    if (v > 2.5) { s[2] *= 2.5 / v; s[3] *= 2.5 / v; }
    return true;
  }

 private:
  static void cov(double x, double y, double k, double &xx, double &xy, double &yy) {
    double r = std::max(hypot(x, y), 0.3), ux = x / r, uy = y / r;
    double a = 0.07 * 0.07 * k, q = std::max(r, 0.8) * 3 * M_PI / 180, b = q * q * k;
    xx = a * ux * ux + b * uy * uy; xy = (a - b) * ux * uy; yy = a * uy * uy + b * ux * ux;
  }
  void predict(double t) {
    double dt = std::min(std::max(t - t_, 0.0), 1.0);
    t_ = t;
    s[0] += s[2] * dt; s[1] += s[3] * dt;
    double F[4][4];                              // F * P, then * F^T
    for (int j = 0; j < 4; j++) {
      F[0][j] = P_[0][j] + dt * P_[2][j]; F[1][j] = P_[1][j] + dt * P_[3][j];
      F[2][j] = P_[2][j]; F[3][j] = P_[3][j];
    }
    for (int i = 0; i < 4; i++) {
      P_[i][0] = F[i][0] + dt * F[i][2]; P_[i][1] = F[i][1] + dt * F[i][3];
      P_[i][2] = F[i][2]; P_[i][3] = F[i][3];
    }
    const double q = 16.0;
    for (int i = 0; i < 2; i++) {
      P_[i][i] += q * dt * dt * dt * dt / 4;
      P_[i][i + 2] += q * dt * dt * dt / 2;
      P_[i + 2][i] += q * dt * dt * dt / 2;
      P_[i + 2][i + 2] += q * dt * dt;
    }
  }
  double P_[4][4] = {}, t_ = 0, seen_ = 0, noise_ = 1.0;
  std::vector<Pt> far_;
};

// ------------------------------------------------------- follow one person
enum class How { None, Last, Live };

// Throws out the radar's two kinds of false target:
//   machine (fan, AC): strong Doppler speed, but the position does not move with it
//   frozen           : the radar repeats an old position
class Follower {
 public:
  bool has = false;                // x, y, vx, vy are valid
  double x = 0, y = 0, vx = 0, vy = 0;
  How how = How::None;
  bool hasRaw = false;
  Pt raw{0, 0};                    // latest CHANGED reading of the followed person
  std::vector<Pt> machines;
  int nMachine = 0, nFrozen = 0;

  void reset() { *this = Follower(); }

  void update(const std::vector<Meas> &pts, double t) {
    struct Pair { double d; int i, k; };
    std::vector<Pair> pairs;
    for (int i = 0; i < (int)pts.size(); i++)
      for (int k = 0; k < (int)tr_.size(); k++) {
        double d = dist(pts[i].x, pts[i].y, tr_[k].x, tr_[k].y);
        if (d < 0.8) pairs.push_back({d + ((fabs(pts[i].v) > 0.6) != tr_[k].machine ? 0.3 : 0.0), i, k});
      }
    std::sort(pairs.begin(), pairs.end(), [](const Pair &a, const Pair &b) {
      if (a.d != b.d) return a.d < b.d;
      if (a.i != b.i) return a.i < b.i;
      return a.k < b.k;
    });
    std::vector<bool> up(pts.size(), false), ut(tr_.size(), false);
    for (auto &p : pairs) {
      if (up[p.i] || ut[p.k]) continue;
      up[p.i] = ut[p.k] = true;
      Tr &r = tr_[p.k];
      const Meas &m = pts[p.i];
      if (!r.f.update(m.x, m.y, t)) continue;
      if (dist(r.f.s[0], r.f.s[1], m.x, m.y) > 0.6) r.f.start(m.x, m.y, t);  // overshoot
      double ox = r.f.s[0], oy = r.f.s[1];
      const H *old = &r.h.back();
      for (auto &q : r.h) if (t - q.t <= 0.6) { old = &q; break; }
      double dt = t - old->t;
      double real = dt > 0.15 ? fabs(hypot(ox, oy) - hypot(old->x, old->y)) / dt : fabs(m.v);
      H n{t, ox, oy, fabs(m.v) > 0.6 && fabs(fabs(m.v) - real) > 0.5, dist(m.x, m.y, r.rx, r.ry) > 0.003,
          fabs(m.v) > 0.05 && fabs(m.v) < 2.4};
      r.rx = m.x; r.ry = m.y; r.t = t;
      r.x = ox; r.y = oy; r.vx = r.f.s[2]; r.vy = r.f.s[3];
      r.h.erase(std::remove_if(r.h.begin(), r.h.end(), [t](const H &q) { return t - q.t >= 3.2; }), r.h.end());
      r.h.push_back(n);
      judge(r, t);
    }
    for (int i = 0; i < (int)pts.size(); i++) {
      if (up[i]) continue;
      Tr r;
      if (!r.f.update(pts[i].x, pts[i].y, t)) continue;
      r.id = ++ids_;
      r.x = r.rx = pts[i].x; r.y = r.ry = pts[i].y;
      r.t = r.t0 = t;
      r.h.push_back({t, r.x, r.y, fabs(pts[i].v) > 0.6, false, false});
      tr_.push_back(r);
    }
    tr_.erase(std::remove_if(tr_.begin(), tr_.end(), [t](const Tr &r) { return t - r.t >= 1.0; }), tr_.end());

    machines.clear();
    nMachine = nFrozen = 0;
    Tr *now = nullptr, *best = nullptr, *mine = nullptr;
    double bestTravel = -1;
    for (auto &r : tr_) {
      if (r.machine) machines.push_back({r.x, r.y});
      if (t - r.t0 < 1.0) continue;                 // watched for 1 s before it is shown
      if (r.machine) nMachine++;
      else if (r.frozen) nFrozen++;
      if (!r.machine && r.id == pick_ && !mine) mine = &r;
      if (r.machine || r.frozen) continue;
      if (r.id == pick_) now = &r;
      double q = travel(r, t);
      if (q > bestTravel) { bestTravel = q; best = &r; }
    }
    if (!now || (best != now && bestTravel > 0.6 && travel(*now, t) < 0.3)) now = best;
    if (now) mine = now;
    if (!mine)   // the person was lost: a new target that really walks counts at once
      for (auto &r : tr_) {
        int bad = 0;
        for (auto &q : r.h) bad += q.mism;
        if (!r.machine && t - r.t0 >= 0.4 && bad < 0.2 * r.h.size() && travel(r, t) > 0.2) { mine = &r; break; }
      }
    hasRaw = mine && mine->t == t && mine->h.back().fresh;
    if (hasRaw) raw = {mine->rx, mine->ry};
    if (now) {
      pick_ = now->id;
      has = true; how = How::Live;
      x = now->x; y = now->y; vx = now->vx; vy = now->vy;
      lastT_ = t;
    } else if (has && t - lastT_ < 15.0) {
      how = How::Last;
      vx = vy = 0;
    } else {
      has = false; how = How::None;
    }
  }

 private:
  struct H { double t, x, y; bool mism, fresh, dop; };
  struct Tr {
    int id = 0;
    Kalman f;
    double x = 0, y = 0, vx = 0, vy = 0, rx = 0, ry = 0, t = 0, t0 = 0;
    bool machine = false, frozen = true;
    std::vector<H> h;
  };
  static double travel(const Tr &r, double t) {
    const H *a = nullptr;
    int n = 0;
    for (auto &q : r.h) if (t - q.t <= 2.0) { if (!a) a = &q; n++; }
    return n > 5 ? dist(r.h.back().x, r.h.back().y, a->x, a->y) : 0.0;
  }
  static void judge(Tr &r, double t) {
    int nf = 0, mism = 0, nn = 0, fresh = 0, dop = 0;
    for (auto &q : r.h) {
      if (t - q.t <= 3.0) { nf++; mism += q.mism; }
      if (t - q.t <= 1.5) { nn++; fresh += q.fresh; dop += q.dop; }
    }
    r.machine = (double)mism / nf > 0.35;
    double fr = (double)fresh / nn;
    if (r.frozen) r.frozen = !(nn > 8 && fr > 0.6 && (travel(r, t) > 0.15 || dop > 3));
    else r.frozen = fr < 0.45;
  }
  std::vector<Tr> tr_;
  int pick_ = 0, ids_ = 0;
  double lastT_ = 0;
};

// ------------------------------------------------------------ walking speed
// Straight-line fit through the last second of positions, in any direction.
class Speed {
 public:
  double v = 0, vx = 0, vy = 0;    // v = 0 below 0.15 m/s
  void update(bool has, double x, double y, double t) {
    if (!has) { h_.clear(); s_ = v = vx = vy = 0; return; }
    if (!h_.empty() && (t - h_.back().t > 0.5 || dist(x, y, h_.back().x, h_.back().y) > 0.6)) h_.clear();
    h_.push_back({t, x, y});
    h_.erase(std::remove_if(h_.begin(), h_.end(), [t](const P &p) { return t - p.t > 1.0; }), h_.end());
    if (h_.size() >= 5) {
      double n = h_.size(), mt = 0, mx = 0, my = 0, d = 0, a = 0, b = 0;
      for (auto &p : h_) { mt += p.t / n; mx += p.x / n; my += p.y / n; }
      for (auto &p : h_) { d += (p.t - mt) * (p.t - mt); a += (p.t - mt) * (p.x - mx); b += (p.t - mt) * (p.y - my); }
      if (d > 0) {
        vx = a / d; vy = b / d;
        s_ += 0.4 * (std::min(hypot(vx, vy), 3.0) - s_);
      }
    }
    v = s_ < 0.15 ? 0 : s_;
    double m = hypot(vx, vy);
    if (m > 0) { vx *= v / m; vy *= v / m; }
  }

 private:
  struct P { double t, x, y; };
  std::vector<P> h_;
  double s_ = 0;
};

// ---------------------------------------------------------------- fall rules
enum class FState { None, Walking, Here, Still, Checking, Fall, Left, Away };

class FallWatch {
 public:
  double doorX = 1.2, doorY = 2.87, doorR = 0.7, confirm = 5.0;
  FState state = FState::None;
  bool hasPos = false, fallen = false;
  Pt pos{0, 0}, fallPos{0, 0};
  double liveT = 0, fallT = 0;
  char reason[96] = "";

  void clear() {
    double a = doorX, b = doorY, c = doorR, d = confirm;
    *this = FallWatch();
    doorX = a; doorY = b; doorR = c; confirm = d;
  }
  // somebody is known to be on the couch: drop every running check
  void calm() { check_.on = freeze_.on = burst_.on = false; fallen = false; forget(); f_.clear(); }

  double checkLeft(double t) const {
    if (freeze_.on) return std::max(0.0, confirm - (t - freeze_.t));
    if (check_.on) return std::max(0.0, confirm - (t - check_.t));
    return 0;
  }

  FState update(bool live, double ox, double oy, double t, const std::vector<Pt> &machines, bool hasRaw, Pt raw) {
    double v = 0;
    if (live) {
      if (!h_.empty() && (t - h_.back().t > 0.7 || dist(ox, oy, h_.back().x, h_.back().y) > 0.6)) {
        h_.clear();          // gap or jump: not walking
        forget();
        burst_.on = false;
      }
      drop(h_, t, 2.0);
      h_.push_back({t, ox, oy});
      hasPos = true; pos = {ox, oy}; liveT = t;
      v = speed(t);
      const P *a = nullptr;
      for (auto &p : h_) if (t - p.t <= 1.5) { a = &p; break; }
      if (v > WALK && dist(ox, oy, a->x, a->y) > 0.4) walked_ = true;
    }
    if (!fallen && checkFreeze(hasRaw, raw, t, machines)) {
      fallen = true; fallT = t;
      check_.on = burst_.on = false;
    }
    if (burst_.on && burst_.stopped && atMachine(burst_.pos, machines)) burst_.on = false;
    if (check_.on && atMachine(check_.pos, machines)) check_.on = false;
    if (live && v > WALK && v < 1.3 && !burst_.on) {
      usual_.push_back(v);
      if (usual_.size() > 150) usual_.erase(usual_.begin());
    }
    if (!fallen && checkBurst(live, v, t)) {
      fallen = true; fallT = t; fallPos = pos;
      check_.on = false;
    }
    speeds_.erase(std::remove_if(speeds_.begin(), speeds_.end(), [t](const S &q) { return t - q.t >= 2.5; }), speeds_.end());
    speeds_.push_back({t, v});

    // did the walk just end, and how quickly?
    if (walked_ && v < STOP) {
      double peak = 0, fast = -1;
      for (auto &q : speeds_) peak = std::max(peak, q.v);
      for (auto &q : speeds_) if (q.v >= 0.7 * peak) fast = q.t;
      bool sudden = fast >= 0 && t - fast <= 0.6;
      forget();
      if (sudden && !fallen && !(hasPos && atDoor(pos))) check_ = {true, t, pos, 0, 0};
    }
    if (check_.on) {
      check_.n++;
      check_.quiet += !live;
      if (live && dist(ox, oy, check_.pos.x, check_.pos.y) > 0.6) check_.on = false;
      else if (t - check_.t >= confirm) {
        if ((double)check_.quiet / check_.n >= 0.6) {
          fallen = true; fallT = t; fallPos = check_.pos;
          snprintf(reason, sizeof reason, "Stopped suddenly and has not moved since");
        }
        check_.on = false;
      }
    }
    if (fallen) state = FState::Fall;
    else if (check_.on || freeze_.on) state = FState::Checking;
    else if (away_ && !live) state = FState::Away;
    else if (live) state = v > WALK ? FState::Walking : FState::Here;
    else if (!hasPos) state = state == FState::Left ? FState::Left : FState::None;
    else if (atDoor(pos) && t - liveT > 2.0) { state = FState::Left; hasPos = false; }
    else state = FState::Still;
    return state;
  }

 private:
  static constexpr double WALK = 0.45, STOP = 0.20;
  struct P { double t, x, y; };
  struct S { double t, v; };
  static void drop(std::vector<P> &h, double t, double age) {
    h.erase(std::remove_if(h.begin(), h.end(), [t, age](const P &p) { return t - p.t >= age; }), h.end());
  }
  bool atDoor(Pt p) const { return dist(p.x, p.y, doorX, doorY) < doorR; }
  static bool atMachine(Pt p, const std::vector<Pt> &m) {
    for (auto &q : m) if (dist(p.x, p.y, q.x, q.y) < 0.7) return true;
    return false;
  }
  void forget() { speeds_.clear(); walked_ = false; }
  double speed(double t) const {
    const P *a = nullptr;
    for (auto &p : h_) if (t - p.t <= 0.5) { a = &p; break; }
    double dt = a ? h_.back().t - a->t : 0;
    return dt > 0.25 ? dist(h_.back().x, h_.back().y, a->x, a->y) / dt : 0.0;
  }
  double usualSpeed() const {
    if (usual_.size() < 20) return 0.7;
    std::vector<double> u = usual_;
    std::sort(u.begin(), u.end());
    return u[u.size() / 2];
  }
  // steady straight walk right up to the last reading (no slowing down)?
  bool straightWalk(double &v, double &ux, double &uy) const {
    if (f_.size() < 8) return false;
    std::vector<P> a, sm;
    for (auto &p : f_) if (f_.back().t - p.t <= 1.3) a.push_back(p);
    if (a.back().t - a.front().t < 0.8) return false;
    for (size_t i = 0; i + 2 < a.size(); i++)
      sm.push_back({(a[i].t + a[i + 1].t + a[i + 2].t) / 3, (a[i].x + a[i + 1].x + a[i + 2].x) / 3,
                    (a[i].y + a[i + 1].y + a[i + 2].y) / 3});
    if (sm.size() < 3) return false;
    double net = dist(sm.back().x, sm.back().y, sm[0].x, sm[0].y), path = 0, dt = sm.back().t - sm[0].t;
    for (size_t i = 1; i < sm.size(); i++) path += dist(sm[i].x, sm[i].y, sm[i - 1].x, sm[i - 1].y);
    if (net < 0.4 || dt <= 0 || net / std::max(path, 0.01) < 0.85) return false;
    const P *l = nullptr;
    int n = 0;
    for (auto &q : sm) if (sm.back().t - q.t <= 0.35) { if (!l) l = &q; n++; }
    if (n < 3) return false;
    v = net / dt;
    double vl = dist(sm.back().x, sm.back().y, l->x, l->y) / (sm.back().t - l->t);
    if (v < WALK || vl < 0.7 * v) return false;
    ux = (sm.back().x - sm[0].x) / net; uy = (sm.back().y - sm[0].y) / net;
    return true;
  }
  bool checkFreeze(bool hasRaw, Pt r, double t, const std::vector<Pt> &machines) {
    if (hasRaw) {
      if (!f_.empty() && dist(r.x, r.y, f_.back().x, f_.back().y) > 0.5) f_.clear();
      if (!f_.empty() && t - f_.back().t > 0.45) f_.clear();
      drop(f_, t, 2.0);
      f_.push_back({t, r.x, r.y});
      if (freeze_.on && dist(r.x, r.y, freeze_.pos.x, freeze_.pos.y) > 0.3) freeze_.on = false;   // moving again
      else if (freeze_.on && ++freeze_.moves > 8) freeze_.on = false;                              // standing there
      away_ = false;
      return false;
    }
    if (!f_.empty() && !freeze_.on && t - f_.back().t >= 0.6) {
      double v, ux, uy;
      bool w = straightWalk(v, ux, uy);
      P e = f_.back();
      f_.clear();
      if (w) {
        for (double d : {0.0, 0.4, 0.8}) if (atDoor({e.x + ux * d, e.y + uy * d})) return false;
        for (double d : {0.0, 0.4})
          if (fabs(atan2(e.x + ux * d, e.y + uy * d)) > 56 * M_PI / 180) { away_ = true; check_.on = false; return false; }
        if (!atMachine({e.x, e.y}, machines)) freeze_ = {true, e.t, v, {e.x, e.y}, {e.x + ux * 0.3, e.y + uy * 0.3}, 0};
      }
    }
    if (freeze_.on && atMachine(freeze_.pos, machines)) freeze_.on = false;
    else if (freeze_.on && t - freeze_.t >= confirm) {
      snprintf(reason, sizeof reason, "Walking straight at %.1f m/s, then disappeared. No movement for %.0f s", freeze_.v, confirm);
      fallPos = freeze_.to;
      freeze_.on = false;
      return true;
    }
    return false;
  }
  double burstSpeed(double t) const {
    std::vector<P> h;
    for (auto &p : h_) if (t - p.t <= 0.36) h.push_back(p);
    if (h.size() < 4) return 0;
    double total = dist(h.back().x, h.back().y, h[0].x, h[0].y), sum = 0, big = 0;
    for (size_t i = 1; i < h.size(); i++) {
      double d = dist(h[i].x, h[i].y, h[i - 1].x, h[i - 1].y);
      sum += d; big = std::max(big, d);
    }
    return total < 0.3 || big > 0.55 * sum ? 0.0 : total / (h.back().t - h[0].t);
  }
  bool checkBurst(bool live, double v, double t) {
    if (live) {
      double q = burstSpeed(t);
      if (q > std::max(1.3, 1.8 * usualSpeed())) {
        burst_ = {true, false, t, burst_.on ? std::max(q, burst_.peak) : q, 0, {0, 0}};
        return false;
      }
    }
    if (!burst_.on || (hasPos && atDoor(pos))) { burst_.on = false; return false; }
    if (!burst_.stopped) {
      if (v < STOP) { burst_.stopped = true; burst_.stopT = t; burst_.pos = pos; }
      else if (t - burst_.t > 1.0) burst_.on = false;      // slowed down normally
      return false;
    }
    if (dist(pos.x, pos.y, burst_.pos.x, burst_.pos.y) > 0.35) { burst_.on = false; return false; }
    if (t - burst_.stopT >= 1.5) {
      snprintf(reason, sizeof reason, "Moved at %.1f m/s (usual %.1f), then stopped suddenly", burst_.peak, usualSpeed());
      burst_.on = false;
      return true;
    }
    return false;
  }
  struct Check { bool on; double t; Pt pos; int n, quiet; } check_{false, 0, {0, 0}, 0, 0};
  struct Freeze { bool on; double t, v; Pt pos, to; int moves; } freeze_{false, 0, 0, {0, 0}, {0, 0}, 0};
  struct Burst { bool on, stopped; double t, peak, stopT; Pt pos; } burst_{false, false, 0, 0, 0, {0, 0}};
  std::vector<P> h_, f_;
  std::vector<S> speeds_;
  std::vector<double> usual_;
  bool walked_ = false, away_ = false;
};

}  // namespace person
