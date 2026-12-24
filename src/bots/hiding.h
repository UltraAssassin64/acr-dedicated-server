#pragma once
// Hiding spots (haystacks and the like) in the peer messages. The game has "interact" messages, but the
// recordings show it uses S2C_Transition for these: in, inside about 1 s later, and the same for getting out.
#include <cstdint>
#include <string>
#include <vector>

namespace acr::bots {

enum class HideMove { None, Enter, Inside, Leave, Out };

// What an S2C_Transition (RMC 21) says about hiding. `jump` gets the state bytes of an Enter, which another
// player repeats to use the same spot.
HideMove read_hide_move(const std::vector<uint8_t>& args, std::vector<uint8_t>* jump = nullptr);

// State bytes for our own Inside, Leave (towards dx, dy; it lands 2 m away) and Out.
std::vector<uint8_t> hide_enter(uint32_t id);  // id: the hay's object in the map file
std::vector<uint8_t> hide_inside();
std::vector<uint8_t> hide_leave(float dx, float dy);
std::vector<uint8_t> hide_out();

constexpr uint64_t kHideInMs = 1000;    // the way into the spot
constexpr uint64_t kHideOutMs = 500;    // the way out
constexpr float kHideOutMetres = 2.0f;

struct HidingSpot {
  float x = 0, y = 0, z = 0;
  std::vector<uint8_t> jump;
};

bool same_object(const std::vector<uint8_t>& jump, const std::vector<uint8_t>& other);  // both into the same spot
// Adds a spot a player used. The same object again only corrects its place. False if nothing is new.
bool add_spot(std::vector<HidingSpot>& spots, const HidingSpot& s);
// A spot as a line of text, and back; read_spots skips lines that make no sense.
std::string spot_text(const HidingSpot& s);
std::vector<HidingSpot> read_spots(const std::string& text);

}  // namespace acr::bots
