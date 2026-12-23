#include "config.h"
#include "../common/text.h"
#include <sstream>

namespace acrc {

InjectorConfig g_cfg;
std::wstring g_game_dir;

static std::vector<std::string> split_list(const std::string& s) {
  std::vector<std::string> out;
  std::string item;
  std::stringstream ss(s);
  while (std::getline(ss, item, ',')) {
    size_t a = item.find_first_not_of(" \t"), b = item.find_last_not_of(" \t");
    if (a != std::string::npos) out.push_back(item.substr(a, b - a + 1));
  }
  return out;
}

bool InjectorConfig::load(const std::wstring& path) {
  if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
  host = narrow(ini_get(path, L"Server", L"Host", widen(host).c_str()));
  std::string hosts = narrow(ini_get(path, L"Server", L"RedirectHosts", L""));
  if (!hosts.empty()) redirect_hosts = split_list(hosts);
  http_port = (unsigned)_wtoi(ini_get(path, L"Server", L"HttpPort", L"80").c_str());
  if (!http_port || http_port > 65535) http_port = 80;
  username = narrow(ini_get(path, L"Account", L"Username", L""));
  password = ini_get(path, L"Account", L"Password", L"");
  cd_key = narrow(ini_get(path, L"Account", L"CdKey", widen(cd_key).c_str()));
  std::string exes = narrow(ini_get(path, L"Game", L"Executables", L""));
  if (!exes.empty()) {
    executables.clear();
    for (auto& e : split_list(exes)) executables.push_back(widen(e));
  }
  product_id = (unsigned)_wtoi(ini_get(path, L"Game", L"ProductId", L"40").c_str());
  save_dir = ini_get(path, L"Game", L"SaveDir", save_dir.c_str());
  live_rules = ini_get_bool(path, L"Game", L"LiveRules", live_rules);
  menu_page = ini_get_bool(path, L"Game", L"MenuPage", menu_page);
  profile_sync = ini_get_bool(path, L"Game", L"ProfileSync", profile_sync);
  import_animus_saves = ini_get_bool(path, L"Game", L"ImportAnimusSaves", import_animus_saves);
  cpu_affinity = ini_get_bool(path, L"Fixes", L"CpuAffinity", cpu_affinity);
  input_hot_swap = ini_get_bool(path, L"Input", L"HotSwap", input_hot_swap);
  input_log_pads = ini_get_bool(path, L"Input", L"LogPads", input_log_pads);
  offline_mode = narrow(ini_get(path, L"Offline", L"Mode", widen(offline_mode).c_str()));
  offline_probe_ms = (unsigned)_wtoi(ini_get(path, L"Offline", L"ProbeTimeoutMs", L"2000").c_str());
  offline_dir = ini_get(path, L"Offline", L"DataDir", offline_dir.c_str());
  offline_gamesettings = ini_get(path, L"Offline", L"GameSettings", offline_gamesettings.c_str());
  offline_verbose = ini_get_bool(path, L"Offline", L"Verbose", offline_verbose);
  pb_skip_bots = ini_get_bool(path, L"Bots", L"PbSkipBots", pb_skip_bots);
  bot_test = ini_get_bool(path, L"Bots", L"Test", bot_test);
  bot_test_team = _wtoi(ini_get(path, L"Bots", L"TestTeam", L"-1").c_str());
  bot_test_join = _wtoi(ini_get(path, L"Bots", L"TestJoin", L"1").c_str());
  bot_test_follow = ini_get_bool(path, L"Bots", L"TestFollow", bot_test_follow);
  bot_test_name = ini_get(path, L"Bots", L"TestName", L"EzioAuditore");
  bot_test_skin = _wtoi(ini_get(path, L"Bots", L"TestCharacter", L"-2").c_str());
  probe_level = _wtoi(ini_get(path, L"Debug", L"Probe", L"0").c_str());
  probe = probe_level > 0;
  console = _wtoi(ini_get(path, L"Debug", L"Console", L"0").c_str()) != 0;
  console_port = (unsigned)_wtoi(ini_get(path, L"Debug", L"ConsolePort", L"27999").c_str());
  autorun = ini_get(path, L"Debug", L"Autorun", L"");
  net_log = narrow(ini_get(path, L"Debug", L"NetLog", L""));
  net_log_skip = narrow(ini_get(path, L"Debug", L"NetLogSkip", L""));
  anim_log = narrow(ini_get(path, L"Debug", L"AnimLog", L""));
  peer_log = narrow(ini_get(path, L"Debug", L"PeerLog", L""));
  log = ini_get_bool(path, L"Log", L"Enabled", log);
  log_file = ini_get(path, L"Log", L"File", log_file.c_str());
  return true;
}

}  // namespace acrc
