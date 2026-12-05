// fds_core.h - tracking, couch reference point and fall detection.
// Plain C++ (no ESP-IDF calls) so it can be unit-tested on a PC.
//
// Pipeline per radar frame:
//   radar (x,y mm, radar frame) -> twin coordinates (m) -> + couch calibration offset
//   -> associate with up to MAX_PEOPLE tracks -> alpha-beta-gamma filter
//   (position, velocity, acceleration) -> jerk = |d acceleration / dt|
//   -> per-person state machine: Walking / Still / OnCouch / FallSuspected / Fallen
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "person.h"
#include "rd03d.h"

namespace fds {

struct Vec2 {
  float x, z;
};

struct Box {
  float x0, x1, z0, z1;
  bool contains(Vec2 p, float m = 0.0f) const {
    return p.x >= x0 - m && p.x <= x1 + m && p.z >= z0 - m && p.z <= z1 + m;
  }
  Vec2 center() const { return {(x0 + x1) * 0.5f, (z0 + z1) * 0.5f}; }
  float distanceTo(Vec2 p) const {  // 0 inside
    float dx = fmaxf(fmaxf(x0 - p.x, 0.0f), p.x - x1);
    float dz = fmaxf(fmaxf(z0 - p.z, 0.0f), p.z - z1);
    return sqrtf(dx * dx + dz * dz);
  }
};

enum class PState : uint8_t { Walking, Still, OnCouch, FallSuspected, Fallen };
// Same names/order as the dashboard's  enum Status { InBed, LeftBed, FallRisk }
enum class RoomStatus : uint8_t { InBed, LeftBed, FallRisk };

inline const char *stateName(PState s) {
  switch (s) {
    case PState::Walking: return "walking";
    case PState::Still: return "still";
    case PState::OnCouch: return "on_couch";
    case PState::FallSuspected: return "fall_suspected";
    case PState::Fallen: return "fallen";
  }
  return "?";
}
inline const char *roomStatusName(RoomStatus s) {
  switch (s) {
    case RoomStatus::InBed: return "InBed";
    case RoomStatus::LeftBed: return "LeftBed";
    case RoomStatus::FallRisk: return "FallRisk";
  }
  return "?";
}

static const int MAX_TRACKS = 3;  // hard limit of the RD-03D

struct Track {
  bool active = false;
  uint8_t id = 0;                    // 1..255, stable while the track lives
  float x = 0, z = 0, vx = 0, vz = 0, ax = 0, az = 0;
  float jerk = 0;                    // smoothed |jerk|, m/s^3
  float peakJerk = 0;                // decaying peak, for display/tuning
  Vec2 raw{0, 0};                    // last measurement before calibration offset
  uint32_t lastSeenMs = 0, lastUpdateMs = 0, createdMs = 0;
  uint16_t updates = 0;
  bool seenThisFrame = false;
  PState state = PState::Walking;
  uint32_t lastMovingMs = 0;         // last time speed > FALL_MIN_PRIOR_SPEED
  uint32_t suspectMs = 0, stillSinceMs = 0;
  Vec2 suspectPos{0, 0};
  bool fromBed = false;              // fall suspected because of a fast exit from the couch
  char reason[72] = "";              // why it was suspected (goes into the fall event)
  float jerkBase = 3.0f;             // this person's normal jerk while walking (slow average)
  float peakSpeed = 0;               // highest speed in the last 1.5 s ...
  uint32_t peakSpeedMs = 0;          // ... and when
  uint32_t t80Ms = 0;                // when speed first fell below 80 % of that peak
  uint32_t walkSinceMs = 0;          // sustained walking cancels a suspected fall
  float jerkRatio() const { return peakJerk / fmaxf(jerkBase, 1.0f); }
  bool lost(uint32_t now) const { return now - lastSeenMs > 400; }
  float speed() const { return sqrtf(vx * vx + vz * vz); }
  Vec2 pos() const { return {x, z}; }
};

struct Event {
  char type[20];       // fall_suspected, fall, fall_cleared, left_bed, in_bed, person_left_room
  char details[112];
  char bedStatus[10];  // InBed / LeftBed / FallRisk (dashboard Status)
  bool active;         // dashboard EventStatus: Active / Resolved
  uint8_t personId;
  float x, z;
};

class Core {
 public:
  Core() {
    couch_ = {COUCH_X0, COUCH_X1, COUCH_Z0, COUCH_Z1};
    door_ = {DOOR_X0, DOOR_X1, DOOR_Z0, DOOR_Z1};
    const float boxes[CHAIR_COUNT][4] = CHAIR_BOXES;
    for (int i = 0; i < CHAIR_COUNT; i++) {
      chairs_[i] = {boxes[i][0], boxes[i][1], boxes[i][2], boxes[i][3]};
      snprintf(chairZoneNames_[i], sizeof chairZoneNames_[i], "%s_zone", chairNames_[i]);
    }
    setMaxPeople(MAX_PEOPLE);
    setRadarPose(RADAR_POS_X, RADAR_POS_Z, RADAR_YAW_DEG, RADAR_FLIP_X);
    watch_.confirm = FALL_CONFIRM_MS / 1000.0;
  }

  // ---------------------------------------------------------------- settings
  void setMaxPeople(int n) {
    if (n < 1) n = 1;
    if (n > MAX_TRACKS) n = MAX_TRACKS;
    if (n != maxPeople_) { follower_.reset(); watch_.clear(); speed_ = person::Speed(); }
    maxPeople_ = n;
    // drop tracks beyond the new limit (keep the oldest ones)
    int kept = 0;
    for (auto &t : tracks_)
      if (t.active && ++kept > maxPeople_) t.active = false;
  }
  int maxPeople() const { return maxPeople_; }
  bool wantsMultiMode() const { return maxPeople_ > 1; }
  Vec2 offset() const { return offset_; }
  void setOffset(Vec2 o) { offset_ = o; }
  void resetOffset() { offset_ = {0, 0}; offsetDirty_ = true; }
  bool takeOffsetDirty() { bool d = offsetDirty_; offsetDirty_ = false; return d; }

  // Where the radar is (twin metres), which way it faces, and whether left/right are swapped.
  // Can be changed while running; forgets the person, because old positions no longer fit.
  bool setRadarPose(float x, float z, float yawDeg, bool flip) {
    if (!(x >= -0.5f && x <= ROOM_WIDTH_X + 0.5f && z >= -0.5f && z <= ROOM_LENGTH_Z + 0.5f) || !isfinite(yawDeg)) return false;
    radarPos_ = {x, z};
    yawDeg_ = fmodf(fmodf(yawDeg, 360.0f) + 360.0f, 360.0f);
    flip_ = flip;
    float yaw = yawDeg_ * (float)M_PI / 180.0f;
    fwd_ = {cosf(yaw), sinf(yaw)};
    lat_ = {-sinf(yaw), cosf(yaw)};
    if (flip_) lat_ = {-lat_.x, -lat_.z};
    for (auto &t : tracks_) t.active = false;
    follower_.reset();
    watch_.clear();
    speed_ = person::Speed();
    Vec2 door = roomToRadar({EXIT_X, EXIT_Z});
    watch_.doorX = door.x; watch_.doorY = door.z; watch_.doorR = EXIT_R;
    return true;
  }
  Vec2 radarPos() const { return radarPos_; }
  float radarYaw() const { return yawDeg_; }
  bool radarFlip() const { return flip_; }

  // Distance (m) on the floor plan from the radar to a point in twin coordinates.
  float distanceFromRadar(Vec2 p) const { return hypotf(p.x - radarPos_.x, p.z - radarPos_.z); }

  // Radar -> twin coordinates (before the couch calibration offset).
  Vec2 radarToRoom(int16_t x_mm, int16_t y_mm) const {
    float rx = x_mm / 1000.0f, ry = y_mm / 1000.0f;
    return {radarPos_.x + fwd_.x * ry + lat_.x * rx, radarPos_.z + fwd_.z * ry + lat_.z * rx};
  }

  // Twin -> radar frame (x = right, z = ahead), the inverse of radarToRoom.
  Vec2 roomToRadar(Vec2 p) const {
    float dx = p.x - radarPos_.x, dz = p.z - radarPos_.z;
    return {dx * lat_.x + dz * lat_.z, dx * fwd_.x + dz * fwd_.z};
  }

  // one-person mode, for the dashboards
  float checkLeft(uint32_t now) const { return maxPeople_ == 1 ? (float)watch_.checkLeft(now / 1000.0) : 0; }
  const char *fallReason() const { return watch_.reason; }
  int machineTargets() const { return follower_.nMachine; }
  int frozenTargets() const { return follower_.nFrozen; }

  // ------------------------------------------------------------------ inputs
  void onRadarFrame(const rd03d::Frame &f, uint32_t now) {
    if (maxPeople_ == 1) { onePerson(f, now); return; }
    Vec2 meas[MAX_TRACKS];
    Vec2 raws[MAX_TRACKS];
    int n = 0;
    for (int i = 0; i < rd03d::MAX_TARGETS && n < maxPeople_; i++) {
      if (!f.t[i].present) continue;
      Vec2 r = radarToRoom(f.t[i].x_mm, f.t[i].y_mm);
      Vec2 p = {r.x + offset_.x, r.z + offset_.z};
      if (p.x < -ROOM_MARGIN || p.x > ROOM_WIDTH_X + ROOM_MARGIN || p.z < -ROOM_MARGIN ||
          p.z > ROOM_LENGTH_Z + ROOM_MARGIN)
        continue;  // outside the walls: reflection / ghost
      p.x = fminf(fmaxf(p.x, 0.0f), ROOM_WIDTH_X);
      p.z = fminf(fmaxf(p.z, 0.0f), ROOM_LENGTH_Z);
      raws[n] = r;
      meas[n++] = p;
    }
    lastFrameMs_ = now;
    for (auto &t : tracks_) t.seenThisFrame = false;
    associate(meas, raws, n, now);
    calibrate(now);
    for (auto &t : tracks_)
      if (t.active) updateState(t, now);
  }

  void onWeight(float kg, uint32_t now) {
    couchKg_ = kg;
    if (couchOccupied_ && !pendingSince_) occKg_ += 0.05f * (kg - occKg_);  // settled weight on the couch
    if (!couchOccupied_ || fabsf(kg - occKg_) > 0.15f * occKg_ + 2.0f) weightUnsteadyMs_ = now;
    if (kg > fmaxf(COUCH_OCCUPIED_KG, 0.8f * occKg_)) lastAboveOccMs_ = now;
    bool want = couchOccupied_ ? (kg > COUCH_EMPTY_KG) : (kg > COUCH_OCCUPIED_KG);
    if (want == couchOccupied_) { pendingSince_ = 0; return; }
    if (!pendingSince_) {
      pendingSince_ = now;
      emptySinceMs_ = now;
      // a fast drop is judged from when the weight was last clearly on the couch
      dropStartMs_ = lastAboveOccMs_;
    }
    if (now - pendingSince_ < COUCH_DEBOUNCE_MS) return;
    pendingSince_ = 0;
    couchOccupied_ = want;
    if (couchOccupied_) {
      couchSinceMs_ = now;
      occKg_ = kg;
      bedWatch_ = false;
      // somebody who was "falling" next to the couch actually lay down on it
      for (auto &t : tracks_)
        if (t.active && t.state == PState::FallSuspected && couch_.distanceTo(t.pos()) < 1.0f) {
          t.state = PState::OnCouch;
          t.fromBed = false;
        }
      if (!FALL_LATCH) fallenBedSide_ = false;
      pushEvent("in_bed", "Patient returned to bed", false, 0, couch_.center());
    } else {
      // time from "80% of the person still on the couch" to "empty"
      bool fast = (emptySinceMs_ - dropStartMs_) < (uint32_t)BED_FAST_EXIT_MS;
      pushEvent("left_bed", fast ? "Bed unoccupied (fast exit)" : "Bed unoccupied", true, 0,
                couch_.center());
      if (fast) startBedWatch(now);
      for (auto &t : tracks_)
        if (t.active && t.state == PState::OnCouch) t.state = PState::Still;
    }
  }

  // Call every ~50-100 ms even when the radar is silent.
  void tick(uint32_t now) {
    for (auto &t : tracks_) {
      if (maxPeople_ == 1) break;  // person.h decides
      if (!t.active) continue;
      if (now - t.lastSeenMs > 400) {  // lost: let the fall timers run
        t.seenThisFrame = false;
        updateState(t, now);
      }
      bool keep = t.state == PState::Fallen || t.state == PState::FallSuspected;
      if (!keep && now - t.lastSeenMs > TRACK_LOST_MS) {
        if (door_.contains(t.pos(), 0.1f))
          pushEvent("person_left_room", "Person left through the door", false, t.id, t.pos());
        t.active = false;
      }
    }
    if (bedWatch_) checkBedWatch(now);
  }

  void ackFall() {
    if (maxPeople_ == 1) { watch_.clear(); follower_.reset(); }
    for (auto &t : tracks_)
      if (t.active && (t.state == PState::Fallen || t.state == PState::FallSuspected)) {
        bool wasFallen = t.state == PState::Fallen;
        t.state = t.lost(lastFrameMs_) ? PState::Still : PState::Walking;
        t.fromBed = false;
        if (wasFallen) pushEvent("fall_cleared", "Fall acknowledged", false, t.id, t.pos());
        if (t.lost(lastFrameMs_)) t.active = false;
      }
    bool bedSideFall = fallenBedSide_;
    bedWatch_ = bedWatchFallen_ = fallenBedSide_ = false;
    if (bedSideFall) pushEvent("fall_cleared", "Fall acknowledged", false, 0, bedSide());
  }

  // ----------------------------------------------------------------- outputs
  bool couchOccupied() const { return couchOccupied_; }
  float couchKg() const { return couchKg_; }
  const Track *tracks() const { return tracks_; }

  RoomStatus roomStatus() const {
    if (fallenBedSide_) return RoomStatus::FallRisk;
    for (const auto &t : tracks_)
      if (t.active && t.state == PState::Fallen) return RoomStatus::FallRisk;
    return couchOccupied_ ? RoomStatus::InBed : RoomStatus::LeftBed;
  }
  bool attention() const {
    for (const auto &t : tracks_)
      if (t.active && t.state == PState::FallSuspected) return true;
    return false;
  }

  uint32_t suspicions() const { return suspicions_; }  // stops that were checked as possible falls

  bool popEvent(Event &e) {
    if (evCount_ == 0) return false;
    e = events_[evHead_];
    evHead_ = (evHead_ + 1) % EV_CAP;
    evCount_--;
    return true;
  }

  const char *zoneOf(Vec2 p) const {
    if (couch_.contains(p, 0.10f)) return "bed";
    for (int i = 0; i < CHAIR_COUNT; i++)
      if (chairs_[i].contains(p)) return chairNames_[i];
    if (door_.contains(p)) return "door";
    for (int i = 0; i < CHAIR_COUNT; i++)
      if (chairs_[i].contains(p, CHAIR_ZONE_MARGIN)) return chairZoneNames_[i];
    return "floor";
  }

  // JSON for .../people  (live positions in twin coordinates).
  // "dist" = distance from the radar on the floor plan (m); "radar" = where the radar is,
  // so subscribers can draw it without their own copy of the mounting position.
  int peopleJson(char *buf, size_t n, uint32_t now) const {
    int len = snprintf(buf, n, "{\"t\":%lu,\"room\":%d,\"max_people\":%d,\"people\":[",
                       (unsigned long)now, ROOM_NUMBER, maxPeople_);
    bool first = true, couchPersonShown = false;
    for (const auto &t : tracks_) {
      if (!t.active || len >= (int)n) continue;
      if (t.state == PState::OnCouch) couchPersonShown = true;
      // on the couch the reference point is the couch itself
      Vec2 p = t.state == PState::OnCouch ? couch_.center() : t.pos();
      len += snprintf(buf + len, n - len,
                      "%s{\"id\":%u,\"x\":%.3f,\"z\":%.3f,\"dist\":%.2f,\"vx\":%.2f,\"vz\":%.2f,\"speed\":%.2f,"
                      "\"jerk\":%.1f,\"peak_jerk\":%.1f,\"jerk_ratio\":%.1f,\"state\":\"%s\",\"zone\":\"%s\","
                      "\"seen\":%s,\"src\":\"radar\",\"check_s\":%.1f}",
                      first ? "" : ",", t.id, p.x, p.z, distanceFromRadar(p), t.vx, t.vz, t.speed(), t.jerk,
                      t.peakJerk, t.jerkRatio(), stateName(t.state), zoneOf(p), t.lost(now) ? "false" : "true",
                      t.state == PState::FallSuspected ? checkLeft(now) : 0.0f);
      first = false;
    }
    if (couchOccupied_ && !couchPersonShown && len < (int)n) {
      // radar lost the (still) person on the couch: the weight says they are there
      Vec2 c = couch_.center();
      len += snprintf(buf + len, n - len,
                      "%s{\"id\":0,\"x\":%.3f,\"z\":%.3f,\"dist\":%.2f,\"vx\":0,\"vz\":0,\"speed\":0,\"jerk\":0,"
                      "\"peak_jerk\":0,\"jerk_ratio\":0,\"state\":\"on_couch\",\"zone\":\"bed\",\"seen\":false,"
                      "\"src\":\"weight\"}",
                      first ? "" : ",", c.x, c.z, distanceFromRadar(c));
      first = false;
    }
    if (fallenBedSide_ && len < (int)n) {
      Vec2 b = bedSide();
      len += snprintf(buf + len, n - len,
                      "%s{\"id\":0,\"x\":%.3f,\"z\":%.3f,\"dist\":%.2f,\"vx\":0,\"vz\":0,\"speed\":0,\"jerk\":0,"
                      "\"peak_jerk\":0,\"jerk_ratio\":0,\"state\":\"fallen\",\"zone\":\"bed_side\",\"seen\":false,"
                      "\"src\":\"weight\"}",
                      first ? "" : ",", b.x, b.z, distanceFromRadar(b));
    }
    if (len < (int)n)
      len += snprintf(buf + len, n - len,
                      "],\"couch\":{\"kg\":%.2f,\"occupied\":%s},\"offset\":{\"x\":%.3f,\"z\":%.3f},"
                      "\"radar\":{\"x\":%.3f,\"z\":%.3f,\"yaw\":%.1f,\"flip_x\":%d}}",
                      couchKg_, couchOccupied_ ? "true" : "false", offset_.x, offset_.z, radarPos_.x, radarPos_.z,
                      yawDeg_, flip_ ? 1 : 0);
    return len;
  }

  // JSON for .../status  (fields named like the dashboard's RoomStatus class)
  int statusJson(char *buf, size_t n, uint32_t now) const {
    float vmax = 0, jmax = 0;
    int people = couchOccupied_ ? 1 : 0;
    bool couchCounted = false;
    for (const auto &t : tracks_) {
      if (!t.active) continue;
      if (t.state == PState::OnCouch) { couchCounted = true; continue; }
      people++;
      vmax = fmaxf(vmax, t.speed());
      jmax = fmaxf(jmax, t.peakJerk);
    }
    (void)couchCounted;
    return snprintf(buf, n,
                    "{\"RoomNumber\":%d,\"Floor\":%d,\"CurrentBedStatus\":\"%s\",\"Velocity\":%.2f,"
                    "\"Jerk\":%.1f,\"attention\":%s,\"people\":%d,\"couch_kg\":%.2f,\"t\":%lu}",
                    ROOM_NUMBER, FLOOR_NUMBER, roomStatusName(roomStatus()), vmax, jmax,
                    attention() ? "true" : "false", people, couchKg_, (unsigned long)now);
  }

  static int eventJson(const Event &e, char *buf, size_t n, uint32_t now) {
    return snprintf(buf, n,
                    "{\"RoomNumber\":%d,\"type\":\"%s\",\"Details\":\"%s\",\"EventStatus\":\"%s\","
                    "\"CurrentBedStatus\":\"%s\",\"person\":%u,\"x\":%.2f,\"z\":%.2f,\"t\":%lu}",
                    ROOM_NUMBER, e.type, e.details, e.active ? "Active" : "Resolved", e.bedStatus,
                    e.personId, e.x, e.z, (unsigned long)now);
  }

 private:
  // ------------------------------------------------------- one-person mode
  void onePerson(const rd03d::Frame &f, uint32_t now) {
    lastFrameMs_ = now;
    double t = now / 1000.0;
    std::vector<person::Meas> pts;
    for (int i = 0; i < rd03d::MAX_TARGETS; i++) {
      if (!f.t[i].present) continue;
      Vec2 r = radarToRoom(f.t[i].x_mm, f.t[i].y_mm);
      Vec2 p = {r.x + offset_.x, r.z + offset_.z};
      if (p.x < -ROOM_MARGIN || p.x > ROOM_WIDTH_X + ROOM_MARGIN || p.z < -ROOM_MARGIN ||
          p.z > ROOM_LENGTH_Z + ROOM_MARGIN)
        continue;  // outside the walls
      p.x = fminf(fmaxf(p.x, 0.0f), ROOM_WIDTH_X);
      p.z = fminf(fmaxf(p.z, 0.0f), ROOM_LENGTH_Z);
      Vec2 q = roomToRadar(p);
      pts.push_back({q.x, q.z, f.t[i].speed_cms / 100.0});
    }
    follower_.update(pts, t);
    bool live = follower_.how == person::How::Live;
    speed_.update(live, follower_.x, follower_.y, t);
    person::FState before = watch_.state;
    person::FState st = watch_.update(live, follower_.x, follower_.y, t, follower_.machines, follower_.hasRaw, follower_.raw);

    Track &k = tracks_[0];
    tracks_[1].active = tracks_[2].active = false;
    bool show = st != person::FState::None && st != person::FState::Left && st != person::FState::Away;
    if (!show) {
      if (k.active && st == person::FState::Left) pushEvent("person_left_room", "Person left through the door", false, k.id, k.pos());
      k.active = false;
      calibrate(now);
      return;
    }
    if (!k.active) {
      k = Track();
      k.active = true;
      k.id = nextId_++;
      if (nextId_ == 0) nextId_ = 1;
      k.createdMs = k.lastSeenMs = now;
    }
    person::Pt q = st == person::FState::Fall ? watch_.fallPos : watch_.pos;
    Vec2 p = {radarPos_.x + fwd_.x * (float)q.y + lat_.x * (float)q.x, radarPos_.z + fwd_.z * (float)q.y + lat_.z * (float)q.x};
    float vx = 0, vz = 0;
    if (live) {
      vx = fwd_.x * (float)speed_.vy + lat_.x * (float)speed_.vx;
      vz = fwd_.z * (float)speed_.vy + lat_.z * (float)speed_.vx;
      k.lastSeenMs = now;
    }
    float dt = fmaxf((now - k.lastUpdateMs) / 1000.0f, 0.05f);
    float ax = k.ax + 0.3f * ((vx - k.vx) / dt - k.ax), az = k.az + 0.3f * ((vz - k.vz) / dt - k.az);
    k.jerk += JERK_SMOOTHING * (hypotf(ax - k.ax, az - k.az) / dt - k.jerk);
    k.peakJerk = fmaxf(k.peakJerk * 0.85f, k.jerk);
    k.x = p.x; k.z = p.z; k.vx = vx; k.vz = vz; k.ax = ax; k.az = az;
    k.raw = {p.x - offset_.x, p.z - offset_.z};
    k.lastUpdateMs = now;
    k.seenThisFrame = live;

    if (couchOccupied_ && st != person::FState::Walking) {
      // weight on the couch: the (one) person is sitting there, wherever the radar puts them
      watch_.calm();
      k.state = PState::OnCouch;
    } else {
      switch (st) {
        case person::FState::Walking: k.state = PState::Walking; break;
        case person::FState::Checking:
          if (before != st) suspicions_++;
          k.state = PState::FallSuspected;
          break;
        case person::FState::Fall:
          if (before != st) {
            k.state = PState::Fallen;
            char d[sizeof(Event::details) + 40];
            snprintf(d, sizeof d, "%s (%s)", watch_.reason, where(p));
            pushEvent("fall", d, true, k.id, p);
          }
          k.state = PState::Fallen;
          break;
        default: k.state = PState::Still;
      }
    }
    if (k.state != PState::Fallen) calibrate(now);
  }

  // ------------------------------------------------------------ association
  void associate(const Vec2 *meas, const Vec2 *raws, int n, uint32_t now) {
    bool used[MAX_TRACKS] = {false, false, false};
    bool done[MAX_TRACKS] = {false, false, false};
    // greedy nearest pairs (n <= 3, so this is exact enough)
    for (int round = 0; round < n; round++) {
      float best = 1e9f;
      int bi = -1, bj = -1;
      for (int i = 0; i < MAX_TRACKS; i++) {
        const Track &t = tracks_[i];
        if (!t.active || done[i]) continue;
        float dt = fminf((now - t.lastUpdateMs) / 1000.0f, 0.3f);  // don't extrapolate far
        float px = t.x + t.vx * dt, pz = t.z + t.vz * dt;
        float gap = (now - t.lastSeenMs) / 1000.0f;
        float gate = TRACK_GATE_M + fminf(gap * 0.5f, 1.0f);  // lost people may reappear further away
        for (int j = 0; j < n; j++) {
          if (used[j]) continue;
          float d = fminf(hypotf(meas[j].x - px, meas[j].z - pz), hypotf(meas[j].x - t.x, meas[j].z - t.z));
          if (d < gate && d < best) { best = d; bi = i; bj = j; }
        }
      }
      if (bi < 0) break;
      done[bi] = used[bj] = true;
      filterUpdate(tracks_[bi], meas[bj], now);
      tracks_[bi].raw = raws[bj];
    }
    for (int j = 0; j < n; j++) {
      if (used[j]) continue;
      if (activeCount() >= maxPeople_) break;
      for (auto &t : tracks_)
        if (!t.active) { startTrack(t, meas[j], raws[j], now); break; }
    }
  }

  int activeCount() const {
    int c = 0;
    for (const auto &t : tracks_) c += t.active ? 1 : 0;
    return c;
  }

  void startTrack(Track &t, Vec2 p, Vec2 raw, uint32_t now) {
    t = Track();
    t.active = true;
    t.id = nextId_++;
    if (nextId_ == 0) nextId_ = 1;
    t.x = p.x; t.z = p.z;
    t.raw = raw;
    t.lastSeenMs = t.lastUpdateMs = t.createdMs = now;
    t.lastMovingMs = 0;
    t.seenThisFrame = true;
    t.updates = 1;
    // a person appearing right next to the couch after a fast bed exit
    if (bedWatch_ && couch_.distanceTo(p) < 1.0f) {
      t.state = PState::FallSuspected;
      t.suspectMs = bedWatchStartMs_;
      t.suspectPos = p;
      t.fromBed = true;
      bedWatch_ = false;
    }
  }

  // alpha-beta-gamma filter on X and Z, then jerk from the change in acceleration
  void filterUpdate(Track &t, Vec2 m, uint32_t now) {
    float gap = (now - t.lastSeenMs) / 1000.0f;
    float dt = (now - t.lastUpdateMs) / 1000.0f;
    if (dt < 0.02f) dt = 0.02f;
    if (gap > 0.4f) {
      // re-acquired after being lost: restart the motion estimate (no stale speed, no fake jerk)
      t.x = m.x; t.z = m.z; t.vx = t.vz = t.ax = t.az = 0;
      t.jerk = 0; t.updates = 1;
    } else {
      if (dt > 0.5f) dt = 0.5f;
      float pax = t.ax, paz = t.az;
      float xp = t.x + t.vx * dt + 0.5f * t.ax * dt * dt;
      float zp = t.z + t.vz * dt + 0.5f * t.az * dt * dt;
      float vxp = t.vx + t.ax * dt, vzp = t.vz + t.az * dt;
      float rx = m.x - xp, rz = m.z - zp;
      t.x = xp + FILTER_ALPHA * rx;
      t.z = zp + FILTER_ALPHA * rz;
      t.vx = vxp + FILTER_BETA * rx / dt;
      t.vz = vzp + FILTER_BETA * rz / dt;
      t.ax = t.ax + 2.0f * FILTER_GAMMA * rx / (dt * dt);
      t.az = t.az + 2.0f * FILTER_GAMMA * rz / (dt * dt);
      t.updates++;
      if (t.updates > 4) {
        float j = hypotf(t.ax - pax, t.az - paz) / dt;
        t.jerk += JERK_SMOOTHING * (j - t.jerk);
      }
    }
    t.peakJerk = fmaxf(t.peakJerk * 0.85f, t.jerk);
    t.lastSeenMs = t.lastUpdateMs = now;
    t.seenThisFrame = true;
    float sp = t.speed();
    if (sp > FALL_MIN_PRIOR_SPEED) t.lastMovingMs = now;
    if (sp >= t.peakSpeed || now - t.peakSpeedMs > 1500) { t.peakSpeed = sp; t.peakSpeedMs = now; t.t80Ms = 0; }
    if (!t.t80Ms && sp < 0.8f * t.peakSpeed) t.t80Ms = now;
    // learn the person's normal jerk while they walk steadily (not during a stop)
    if (t.updates > 8 && sp > STILL_SPEED && t.peakJerk < 2.0f * t.jerkBase + 5.0f)
      t.jerkBase += 0.03f * (t.jerk - t.jerkBase);
  }

  // -------------------------------------------------- couch reference point
  void calibrate(uint32_t now) {
    if (!couchOccupied_) return;
    Vec2 c = couch_.center();
    Track *best = nullptr;
    float bd = CALIB_SEARCH_RADIUS;
    for (auto &t : tracks_) {
      if (!t.active || t.state == PState::Fallen) continue;
      float d = hypotf(t.x - c.x, t.z - c.z);
      if (d < bd) { bd = d; best = &t; }
    }
    if (!best) return;
    if (best->state != PState::FallSuspected) best->state = PState::OnCouch;
    if (!CALIB_ENABLED || !best->seenThisFrame) return;
    // only while the person is clearly settled on the couch: steady weight, close, not moving
    if (now - couchSinceMs_ < CALIB_SETTLE_MS || now - weightUnsteadyMs_ < CALIB_SETTLE_MS) return;
    if (best->speed() > CALIB_MAX_SPEED || couch_.distanceTo(best->pos()) > 0.5f) return;
    // error between where the radar thinks the person is and where the couch is
    Vec2 want = {c.x - best->raw.x, c.z - best->raw.z};
    if (hypotf(want.x - offset_.x, want.z - offset_.z) > 0.6f) return;  // outlier
    offset_.x += CALIB_RATE * (want.x - offset_.x);
    offset_.z += CALIB_RATE * (want.z - offset_.z);
    float m = hypotf(offset_.x, offset_.z);
    if (m > CALIB_MAX_OFFSET) { offset_.x *= CALIB_MAX_OFFSET / m; offset_.z *= CALIB_MAX_OFFSET / m; }
    offsetDirty_ = true;
  }

  // ----------------------------------------------------- fall state machine
  void updateState(Track &t, uint32_t now) {
    bool lost = t.lost(now);
    // a single missed radar frame is not a stop: only act on fresh data or on a real loss
    if (!t.seenThisFrame && !lost) return;
    float sp = lost ? 0.0f : t.speed();
    switch (t.state) {
      case PState::Walking:
      case PState::Still:
        t.state = sp > STILL_SPEED ? PState::Walking : PState::Still;
        // Was moving fast enough recently, and has now stopped (or vanished)?
        if (t.updates > 4 && t.peakSpeed > FALL_MIN_PRIOR_SPEED && now - t.peakSpeedMs < 1500 &&
            (lost || sp < ABRUPT_STOP_SPEED)) {
          uint32_t stopMs = t.t80Ms ? now - t.t80Ms : 0;  // 0 = vanished while still fast
          float ratio = t.jerkRatio();
          bool spike = t.peakJerk > JERK_FALL_THRESHOLD || ratio > JERK_RATIO_THRESHOLD;
          bool abrupt = stopMs <= ABRUPT_STOP_MS;
          bool excluded = (couchOccupied_ && couch_.contains(t.pos(), 0.3f)) ||
                          (lost && door_.contains(t.pos(), 0.1f));
          // slowing to a stop right at a chair = sitting down (vanishing mid-motion still counts)
          for (int i = 0; i < CHAIR_COUNT; i++)
            if (stopMs > 0 && chairs_[i].contains(t.pos(), CHAIR_SIT_MARGIN)) excluded = true;
          if ((spike || abrupt) && !excluded) {
            t.state = PState::FallSuspected;
            t.suspectMs = now;
            t.suspectPos = t.pos();
            t.stillSinceMs = t.walkSinceMs = 0;
            t.fromBed = false;
            snprintf(t.reason, sizeof t.reason, "abrupt stop (jerk %.0f m/s3 = x%.1f normal, stop %u ms)",
                     t.peakJerk, ratio, (unsigned)stopMs);
            suspicions_++;
          }
          t.peakSpeed = 0;  // judge each stop once
        }
        break;
      case PState::OnCouch:
        if (!couchOccupied_) t.state = sp > STILL_SPEED ? PState::Walking : PState::Still;
        break;
      case PState::FallSuspected: {
        float moved = hypotf(t.x - t.suspectPos.x, t.z - t.suspectPos.z);
        if (!lost && sp > 0.4f) {
          if (!t.walkSinceMs) t.walkSinceMs = now;
        } else {
          t.walkSinceMs = 0;
        }
        if ((!lost && sp > STILL_SPEED && moved > FALL_CANCEL_DISTANCE) ||
            (t.walkSinceMs && now - t.walkSinceMs > 1000)) {
          t.state = PState::Walking;  // walked on: it was not a fall
          break;
        }
        if (lost && door_.contains(t.pos(), 0.1f)) {
          t.state = PState::Still;  // vanished at the door: left the room
          break;
        }
        if (lost || sp < STILL_SPEED) {
          if (!t.stillSinceMs) t.stillSinceMs = now;
          if (now - t.stillSinceMs >= FALL_CONFIRM_MS) {
            t.state = PState::Fallen;
            char d[sizeof(Event::details) + 40];
            snprintf(d, sizeof d, "%s, then no movement %s",
                     t.fromBed ? "Fast exit from bed" : t.reason, where(t.pos()));
            if (d[0] >= 'a' && d[0] <= 'z') d[0] -= 32;
            pushEvent("fall", d, true, t.id, t.pos());
          }
        } else {
          t.stillSinceMs = 0;
        }
        if (t.state == PState::FallSuspected && now - t.suspectMs > FALL_CONFIRM_MS + 5000) {
          t.state = PState::Walking;  // never settled: give up
        }
        break;
      }
      case PState::Fallen: {
        if (FALL_LATCH) break;
        float moved = hypotf(t.x - t.suspectPos.x, t.z - t.suspectPos.z);
        if (!lost && sp > 0.4f && moved > FALL_CANCEL_DISTANCE) {
          t.state = PState::Walking;
          pushEvent("fall_cleared", "Person got up and walked", false, t.id, t.pos());
        }
        break;
      }
    }
  }

  // fast exit from the couch: watch who appears next to it
  Vec2 bedSide() const { return {COUCH_X0 - 0.35f, (COUCH_Z0 + COUCH_Z1) * 0.5f}; }
  void startBedWatch(uint32_t now) {
    bedWatch_ = true;
    bedWatchFallen_ = false;
    bedWatchStartMs_ = now;
    // a radar track already next to the couch is the person who came off it
    if (maxPeople_ == 1) return;  // checkBedWatch looks for the person
    Track *best = nullptr;
    float bd = 1.2f;
    for (auto &t : tracks_) {
      if (!t.active) continue;
      float d = couch_.distanceTo(t.pos());
      if (d < bd) { bd = d; best = &t; }
    }
    if (best) {
      best->state = PState::FallSuspected;
      best->suspectMs = now;
      best->suspectPos = best->pos();
      best->stillSinceMs = 0;
      best->fromBed = true;
      bedWatch_ = false;
      suspicions_++;
    }
  }
  void checkBedWatch(uint32_t now) {
    // nobody seen moving away within the confirm time: probably lying beside the couch
    if (bedWatchFallen_) return;
    if (maxPeople_ == 1 && follower_.how == person::How::Live) { bedWatch_ = false; return; }  // seen moving: up and about
    if (now - bedWatchStartMs_ >= FALL_CONFIRM_MS) {
      bedWatchFallen_ = true;
      bedWatch_ = false;
      fallenBedSide_ = true;
      pushEvent("fall", "Fast exit from bed, then no movement beside the bed", true, 0, bedSide());
    }
  }

  const char *where(Vec2 p) const {
    static char buf[40];
    if (couch_.contains(p, 0.3f)) return "beside the bed";
    for (int i = 0; i < CHAIR_COUNT; i++)
      if (chairs_[i].contains(p, CHAIR_ZONE_MARGIN)) {
        snprintf(buf, sizeof buf, "near %s", chairNames_[i]);
        return buf;
      }
    if (door_.contains(p)) return "near the door";
    return "on the floor";
  }

  void pushEvent(const char *type, const char *details, bool active, uint8_t id, Vec2 p) {
    Event e;
    strncpy(e.type, type, sizeof e.type - 1); e.type[sizeof e.type - 1] = 0;
    strncpy(e.details, details, sizeof e.details - 1); e.details[sizeof e.details - 1] = 0;
    RoomStatus rs = roomStatus();
    if (!strcmp(type, "fall")) rs = RoomStatus::FallRisk;
    strncpy(e.bedStatus, roomStatusName(rs), sizeof e.bedStatus - 1); e.bedStatus[sizeof e.bedStatus - 1] = 0;
    e.active = active;
    e.personId = id;
    e.x = p.x; e.z = p.z;
    if (evCount_ == EV_CAP) { evHead_ = (evHead_ + 1) % EV_CAP; evCount_--; }  // drop oldest
    events_[(evHead_ + evCount_) % EV_CAP] = e;
    evCount_++;
  }

  person::Follower follower_;
  person::FallWatch watch_;
  person::Speed speed_;
  Track tracks_[MAX_TRACKS];
  int maxPeople_ = MAX_PEOPLE;
  uint8_t nextId_ = 1;
  Vec2 fwd_{1, 0}, lat_{0, 1};
  Vec2 radarPos_{RADAR_POS_X, RADAR_POS_Z};
  float yawDeg_ = RADAR_YAW_DEG;
  bool flip_ = RADAR_FLIP_X;
  Vec2 offset_{0, 0};
  bool offsetDirty_ = false;
  Box couch_, door_, chairs_[CHAIR_COUNT];
  const char *chairNames_[CHAIR_COUNT] = CHAIR_NAMES;
  char chairZoneNames_[CHAIR_COUNT][24];
  float couchKg_ = 0;
  bool couchOccupied_ = false;
  uint32_t pendingSince_ = 0, couchSinceMs_ = 0, lastAboveOccMs_ = 0, dropStartMs_ = 0, emptySinceMs_ = 0;
  float occKg_ = 0;
  uint32_t weightUnsteadyMs_ = 0;
  bool bedWatch_ = false, bedWatchFallen_ = false, fallenBedSide_ = false;
  uint32_t bedWatchStartMs_ = 0;
  uint32_t lastFrameMs_ = 0;
  uint32_t suspicions_ = 0;
  static const int EV_CAP = 8;
  Event events_[EV_CAP];
  int evHead_ = 0, evCount_ = 0;
};

}  // namespace fds
