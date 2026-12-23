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
// The server's match settings as it last gave them, in the order of kMatchFields (bots -1 = no match). False while
// signed out or if the server doesn't let this player change them.
constexpr int kMatchFields = 6;  // bots, difficulty, attack, near, xp, credits
bool match_now(int out[kMatchFields]);
// Sends what the menu changed, without waiting.
void match_change(const int want[kMatchFields]);
}  // namespace acrc
