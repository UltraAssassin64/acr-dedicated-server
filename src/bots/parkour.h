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

std::vector<uint8_t> leap_step_on(const float* beam, const float* dir);     // type 1
std::vector<uint8_t> leap_off(const HayPlace& hay, const float* from);      // type 3
std::vector<uint8_t> leap_land(const HayPlace& hay, const float* from);     // type 1
std::vector<uint8_t> leap_in_hay();                                         // type 0

}  // namespace acr::bots
