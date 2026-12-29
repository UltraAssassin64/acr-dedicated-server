#pragma once
#include <cstdint>
#include <vector>

namespace acr::bots {

// NetCharacter "Unreliable" dataset (ds 1) of a NetPlayer: the body's movement.
//
// Bit stream (MSB first; a value of 8+ bits is written as its little-endian bytes):
//   { 1, skip code, member data }* 0      skip = members passed over since the last one written
//   skip code for n: k zeros, a 1, then n - (2^k - 1) in k bits (k = smallest with 2(2^k-1) >= n)
// Members (in this order): 0 NetPos, 1 HumanGroundData, 2 HumanNarrowObjectData,
// 3 HumanRagdollData, 4 NetPosInAir, 5 NetRot, 6 SpeedBoost.
//   NetPos: s16 x*100, s16 y*100, u16 {bit15 has-camera, 15-bit z*100+1}, f32 time (session
//           clock, s), [camera: s16 x, s16 y, u8 yaw = (180 - degrees) * 256/360, s8 pitch], 1 bit extra (+ payload)
//   Ground: u8 speed*127, u8 speed2*127, u8 flags (low 2 bits mode), 3x s8 facing*128,
//           [mode 1: 3x s8] [mode 3: 3x s16 pos], f32 time
//   Narrow: u32 of four parts from the low bits up: 10 x 128, 10 of 0, 10 x 128 standing or 0 walking, 2 flags (the
//           higher one: with a place at the end), u16 speed * 2048, 3x s8 facing*127, [3x s16 pos], f32 time
//   Ragdoll: s16 z*100 of the head, two hands and two feet, s16 x*100, y*100, z*100 of the hips, u32 time (session clock, ms), u32 0
// (exe: member writers in vtables @224c908.., dataset loop @16de6a0, skip code @14cffb0).

struct BodyFrame {
  float x = 0, y = 0, z = 0;  // metres
  float t = 0;                // session time in seconds (what the host's own frames carry)
  float fx = 1, fy = 0;       // facing (unit vector)
  float speed = 0;            // 0 standing .. ~0.4 running (as the game sends it)
  uint8_t gait = 0x08;         // Ground flags: 08 standing / walking, 0c fast walk, 00 running
  bool ground = true;         // false = position only (what a not yet spawned player sends)
  // On a beam (HumanNarrowObjectData, in place of the ground data), at beam_speed metres per second.
  bool beam = false;
  float beam_speed = 0;
  bool beam_run = false;  // running over it, as over a rope; the game then sends 2.25 for its speed
  // In a kill / stun animation: the game sets the sign bit of NetPos' time (not Ground's).
  bool acting = false;
  // The body sinks to the ground by itself (HumanRagdollData, in place of the ground data).
  bool falling = false;
  bool in_air = false;  // jumping or falling: the place once more and the way it faces, or other games don't let the body fall
  float fall_z[5] = {};                 // head, hands, feet
  float hips_x = 0, hips_y = 0, hips_z = 0;
  // The player's camera, looking from there at the body.
  bool camera = false;
  float cam_x = 0, cam_y = 0;
  int8_t cam_pitch = -16;
  // S2C_Transition repeated inside NetPos, as the game does in the frame after the message:
  // the time of the hit it belongs to and the message's payload (empty = none).
  float event_hit = 0;
  std::vector<uint8_t> event;
};

std::vector<uint8_t> player_ds1(const BodyFrame& f);
// How a dead body sinks once its player has let go of it, `ms` ago, as recorded: fills in the falling part of `f`.
void fall_down(BodyFrame& f, uint64_t ms);

struct NetPosRead {
  bool has_pos = false;
  float x = 0, y = 0, z = 0, t = 0;  // t without the sign bit
  bool acting = false;               // the sign bit: in a kill / stun animation
};
// Reads NetPos from a ds 1 update, if it holds one.
NetPosRead read_player_ds1(const std::vector<uint8_t>& d);

// How a player's body moves, measured on a real player (animation recording of a private Manhunt).
// The speed (m/s) `dt` seconds after `v`, for a player who wants to move at `want`: nobody starts or stops at once.
float change_speed(float v, float want, float dt);
// The most someone hit by throwing knives moves, `ms` after the hit: they stand for 2 s, then limp until the
// knives' effect ends (`slow_ms` + 2 s). 100 = no limit.
float knifed_speed(uint64_t ms, uint64_t slow_ms);

// Where the attack's animation takes the attacker: straight to the victim's place, then back out of it.
struct HitMotion {
  uint32_t reach_ms = 0;               // 0 = stays where it is
  uint32_t leave_ms = 0, left_ms = 0;  // steps back between these
  float back = 0;                      // metres
  uint32_t end_ms = 2000;              // free to go
  bool drop = false;                   // from above: through the air until reach_ms
};
HitMotion hit_motion(bool stun, bool behind);
HitMotion finish_motion();  // onto a body and back off it
// From a roof onto the victim and on past it, as recorded once: 8.4 m down, 4.1 m across.
HitMotion drop_motion();
HitMotion grab_motion();  // up onto the victim's ledge, and stays there
float drop_height(float from, float to, uint64_t ms);
// Metres from where the attacker stood toward the victim, `d` metres away, `ms` after the hit.
float hit_offset(const HitMotion& m, float d, uint64_t ms);

// A path the bot can walk without map data: the places the host's own player walked.
class Trail {
 public:
  void add(float x, float y, float z);            // host position (kept when 1 m from the last point)
  size_t size() const { return pts_.size() / 3; }
  // Picks the trail point farthest from (hx, hy); false if the trail is empty.
  bool farthest_from(float hx, float hy, size_t* idx, float* dist) const;
  // Moves `pos` (a fractional index) along the trail by `metres` in `dir` (+1/-1), turning at
  // the ends. Writes the new point and the heading.
  void walk(double& pos, int& dir, float metres, float* x, float* y, float* z, float* fx, float* fy) const;
  const float* at(size_t i) const { return &pts_[i * 3]; }

 private:
  std::vector<float> pts_;
};

}  // namespace acr::bots
