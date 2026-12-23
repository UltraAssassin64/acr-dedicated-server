#pragma once
#include <string>

namespace acrc {
// A server's game rules (SERVER SETTINGS > GAME RULES), written straight into the running game. The game reads its
// modes, abilities and global values once, at login, and keeps them; most are looked up again each time they count.
void rules_install();
// The server's rules as GET /acr/rules lists them (src/services/rules.h). From any thread.
void rules_set(const std::string& values);
// From the game's own thread, every frame: puts new rules in. How many players a match takes waits until it is over.
void rules_tick(bool in_match);
}  // namespace acrc
