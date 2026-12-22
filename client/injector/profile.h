#pragma once
#include <string>
#include <vector>

namespace acrc {
// Live profile changes: polls our server for edits to this player's level, prestige, XP and credits
// (made in the server window or with the console's `profile`) and has the game load them without a
// restart. Changes wait until no match is running.
void profile_install();
// The console's `profile [level|prestige|xp|credits <n>] ...`; a = the words, "profile" first.
std::string profile_command(const std::vector<std::string>& a);
// GET <path>?name=<this player><args> from the server the game uses. Returns the HTTP status, 0 = no answer.
int server_ask(const char* path, const std::string& args, std::string& text);
// Level, prestige and credits as the server last gave them. False while signed out or if it can't say.
bool profile_now(int out[3]);
// Sends a change from the game's menu to the server without waiting; the game then loads it as above.
void profile_change(int level, int prestige, int credits);
}  // namespace acrc
