#pragma once
#include <cstdint>
#include <string>

namespace acrc {
// A server's game rules (SERVER SETTINGS), written straight into the running game. The game reads its
// modes, abilities, shop items and global values once, at login, and keeps them; most are looked up again each time
// they count.
void rules_install();
// The server's rules as GET /acr/rules lists them (GameRules::text in src/services/rules.h). From any thread.
void rules_set(const std::string& values);
// From the game's own thread, every frame: puts new rules in. How many players a match takes waits until it is over.
// True when the player's level or what it unlocks may have changed: the profile has to be loaded again.
bool rules_tick(bool in_match);

uint32_t rule_id(const std::string& key);  // as in src/services/rules.cpp
// For the menu, by the rule's id: its value and what the game itself has. False = this server has no such rule.
bool rule_now(uint32_t id, int& value, int& standard);
}  // namespace acrc
