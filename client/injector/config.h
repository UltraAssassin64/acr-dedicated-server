#pragma once
#include <string>
#include <vector>

namespace acrc {

// Settings from acr-client.ini in the game folder. See acr-client.ini.example.
struct InjectorConfig {
  // [Server]
  std::string host = "127.0.0.1";                                   // where redirected hosts go
  std::vector<std::string> redirect_hosts = {"onlineconfigservice.ubi.com"};
  unsigned http_port = 80;                                          // the server's online-config (HTTP) port
  // [Account]
  std::string username;
  std::wstring password;
  std::string cd_key = "AAAA-AAAA-AAAA-AAAA";
  // [Game]
  std::vector<std::wstring> executables = {L"ACRMP.exe"};           // processes the injector acts in
  unsigned product_id = 40;                                         // Uplay/Orbit product id of ACR
  std::wstring save_dir = L"acr-saves";                             // relative to the game folder
  bool import_animus_saves = true;                                  // copy orbit\saves on first run
  bool live_rules = true;                                           // put a server's new game rules into the running game (rules.cpp)
  bool menu_page = true;                                            // "LEVELS AND CREDITS" in the game's menu (menu_page.cpp)
  bool profile_sync = true;                                         // load level/credit changes made on the server (profile.cpp)
  // [Fixes]
  bool cpu_affinity = true;                                         // keep the game off CPU 0
  // [Input]  controller hot-plug (input.cpp)
  bool input_hot_swap = true;                                       // turn on the exe module's HotSwapping
  bool input_log_pads = true;                                       // log XInput pad connects/disconnects
  // [Offline]  built-in server used when [Server] Host does not answer
  std::string offline_mode = "auto";                                // auto | always | off
  unsigned offline_probe_ms = 2000;                                 // how long to wait for Host
  std::wstring offline_dir = L"acr-offline";                        // accounts and stats, relative to game folder
  std::wstring offline_gamesettings = L"acr-offline\\gamesettings_c16233.cxb";  // user-supplied rules file
  bool offline_verbose = false;                                     // packet-level server log
  // [Bots]  experiment: one standing bot in matches this machine hosts
  bool pb_skip_bots = true;                                         // PunkBuster never kicks a bot (pb_bots.cpp)
  bool bot_test = false;
  int bot_test_team = -1;                                           // -1 = the other team
  int bot_test_join = 1;
  bool bot_test_follow = true;                                     // bot copies the host's match-flow state                                           // 1 = run the game's own "player arrived" step
  std::wstring bot_test_name = L"EzioAuditore";
  int bot_test_skin = -2;                                           // -2 = skip, -1 = host's + 1, else that id
  // [Debug]
  int probe_level = 0;                                             // 2 = also the match loop (probe.cpp)
  bool probe = false;                                               // research logging hooks (probe.cpp)
  bool console = false;                                             // research console (console.cpp)
  unsigned console_port = 27999;                                    // on 127.0.0.1 only
  std::wstring autorun;                                             // console commands run at start
  std::string net_log;                                              // message log file (netlog) started at start
  std::string net_log_skip;                                         // message names it leaves out (empty = default)
  std::string anim_log;                                             // animation log file (animlog) started at start
  std::string peer_log;                                             // peer packet log file (peerlog) started at start
  // [Log]
  bool log = true;
  std::wstring log_file = L"acr-client.log";

  bool load(const std::wstring& path);
};

extern InjectorConfig g_cfg;
extern std::wstring g_game_dir;  // with trailing backslash

}  // namespace acrc
