#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include "services/matchmaker.h"

namespace acr {

// Quazal GameSession (protocol 42). Type 1 = match, type 2 = party ("group session").
struct GameSession {
  uint32_t type = 0, id = 0;
  uint32_t host = 0;
  std::vector<std::pair<uint32_t, uint32_t>> attrs;  // ordered as the host sent them
  std::set<uint32_t> participants;                   // includes the host once they join
  uint32_t attr(uint32_t key, uint32_t def = 0) const {
    for (auto& a : attrs) if (a.first == key) return a.second;
    return def;
  }
};

struct Invitation {
  uint32_t type, id, from;
  std::string message;
  uint64_t when;
};

struct GameSessions {
  Matchmaker matchmaker;
  std::map<std::pair<uint32_t, uint32_t>, GameSession> all;
  std::map<uint32_t, std::vector<Invitation>> invitations;  // invitee pid -> invitations
  std::map<uint32_t, std::vector<std::string>> urls;        // pid -> URLs from RegisterURLs
  uint32_t next_id = 0x1000;
  // 42.4 MigrateSession: old key -> the key it moved to, so every remaining player that asks
  // lands in the same new session.
  std::map<std::pair<uint32_t, uint32_t>, std::pair<uint32_t, uint32_t>> migrated;
  // Sessions closed in the last couple of minutes, so a MigrateSession that arrives just after
  // the old host's own leave can still be honoured. Value: (closed at, session).
  std::map<std::pair<uint32_t, uint32_t>, std::pair<int64_t, GameSession>> recently_closed;
};

// Quazal DateTime: year<<26 | month<<22 | day<<17 | hour<<12 | minute<<6 | second (UTC).
uint64_t quazal_now();

}  // namespace acr
