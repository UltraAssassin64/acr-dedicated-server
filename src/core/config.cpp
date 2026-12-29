#include "core/config.h"
#include "core/log.h"
#include "net/socket.h"
#include <algorithm>
#include <cctype>
#include <sstream>
#include <fstream>
#include <type_traits>

namespace acr {

static std::string trim(const std::string& s) {
  size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return "";
  size_t b = s.find_last_not_of(" \t\r\n");
  return s.substr(a, b - a + 1);
}

Config Config::from_map(const std::map<std::string, std::string>& kv) {
  Config c;
  auto get = [&](const char* k, auto& out) {
    auto it = kv.find(k);
    if (it == kv.end()) return;
    using T = std::decay_t<decltype(out)>;
    if constexpr (std::is_same_v<T, std::string>) out = it->second;
    else if constexpr (std::is_same_v<T, bool>) out = (it->second == "1" || it->second == "true");
    else out = (T)std::stoul(it->second);
  };
  get("bind_ip", c.bind_ip);
  get("public_ip", c.public_ip);
  get("http_port", c.http_port);
  get("auth_port", c.auth_port);
  get("secure_port", c.secure_port);
  get("nat_port1", c.nat_port1);
  get("nat_port2", c.nat_port2);
  get("relay_port_base", c.relay_port_base);
  get("relay_slots", c.relay_slots);
  get("access_key", c.access_key);
  get("data_dir", c.data_dir);
  get("bots_file", c.bots_file);
  get("bots_fill_to", c.bots_fill_to);
  get("matchmaking_bots", c.matchmaking_bots);
  get("bot_navmesh", c.bot_navmesh);
  get("bot_attack", c.bot_attack);
  get("bot_near", c.bot_near);
  get("bot_climb", c.bot_climb);
  get("bot_difficulty", c.bot_difficulty);
  get("gamesettings_path", c.gamesettings_path);
  get("gamesettings_name", c.gamesettings_name);
  get("start_credits", c.start_credits);
  get("xp_bonus", c.xp_bonus);
  get("credits_bonus", c.credits_bonus);
  get("profile_edit", c.profile_edit);
  get("match_edit", c.match_edit);
  get("news_title", c.news_title);
  get("news_body", c.news_body);
  get("news_url", c.news_url);
  get("online_config_id", c.online_config_id);
  get("client_files_dir", c.client_files_dir);
  get("client_server_name", c.client_server_name);
  get("client_server_host", c.client_server_host);
  get("client_acrmp_sha256", c.client_acrmp_sha256);
  get("client_manifest_extra", c.client_manifest_extra);
  get("log_file", c.log_file);
  get("verbose", c.verbose);
  get("lan_ip", c.lan_ip);
  get("upnp", c.upnp);
  get("upnp_extra_udp", c.upnp_extra_udp);
  get("allowed_users", c.allowed_users);
  return c;
}

bool Config::behind_same_router(uint32_t client_ip) const {
  uint32_t pub = net::parse_ipv4(public_ip);
  return client_ip && net::is_lan_ipv4(client_ip) && pub && !net::is_lan_ipv4(pub);
}

std::string Config::address_for(uint32_t client_ip) const {
  if (!behind_same_router(client_ip)) return public_ip;
  if ((client_ip >> 24) == 127) return "127.0.0.1";
  if (!lan_ip.empty()) return lan_ip;
  uint32_t l = net::local_ip_towards(client_ip);
  return l ? net::ipv4_str(l) : public_ip;
}

static std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
  return s;
}

bool Config::user_allowed(const std::string& name) const {
  if (allowed_users.empty()) return true;
  std::stringstream ss(allowed_users);
  std::string item;
  while (std::getline(ss, item, ','))
    if (lower(trim(item)) == lower(name)) return true;
  return false;
}

bool Config::load(const std::string& path) {
  std::ifstream f(path);
  if (!f) {
    LOGW("config %s not found, using defaults", path.c_str());
    return false;
  }
  std::map<std::string, std::string> kv;
  std::string line;
  while (std::getline(f, line)) {
    line = trim(line);
    if (line.empty() || line[0] == '#' || line[0] == ';') continue;
    auto eq = line.find('=');
    if (eq == std::string::npos) continue;
    kv[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
  }
  *this = from_map(kv);
  return true;
}

}  // namespace acr
