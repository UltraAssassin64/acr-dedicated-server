#pragma once
#include <cstdint>
#include <vector>

namespace acrc {
// Adds our "LEVELS AND CREDITS" page to the game's Data Hub (F2) > Templar Profile. The page is added in
// memory while the game loads its menu; no game file is changed.
void menu_page_install();
// Builds a copy of the main menu movie with our page in it. False if this isn't that movie.
bool menu_page_add(const uint8_t* movie, uint32_t size, std::vector<uint8_t>& out);
}  // namespace acrc
