#pragma once
// The game settings bundle (gamesettings_c16233.cxb), which every game loads from the server, and the rules this
// server changes in it: ability cooldowns, match length and so on.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace acr {

struct BundleEntry {
  std::string name;
  size_t record = 0;  // where the directory has it
  const uint8_t* data = nullptr;
  size_t size = 0;
};
// Empty when it isn't a bundle or is cut short. The entries point into gs.
std::vector<BundleEntry> read_bundle(const std::vector<uint8_t>& gs);
bool unpack_entry(const BundleEntry& e, std::string& xml);
std::string pack_entry(const std::string& xml);  // "" when the game couldn't load the result

struct GameRules {
  // Percent of the game's own value.
  int cooldowns = 100;  // of all abilities
  int length = 100;     // of a match, or of each round
  int wait = 100;       // for a new target
  int finish = 100;     // time to finish off a target somebody else killed
  // 0 = the game's own.
  int rounds = 0;   // of modes with rounds
  int players = 0;  // a match needs to start
  int most = 0;     // players in a match
  int idle = 0;     // minutes until a player who doesn't move is removed

  bool standard() const;
};
struct RuleField {
  const char* name;  // on the menu page, in the server window and in the saved file
  int GameRules::*value;
  int standard, min, max;  // 0 is also fine when it is the standard
};
const std::vector<RuleField>& rule_fields();
bool rule_allows(const RuleField& f, int v);

// gs with these rules in it; entries the rules leave alone keep their bytes. Empty with a reason in `error` when gs
// can't be read.
std::vector<uint8_t> apply_rules(const std::vector<uint8_t>& gs, const GameRules& rules, std::string* error);
// The values behind the rules, for the client to write into a running game, -1 where a mode has none:
//   mode <idGameMode> <MinPlayers> <PrivateMinPlayers> <MaxPlayers> <MaxPlayersPerTeam> <PlayerThresholdForEndSession>
//        <GameDuration> <Duration3Teams> <Duration4Teams> <NumberOfRounds> <MinWaitTime> <MaxWaitTime>
//   global <MaxTimeNotMoving> <ActiveTimeForFinishKillContracts> <FinishKillWindowOfOpportunityLength>
//   cooldown <the ability's Index> <uncrafted> <crafted> <crafted further>
std::string rule_values(const std::vector<uint8_t>& gs);
// Games keep each bundle under its name, so every set of rules needs its own.
std::string rules_name(const std::string& base, const std::vector<uint8_t>& gs);

}  // namespace acr
