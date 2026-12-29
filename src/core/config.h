#pragma once
#include <cstdint>
#include <string>
#include <map>

namespace acr {

// Server configuration. Loaded from a simple "key = value" file; every key has a default.
struct Config {
  std::string bind_ip = "0.0.0.0";
  std::string public_ip = "127.0.0.1";   // address handed to clients in station URLs
  uint16_t http_port = 80;               // online config service
  uint16_t auth_port = 21056;            // Rendez-Vous authentication server
  uint16_t secure_port = 25658;          // Rendez-Vous secure server
  uint16_t nat_port1 = 21058;            // NAT check server 1
  uint16_t nat_port2 = 21059;            // NAT check server 2
  uint16_t relay_port_base = 31000;      // first relay port (one per online player)
  uint16_t relay_slots = 32;             // 0 disables the relay
  std::string access_key = "rsp8iTUt";   // PRUDP checksum key (PC); Xbox 360 build uses its own
  std::string data_dir = "data";         // accounts, profiles, wallets
  std::string bots_file;                 // bot roster; default <data_dir>/bots.txt
  std::string bot_attack = "on";         // on: bots kill their target and stun pursuers (console: bot attack on|off)
  std::string bot_climb = "learned";     // bots repeat climbs they saw; on: also climb elsewhere; off (console: bot climb ...)
  std::string bot_near = "off";          // metres bots stay within of the host, off = the whole map (console: bot near)
  std::string bot_difficulty = "normal";  // easy, normal or hard, then dials: hard hide=20 (bots/skill.h)
  std::string bot_navmesh;               // navmesh dump for network bots (client console: nav dump <file>)
  std::string matchmaking_bots;          // bots that fill public matches: off, on, then wait=25 failed=0 free=0 come_go=on (services/matchmaker.h)
  uint32_t bots_fill_to = 0;             // fill matches with bots up to this many players (0 = off)
  std::string gamesettings_path = "data/gamesettings_c16233.cxb";  // supplied by the user, never shipped
  std::string gamesettings_name = "gamesettings_c16233.cxb";
  uint32_t start_credits = 15;
  // What a match's XP and credits are turned into: "<multiplier> min=<n> max=<n>" (services/rewards.h).
  std::string xp_bonus = "1", credits_bonus = "1";
  // Who may change their own level, prestige, XP and credits from the game console (`profile`):
  // off, local (players on this PC or this network), on (everyone). The server window always can.
  std::string profile_edit = "local";
  // Who may change the bots and the game rules from the game's menu: off, local, on.
  std::string match_edit = "local";
  std::string news_title = "Welcome to acr-server";
  std::string news_body = "This is a community server.";
  std::string news_url = "https://github.com/UltraAssassin64/acr-dedicated-server";
  std::string online_config_id = "31ba374e5cb44188b8372a39ebd93c4b";  // PC; logged only
  // Client files for the Windows launcher (acr-launcher setup --server http://<public_ip>/acr/client/).
  std::string client_files_dir;          // empty = do not publish client files
  std::string client_server_name;        // shown by the launcher
  std::string client_server_host;        // host the injector redirects to; default public_ip
  std::string client_acrmp_sha256;       // accepted ACRMP.exe hashes, comma separated
  std::string client_manifest_extra;     // optional file appended to the manifest (game_file lines)
  std::string log_file;
  bool verbose = false;
  // Internet play. public_ip is what players outside your network use (your router's public
  // address, or "auto" = ask the router via UPnP). Players on the server's own network are handed
  // lan_ip instead (empty = this PC's address on that network), so they don't depend on the
  // router looping traffic back.
  std::string lan_ip;
  bool upnp = false;                     // open the server's ports on the router while it runs
  std::string upnp_extra_udp = "7959";   // more UDP ports for this PC (7959 = the game's own port)
  std::string allowed_users;             // comma separated user names; empty = anyone can log in

  // Address to hand a client that connects from client_ip (host byte order, 0 = unknown).
  std::string address_for(uint32_t client_ip) const;
  // public_ip is a real internet address and client_ip is on the server's own network.
  bool behind_same_router(uint32_t client_ip) const;
  bool user_allowed(const std::string& name) const;

  bool load(const std::string& path);
  static Config from_map(const std::map<std::string, std::string>& kv);
};

}  // namespace acr
