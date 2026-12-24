#pragma once
// Climbs, roof jumps and hiding spots recorded from players in earlier matches, built into the server so that bots
// know some on every server. The files are src/bots/learned/*.txt: a "world <id>" line (NavMap::world), then "spot"
// lines (hiding.h) and climbs (climbs.h).
#include <cstdint>
#include <string>

namespace acr::bots {

std::string learned_before(uint32_t world);  // the map's file, empty when nothing was recorded there

}  // namespace acr::bots
