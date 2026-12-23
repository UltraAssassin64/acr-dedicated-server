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
// The server's settings and those of each bot in the match, as it last gave them, in the order of kMatchNames
// and kBotNames (profile.cpp). False while signed out or if the server doesn't let this player change them. The last
// ones are the game's own rules, -1 on a server without them, and "reset", which is always 0.
constexpr int kMatchFields = 24;
constexpr int kBotSettings = 15;  // the ones before the rules
constexpr int kBotFields = 12;
bool match_now(int out[kMatchFields]);
bool bot_now(const std::string& name, int out[kBotFields]);  // also false if no bot in the match has that name
// Sends what the menu changed, without waiting; -1 = leave as it is.
void match_change(const int want[kMatchFields]);
void bot_change(const std::string& name, const int want[kBotFields]);
void bot_remove(const std::string& name);
void bot_add();
// A menu page is showing these settings: ask the server every second for a while instead of every three.
void match_watch();
}  // namespace acrc
