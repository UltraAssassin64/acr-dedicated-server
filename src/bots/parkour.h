#pragma once
// Moves along the map's own parkour objects, as recorded from players: what they tell the other games
// (S2C_Transition states) and where the body goes.
#include <cstdint>
#include <vector>

namespace acr::bots {

// ---- leap of faith ----
//
// A wooden beam sticks out of a roof, a cart or stack of hay stands below. The beam's first axis points outwards. One
// steps onto it, walks to its end, leaps, and lands in the hay. All places in metres, all times in seconds after the leap.

constexpr float kLeapStep = 0.5755f;  // where one steps onto the beam, along its axis
constexpr float kLeapEdge = 1.51f;    // where one leaps
constexpr float kLeapTip = 1.8344f;   // its end
constexpr float kLeapHigh = 1.54f;    // the landing is announced this far above the hay
constexpr float kLeapSettle = 0.72f;  // from there until one lies still in the hay

struct HayPlace {
  uint32_t id = 0;
  float at[3] = {}, x[2] = {1, 0};  // its place and first axis
};

float leap_time(float drop);  // until the landing is announced, for hay `drop` metres below the beam
// Where the body is `t` seconds after the leap from `from`; dir = the beam's axis.
void leap_place(float t, const float* from, const float* dir, const float* hay, float* out);

// Off an edge without a target, from the body's place at the edge along dir. jump: with a leap, as a runner does; else
// just over it. Landing: roll = it goes on running, else it stands still for a moment.
std::vector<uint8_t> drop_off(const float* from, const float* dir, bool jump);  // type 1; type 3 without the leap
std::vector<uint8_t> gap_jump(const float* to);                                 // type 1
std::vector<uint8_t> drop_land(float fallen, bool roll);                        // type 1
std::vector<uint8_t> leap_step_on(const float* beam, const float* dir);     // type 1
std::vector<uint8_t> leap_off(const HayPlace& hay, const float* from);      // type 3
std::vector<uint8_t> leap_land(const HayPlace& hay, const float* from);     // type 1
std::vector<uint8_t> leap_in_hay();                                         // type 0

// ---- corner lantern ----
//
// A lantern hangs from the corner of a building, a thin beam sticks out of each of its two walls. One jumps off one beam,
// grabs the bar under the lantern and swings round the corner onto the other beam, or, with the extended jump, straight
// on and far down. From four recorded turns and one extended jump. HayPlace = the lantern: its first axis points away
// from the building.

constexpr float kLanternOut = 1.41136f, kLanternDown = 1.5f;  // where the hands are, from the lantern's place
constexpr float kLanternBody = 2.5f;                          // the body hangs this far below them
constexpr float kLanternPace = 6.7f;                          // m/s towards it
constexpr float kTurnLeave = 0.81f, kTurnLand = 1.03f;        // seconds after passing the lantern
constexpr float kFarOn = 12.0f;                               // the extended jump aims this far past the beam

// A point of an object's edge: where on it, which way that side faces, and the object with its axes (as NavPlace has them).
struct EdgePoint {
  float at[3], out[2];
  uint32_t id;
  const float* m;
  bool end;  // the beam's end, not its side
};

void lantern_hands(const HayPlace& lantern, float* out);
// Where the body is `t` seconds after it passed below the hands. in, on = the ways it moves before and after the turn;
// beam = where it lands.
void turn_place(float t, const float* hands, const float* in, const float* on, const float* beam, float* out);
void far_place(float t, const float* hands, const float* in, float* out);
float far_time(float drop);  // until it has come down `drop` metres below the hands

std::vector<uint8_t> beam_jump(const EdgePoint& to);                                          // type 1
std::vector<uint8_t> beam_reached(const EdgePoint& to);                                       // type 1
std::vector<uint8_t> beam_stand(const float* at, const float* a, const float* b);             // type 1: a, b = its ends
std::vector<uint8_t> beam_off(const float* to);                                               // type 3, to the ground at `to`
std::vector<uint8_t> lantern_grab(const HayPlace& lantern, const float* from, bool on_beam);  // type 3 from a beam, else 1
std::vector<uint8_t> lantern_leave(const float* aim, const float* on);                        // type 1
std::vector<uint8_t> lantern_far(const HayPlace& lantern, const float* from, const float* in);  // type 1

// ---- rope ----

std::vector<uint8_t> rope_step_on(const float* at, const float* on);  // type 1: a point of it, and the way to the next

// ---- swing pole ----
//
// A pole sticks 2 m or more out of a wall. One jumps at it, catches it with both hands, hangs below it for a moment and
// swings off on the other side. From four recorded catches and five swings. HayPlace = the pole: its first axis points
// away from the wall.

constexpr float kPoleOut = 1.2f;    // where the hands are, along it; recorded 0.88 to 1.45 m
constexpr float kPoleBody = 2.39f;  // the body hangs this far below them
constexpr float kPoleHang = 0.19f;  // seconds from the catch to the swing, at least
constexpr float kPoleWind = 0.22f;  // and from telling of the swing until the body moves

void pole_hands(const HayPlace& pole, float* out);
float pole_jump_time(const float* from, const float* hands);
float pole_swing_time(const float* hands, const float* to);  // from telling of the swing to the ground
// Where the body is `t` seconds after the jump, and after telling of the swing.
void pole_jump_place(float t, const float* from, const float* hands, float* out);
void pole_swing_place(float t, const float* hands, const float* to, float* out);

// Type 1; in = the way one jumps. Recorded only from the edge of a beam just touched. From a run it is put together from
// that and from the jump at a beam (beam_jump), which begins with the same animation: a guess.
std::vector<uint8_t> pole_jump(const HayPlace& pole, const float* in, bool from_edge);
std::vector<uint8_t> pole_catch(const HayPlace& pole, const float* in);  // RMC 22, after the number
std::vector<uint8_t> pole_hang();                                        // the same
std::vector<uint8_t> pole_swing(const float* to);                        // type 1

}  // namespace acr::bots
