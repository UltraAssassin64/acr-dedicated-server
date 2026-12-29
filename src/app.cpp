#include "app.h"
#include <map>
#include <optional>
#include <random>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include "core/log.h"
#include "http/online_config.h"
#include "nat/nat_check.h"
#include "nat/relay.h"
#include "nat/upnp.h"
#include <chrono>
#include <mutex>
#include <thread>
#include "net/socket.h"
#include "prudp/server.h"
#include "services/profile.h"
#include "services/registry.h"
#include "services/rules.h"
#include "services/game_session.h"
#include "bots/forge.h"
#include "bots/nav.h"
#include "bots/peer.h"
#include "bots/spots.h"
#include <deque>
#include <sstream>

namespace acr {

struct App::Impl {
  ServerContext ctx;
  RmcHandler auth_handler{ctx, false};
  RmcHandler secure_handler{ctx, true};
  std::unique_ptr<prudp::Server> auth, secure;
  std::unique_ptr<OnlineConfigServer> http;
  std::unique_ptr<NatCheckServer> nat;
  Relay relay;
  ProfileEditor profiles{ctx};
  // Router port mappings (upnp = true). A router can take ~0.5 s per mapping, so mapping and
  // renewing run on their own thread and never stall the server; removed at shutdown.
  Upnp upnp;
  bool upnp_found = false;
  std::mutex upnp_mu;  // guards mapped
  std::vector<std::pair<const char*, uint16_t>> mapped;
  std::thread upnp_thread;
  std::atomic<bool> upnp_busy{false};
  std::chrono::steady_clock::time_point renew_at;
  static constexpr uint32_t kLease = 4 * 3600;

  // Bots that join a match as their own network station (`bot join` in the server window).
  std::vector<std::unique_ptr<bots::Peer>> peers;
  std::mutex cmd_mu;
  std::deque<std::string> commands;
  net::Endpoint bot_host_override;
  bool bot_logs = true, bot_skins = true;
  uint32_t bot_mode = 0;  // `bot mode`
  int bot_pose = 0;
  struct Retry { bots::PeerConfig cfg; uint64_t at; int left; };
  std::vector<Retry> retries;  // bots the host turned away while busy
  size_t next_skin = 0;
  // Characters bots pick, in order: the four confirmed (Renegade, Count, Corsair, Deacon), then the
  // rest of the ids in the game's skin table (client console `skins`), names not known yet.
  std::vector<uint8_t> skin_order = {0x42, 0x3f, 0x3a, 0x3c, 0x48, 0x47, 0x46, 0x33, 0x35, 0x49,
                                     0x3e, 0x3b, 0x39, 0x43, 0x36, 0x34, 0x37, 0x40, 0x41, 0x3d};
  // `bot nav import` reads the game's files on its own thread: a server that stops answering for that long
  // drops its players. The main loop then loads the finished maps, one per round.
  std::thread import_thread;
  std::atomic<bool> import_busy{false}, import_stop{false};
  std::deque<std::string> imported;  // guarded by cmd_mu
  void import_maps(const std::string& path, bool missing = false);
  // GET /acr/maps from a game on this same PC: reads the maps the server doesn't have yet out of its files.
  std::string maps_here(const std::string& query, uint32_t ip, bool console, int& code);
  void run_command(const std::string& line);
  // What the game's SERVER SETTINGS pages show, and GET /acr/match?name=<player>&bots=<n>&difficulty=<0-2>&... from it.
  int bots_in_match() const;
  // Bots in public matchmaking (services/matchmaker.h).
  uint32_t bot_match = 0;       // the session the bots are in or on their way to
  uint64_t match_look_at = 0;
  void matchmaking_step(uint64_t now);
  void let_bot_go(const char* why);
  std::map<uint32_t, uint64_t> bot_left;  // by pid: when it left its match
  std::string match_text() const;
  // The rules in the game settings this server hands out (the user's own file stays as it is). change() sets them; false =
  // they could not be put in and nothing changes.
  bool change_rules(const std::function<void(GameRules&)>& change);
  void follow_rules();  // what the server and its bots themselves do by them
  GameRules rules;
  int most_players(uint32_t mode) const;  // that a rule allows in this game mode; 0 = no rule
  std::string rules_file() const { return (std::filesystem::path(ctx.cfg.data_dir) / "server-settings.txt").string(); }
  void load_rules();
  // server-settings.txt: "<rule> <number>", and as the server window takes them "bot difficulty ...", "bot options ..." and
  // so on, all where they aren't what the ini says.
  void save_rules();
  bool loading_rules = false;
  struct {
    bots::Skill skill;
    bool attack = false;
    float near_m = 0;
  } ini_bots;
  std::string rule_values, rules_mark;  // GET /acr/rules, and what tells the games that it changed
  void update_rule_values();
  std::string mark_text() const { return rule_values.empty() ? "" : "rules " + rules_mark + "\n"; }
  // `tp`: where a player's own game is to put its character. Only that game can; it asks every few seconds.
  struct Teleport {
    uint32_t number;
    float to[3];
    std::chrono::steady_clock::time_point until;
  };
  std::map<uint32_t, Teleport> teleports;  // by player
  uint32_t teleport_number = 0;
  size_t test_spot = 0;  // of the test tour, from 1
  void teleport(const std::vector<std::string>& args);
  std::string teleport_text(const std::string& query, uint32_t ip);
  std::string match_change(const std::string& query, uint32_t ip, bool may_edit, int& code);
  const bots::Loadout* bot_set = nullptr;  // `bot set`: every bot gets this one (null = by level)
  struct BotOptions {
    std::optional<bots::Skill> skill;
    std::optional<bool> attack;
    const bots::Loadout* set = nullptr;
  };
  std::map<uint32_t, BotOptions> bot_options;  // by bot account: what differs from the settings for all bots
  void bot_option(const std::vector<std::string>& args);
  void own_options(uint32_t pid);
  void bot_join(std::vector<std::string> args);
  void give_back_skin(uint8_t skin);
  uint8_t take_skin(const std::vector<uint8_t>& locked);
  bool find_match_host(net::Endpoint& host, uint32_t& host_pid, GameSession** session);

  void map_ports(bool log);
  void map_async(bool log) {
    if (upnp_busy.exchange(true)) return;
    if (upnp_thread.joinable()) upnp_thread.join();
    renew_at = std::chrono::steady_clock::now() + std::chrono::seconds(kLease / 2);
    upnp_thread = std::thread([this, log] {
      map_ports(log);
      upnp_busy = false;
    });
  }
  ~Impl() {
    import_stop = true;
    if (import_thread.joinable()) import_thread.join();
    if (upnp_thread.joinable()) upnp_thread.join();
    std::lock_guard<std::mutex> lk(upnp_mu);
    for (auto& m : mapped) upnp.remove(m.first, m.second);
    if (!mapped.empty()) LOGI("[upnp] removed %zu port mappings from the router", mapped.size());
  }
};

// Ports the server needs from outside, most important first (a router may cap the number).
static std::vector<std::pair<const char*, uint16_t>> wanted_ports(const Config& c) {
  std::vector<std::pair<const char*, uint16_t>> v;
  if (c.http_port) v.push_back({"TCP", c.http_port});
  for (uint16_t p : {c.auth_port, c.secure_port, c.nat_port1, c.nat_port2}) v.push_back({"UDP", p});
  for (uint16_t p : parse_port_list(c.upnp_extra_udp)) v.push_back({"UDP", p});
  for (uint16_t i = 0; i < c.relay_slots; i++) v.push_back({"UDP", (uint16_t)(c.relay_port_base + i)});
  return v;
}

int App::clear_router_ports(const Config& cfg) {
  Upnp u;
  if (!u.discover()) return -1;
  int n = 0;
  for (auto& w : wanted_ports(cfg)) n += u.remove(w.first, w.second) ? 1 : 0;
  LOGI("[upnp] router %s: removed %d of %zu port mappings", u.router().c_str(), n, wanted_ports(cfg).size());
  return n;
}

void App::Impl::map_ports(bool log) {
  std::vector<std::pair<const char*, uint16_t>> ok;
  for (auto& w : wanted_ports(ctx.cfg))
    if (upnp.add(w.first, w.second, kLease, "acr-dedicated")) ok.push_back(w);
  if (log) LOGI("[upnp] router %s: %zu port mappings to this PC (%s)", upnp.router().c_str(), ok.size(), upnp.internal_ip().c_str());
  std::lock_guard<std::mutex> lk(upnp_mu);
  mapped = ok;
}

App::App(const Config& cfg) : d_(std::make_unique<Impl>()) {
  d_->ctx.cfg = cfg;
  const Config& c = d_->ctx.cfg;
  d_->auth = std::make_unique<prudp::Server>("auth", c.access_key, false, &d_->auth_handler);
  d_->secure = std::make_unique<prudp::Server>("secure", c.access_key, true, &d_->secure_handler);
  d_->auth_handler.set_server(d_->auth.get());
  d_->secure_handler.set_server(d_->secure.get());
  d_->ctx.secure = d_->secure.get();
  d_->http = std::make_unique<OnlineConfigServer>(c);
  d_->http->on_profile = [this](const std::string& query, uint32_t ip, bool console, int& code) {
    std::string text = d_->profiles.http(query, ip, console, code);
    // The game asks for this every few seconds: its match settings page shows what came with it.
    if (code == 200 && edit_allowed(d_->ctx.cfg.match_edit, ip)) text += d_->match_text();
    if (code == 200) text += d_->mark_text() + d_->teleport_text(query, ip);
    return text;
  };
  d_->http->on_match = [this](const std::string& query, uint32_t ip, bool console, int& code) {
    return d_->match_change(query, ip, console, code);
  };
  d_->http->on_maps = [this](const std::string& query, uint32_t ip, bool console, int& code) {
    return d_->maps_here(query, ip, console, code);
  };
  d_->http->on_rules = [this](const std::string& query, uint32_t ip, bool, int& code) {
    code = d_->profiles.asker(query, ip) ? 200 : 403;
    return code == 200 ? d_->rule_values : std::string("error you are not signed in to this server under that name\n");
  };
  d_->http->on_breakers = [this](const std::string& query, uint32_t ip, bool, int& code) {
    return d_->profiles.breakers(query, ip, code);
  };
  d_->nat = std::make_unique<NatCheckServer>(c);
  d_->auth->set_packet_logging(c.verbose);
  d_->secure->set_packet_logging(c.verbose);
  {
    std::ifstream f((std::filesystem::path(c.data_dir) / "bot-next-skin.txt").string());
    size_t n = 0;
    if (f >> n) d_->next_skin = n % d_->skin_order.size();
  }
  {
    for (auto* e : {&c.xp_bonus, &c.credits_bonus}) {
      std::string wrong;
      bool xp = e == &c.xp_bonus;
      if (!set_reward(*e, xp ? &d_->ctx.xp_bonus : &d_->ctx.credits_bonus, &wrong)) LOGW("%s: %s", xp ? "xp_bonus" : "credits_bonus", wrong.c_str());
    }
    bots::Peer::set_attack(c.bot_attack == "on");
    if (float m = (float)std::atof(c.bot_near.c_str()); m > 0) bots::Peer::set_near((std::max)(10.0f, (std::min)(500.0f, m)));
    bots::Peer::set_climb(c.bot_climb);
    bots::Peer::set_spot_dir((std::filesystem::path(c.data_dir) / "spots").string());
    bots::Skill skill;
    std::string wrong;
    if (!bots::set_skill(c.bot_difficulty, &skill, &wrong)) LOGW("[bot] bot_difficulty: %s", wrong.c_str());
    bots::Peer::set_skill(skill);
    MatchmakingSettings mm;
    if (!set_matchmaking(c.matchmaking_bots, &mm, &wrong)) LOGW("matchmaking_bots: %s", wrong.c_str());
    d_->ctx.sessions->matchmaker.settings = mm;
    d_->ini_bots = {skill, bots::Peer::attack(), bots::Peer::near_host()};
    bots::Peer::set_climb_dir((std::filesystem::path(c.data_dir) / "climbs").string());
    // Navmeshes for the bots: bot_navmesh (a dump or a folder of them), else <data_dir>/nav if it exists.
    std::error_code ec;
    std::string nav = c.bot_navmesh.empty() ? (std::filesystem::path(c.data_dir) / "nav").string() : c.bot_navmesh;
    if (!c.bot_navmesh.empty() || std::filesystem::is_directory(nav, ec)) bots::nav_load(nav);
  }
}

App::~App() = default;

static void load_overrides(ServerContext& ctx) {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::path dir = fs::path(ctx.cfg.data_dir) / "override";
  if (!fs::is_directory(dir, ec)) return;
  for (auto& e : fs::directory_iterator(dir, ec)) {
    unsigned proto = 0, method = 0;
    std::string name = e.path().filename().string();
    if (std::sscanf(name.c_str(), "%u.%u.hex", &proto, &method) != 2) continue;
    std::ifstream f(e.path());
    std::string text((std::istreambuf_iterator<char>(f)), {}), digits;
    for (char ch : text)
      if (std::isxdigit((unsigned char)ch)) digits += ch;
    std::vector<uint8_t> bytes;
    for (size_t i = 0; i + 1 < digits.size(); i += 2) bytes.push_back((uint8_t)std::stoul(digits.substr(i, 2), nullptr, 16));
    ctx.overrides[{proto, method}] = bytes;
    LOGW("override active: %u.%u replies with %zu bytes from %s", proto, method, bytes.size(), name.c_str());
  }
}

bool App::start() {
  if (!net::net_init()) return false;
  auto& ctx = d_->ctx;
  const Config& c = ctx.cfg;
  LOGI("acr-dedicated %s", ACR_VERSION);
  if (!ctx.store.open(c.data_dir, c.start_credits)) return false;
  ctx.store.load_bots(c.bots_file.empty() ? c.data_dir + "/bots.txt" : c.bots_file);
  std::ifstream gs(c.gamesettings_path, std::ios::binary);
  if (gs) {
    ctx.gamesettings.assign(std::istreambuf_iterator<char>(gs), {});
    LOGI("game settings: %s (%zu bytes)", c.gamesettings_path.c_str(), ctx.gamesettings.size());
    ctx.gamesettings_name = c.gamesettings_name;
  } else {
    LOGW("game settings file %s missing: matches will not load. See README (Game settings).", c.gamesettings_path.c_str());
  }
  d_->load_rules();
  d_->profiles.fill_bots();
  load_overrides(ctx);
  bool ok = d_->auth->start(c.bind_ip, c.auth_port) && d_->secure->start(c.bind_ip, c.secure_port) &&
            d_->nat->start();
  if (!ok) return false;
  if (c.http_port && !d_->http->start()) return false;
  if (c.relay_slots) {
    if (!d_->relay.start(c.bind_ip, c.relay_port_base, c.relay_slots)) return false;
    ctx.relay = &d_->relay;
  }
  if (c.upnp) {
    if (d_->upnp.discover()) {
      d_->upnp_found = true;
      std::string ext = d_->upnp.external_ip();
      if (ctx.cfg.public_ip == "auto" && !ext.empty()) ctx.cfg.public_ip = ext;
      if (!ext.empty() && net::is_lan_ipv4(net::parse_ipv4(ext)))
        LOGW("[upnp] the router's own public address is %s, a private one: your provider shares one address between "
             "customers (CGNAT), so players outside cannot reach this server. Use a VPN such as Hamachi instead.",
             ext.c_str());
    } else {
      LOGW("[upnp] no router answered (UPnP off on the router?). Forward the ports below by hand.");
    }
  }
  if (ctx.cfg.public_ip == "auto") {
    uint32_t lan = net::local_ip_towards(0x08080808);  // sends nothing: only asks which interface is used
    ctx.cfg.public_ip = lan ? net::ipv4_str(lan) : "127.0.0.1";
    LOGW("public_ip = auto, but the router did not give its public address; using %s (this network only)",
         ctx.cfg.public_ip.c_str());
  }
  LOGI("public address handed to clients: %s", c.public_ip.c_str());
  if (ctx.cfg.behind_same_router(net::local_ip_towards(0x08080808)) || ctx.cfg.upnp) {
    LOGI("internet play: players outside your network use %s; players on it get this PC's own address", c.public_ip.c_str());
    if (d_->upnp_found) {
      LOGI("[upnp] asking the router %s to open the ports (in the background)", d_->upnp.router().c_str());
      d_->map_async(true);
    } else {
      std::string list;
      for (auto& w : wanted_ports(c)) {
        if (w.second >= c.relay_port_base && w.second < c.relay_port_base + c.relay_slots && w.second != c.relay_port_base) continue;
        if (!list.empty()) list += ", ";
        list += std::string(w.first) + " " + std::to_string(w.second);
        if (c.relay_slots > 1 && w.second == c.relay_port_base)
          list += "-" + std::to_string(c.relay_port_base + c.relay_slots - 1);
      }
      LOGI("internet play: forward these ports on your router to this PC: %s", list.c_str());
    }
    if (c.allowed_users.empty())
      LOGW("allowed_users is empty: anyone who finds this server can create an account. Set allowed_users = name1,name2");
    else
      LOGI("only these users may log in: %s", c.allowed_users.c_str());
  }
  return true;
}

void App::poll(int timeout_ms) {
  std::vector<intptr_t> fds = {d_->auth->fd(), d_->secure->fd(), d_->nat->fd1(), d_->nat->fd2()};
  if (d_->http->fd() >= 0) fds.push_back(d_->http->fd());
  for (auto f : d_->relay.fds()) fds.push_back(f);
  for (auto& p : d_->peers) fds.push_back(p->fd());
  net::wait_readable(fds, d_->peers.empty() ? timeout_ms : (std::min)(timeout_ms, 10));
  d_->auth->poll();
  d_->secure->poll();
  d_->nat->poll();
  d_->relay.poll();
  if (d_->http->fd() >= 0) d_->http->poll();
  if (d_->upnp_found && std::chrono::steady_clock::now() >= d_->renew_at) d_->map_async(false);
  std::deque<std::string> cmds;
  std::string map_file;
  {
    std::lock_guard<std::mutex> lk(d_->cmd_mu);
    cmds.swap(d_->commands);
    if (!d_->imported.empty()) map_file = d_->imported.front(), d_->imported.pop_front();
  }
  if (!map_file.empty()) bots::nav_load(map_file);
  for (auto& c : cmds) d_->run_command(c);
  if (!d_->peers.empty()) {
    uint64_t now = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now().time_since_epoch()).count();
    for (auto& p : d_->peers) p->poll(now);
  }
  if (!d_->retries.empty()) {
    uint64_t now = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now().time_since_epoch()).count();
    for (auto it = d_->retries.begin(); it != d_->retries.end();) {
      if (now < it->at) { ++it; continue; }
      // The match may have been replaced by a new one since the refusal.
      uint32_t host_pid = 0;
      GameSession* session = nullptr;
      if (!d_->find_match_host(it->cfg.host, host_pid, &session)) {
        d_->give_back_skin(it->cfg.skin);
        it = d_->retries.erase(it);
        continue;
      }
      if (session) {
        it->cfg.session_id = session->id;
        it->cfg.game_version = session->attr(100, it->cfg.game_version);
        session->participants.insert(it->cfg.pid);
      }
      auto peer = std::make_unique<bots::Peer>(it->cfg);
      if (peer->start()) {
        d_->peers.push_back(std::move(peer));
        it->at = UINT64_MAX;  // keeps the tries count until this attempt ends
        ++it;
      } else {
        it = d_->retries.erase(it);
      }
    }
  }
  if (!d_->peers.empty()) {
    uint64_t now = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now().time_since_epoch()).count();
    for (auto it = d_->peers.begin(); it != d_->peers.end();) {
      if ((*it)->finished()) {
        if ((*it)->refused_busy()) {
          int left = 12;
          for (auto& r : d_->retries) if (r.cfg.pid == (*it)->config().pid) left = r.left;
          d_->retries.erase(std::remove_if(d_->retries.begin(), d_->retries.end(),
                                           [&](const Impl::Retry& r) { return r.cfg.pid == (*it)->config().pid; }),
                            d_->retries.end());
          if (left > 0) {
            auto c = (*it)->config();
            c.delay_ms = 0;
            d_->retries.push_back({c, now + 5000, left - 1});
            LOGI("[bot] %s: trying again in 5 s (%d tries left; bot leave stops it)", c.name.c_str(), left);
          }
        }
        else {
          uint32_t pid = (*it)->config().pid;
          if (auto s = d_->ctx.sessions->all.find({1, (*it)->config().session_id}); s != d_->ctx.sessions->all.end()) s->second.participants.erase(pid);
          if (!(*it)->was_in_match()) d_->give_back_skin((*it)->config().skin);
          d_->retries.erase(std::remove_if(d_->retries.begin(), d_->retries.end(),
                                           [&](const Impl::Retry& r) { return r.cfg.pid == pid; }),
                            d_->retries.end());
        }
        d_->bot_left[(*it)->config().pid] = now;
        LOGI("[bot] %s is out of the match", (*it)->config().name.c_str());
        it = d_->peers.erase(it);
      } else {
        ++it;
      }
    }
  }
  d_->matchmaking_step((uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now().time_since_epoch()).count());
}

void App::command(const std::string& line) {
  std::lock_guard<std::mutex> lk(d_->cmd_mu);
  d_->commands.push_back(line);
}

// The newest match (game session type 1) whose host is online, and the host game's peer address
// from the URLs it registered (address=...;port=...).
bool App::Impl::find_match_host(net::Endpoint& host, uint32_t& host_pid, GameSession** session) {
  GameSession* best = nullptr;
  // The bots stay together: the others go where the first one went.
  if (bot_match) {
    if (auto moved = ctx.sessions->migrated.find({1, bot_match}); moved != ctx.sessions->migrated.end()) bot_match = moved->second.second;
    auto it = ctx.sessions->all.find({1, bot_match});
    if (it != ctx.sessions->all.end() && it->second.host && ctx.is_online(it->second.host)) best = &it->second;
    else bot_match = 0;
  }
  if (!best) for (auto& kv : ctx.sessions->all) {
    GameSession& s = kv.second;
    if (s.type != 1 || !s.host || !ctx.is_online(s.host)) continue;
    if (!best || s.id > best->id) best = &s;
  }
  if (session) *session = best;
  if (bot_host_override.ip) {  // set by hand: also works without a match on this server
    host = bot_host_override;
    return true;
  }
  if (!best) return false;
  host_pid = best->host;
  std::vector<std::string> urls;
  if (auto it = ctx.sessions->urls.find(host_pid); it != ctx.sessions->urls.end()) urls = it->second;
  if (auto o = ctx.online.find(host_pid); urls.empty() && o != ctx.online.end()) urls = o->second->station_urls;
  for (auto& u : urls) {
    auto field = [&](const char* k) -> std::string {
      auto a = u.find(k);
      if (a == std::string::npos) return "";
      a += std::strlen(k);
      return u.substr(a, u.find(';', a) - a);
    };
    std::string addr = field("address="), port = field("port=");
    if (addr.empty() || port.empty() || u.find("type=3") != std::string::npos) continue;
    host.ip = net::parse_ipv4(addr);
    host.port = (uint16_t)std::atoi(port.c_str());
    if (host.ip && host.port) return true;
  }
  // No direct URL: the host's own address and the game's default peer port.
  host.ip = ctx.ip_of(host_pid);
  host.port = 3074;
  return host.ip != 0;
}

// A bot that never got into the match hands its character back, so the rotation doesn't skip it.
void App::Impl::give_back_skin(uint8_t skin) {
  auto it = std::find(skin_order.begin(), skin_order.end(), skin);
  if (!skin || it == skin_order.end()) return;
  size_t n = skin_order.size(), i = size_t(it - skin_order.begin());
  if ((next_skin + n - i) % n > 7) return;  // handed out long ago
  next_skin = i;
  std::ofstream f((std::filesystem::path(ctx.cfg.data_dir) / "bot-next-skin.txt").string());
  if (f) f << next_skin << "\n";
}

// The next character in skin_order that no bot has and that isn't in `locked`; 0 = none left. The
// place in the order is kept across bot leave/join and server restarts (to see every character).
uint8_t App::Impl::take_skin(const std::vector<uint8_t>& locked) {
  net::Endpoint host;
  uint32_t pid = 0;
  GameSession* s = nullptr;
  const uint32_t mode = bot_mode ? bot_mode : find_match_host(host, pid, &s) && s ? s->attr(117, 0) : 0;
  for (size_t k = 0; k < skin_order.size(); k++) {
    uint8_t c = skin_order[(next_skin + k) % skin_order.size()];
    bool used = std::find(locked.begin(), locked.end(), c) != locked.end();
    used |= mode == bots::kModeCorruption && c == 0x3f;  // the Count: only the corrupted wear it
    for (auto& p : peers) used |= p->config().skin == c;
    for (auto& r : retries) used |= r.cfg.skin == c;
    if (used) continue;
    next_skin = (next_skin + k + 1) % skin_order.size();
    std::ofstream f((std::filesystem::path(ctx.cfg.data_dir) / "bot-next-skin.txt").string());
    if (f) f << next_skin << "\n";
    return c;
  }
  return 0;
}

// One bot's own settings: bot options <name> [reset | easy|normal|hard|<dial> <0-100> ... | attack on|off | set <name>].
void App::Impl::bot_option(const std::vector<std::string>& args) {
  const Account* a = args.empty() ? nullptr : ctx.store.by_name(args[0]);
  if (!a || !a->bot) {
    LOGW("[bot] bot options <name> ...: %s", args.empty() ? "which bot?" : (args[0] + " is not a bot").c_str());
    return;
  }
  BotOptions o = bot_options[a->pid];
  std::string dials;
  auto word = [&](size_t i) {
    std::string w = i < args.size() ? args[i] : "";
    for (auto& c : w) c = (char)std::tolower((unsigned char)c);
    return w;
  };
  for (size_t i = 1; i < args.size(); i++) {
    std::string w = word(i);
    if (w == "reset") {
      o = {};
    } else if (w == "attack") {
      std::string v = word(++i);
      if (v != "on" && v != "off") {
        LOGW("[bot] attack on or off?");
        return;
      }
      o.attack = v == "on";
    } else if (w == "set") {  // the rest of the line: names have spaces
      std::string name;
      for (i++; i < args.size(); i++) name += (name.empty() ? "" : " ") + args[i];
      o.set = bots::find_loadout(name);
      if (!o.set && name != "random") {
        LOGW("[bot] no set called '%s': random, %s", name.c_str(), bots::loadout_names().c_str());
        return;
      }
    } else {
      dials += args[i] + " ";
    }
  }
  if (!dials.empty()) {
    bots::Skill skill = o.skill.value_or(bots::Peer::skill());
    std::string wrong;
    if (!bots::set_skill(dials, &skill, &wrong)) {
      LOGW("[bot] %s", wrong.c_str());
      return;
    }
    o.skill = skill;
  }
  bot_options[a->pid] = o;
  own_options(a->pid);
  save_rules();
  LOGI("[bot] %s: difficulty %s%s; attacks %s; set %s", a->name.c_str(), bots::skill_text(o.skill.value_or(bots::Peer::skill())).c_str(),
       o.skill ? "" : " (as all bots)", o.attack ? (*o.attack ? "on" : "off") : "as all bots",
       o.set ? o.set->name : "random, from its next match on");
}

// Gives a bot that is in the match its own settings.
void App::Impl::own_options(uint32_t pid) {
  const BotOptions& o = bot_options[pid];
  for (auto& p : peers) {
    if (p->config().pid != pid) continue;
    p->set_own(o.skill, o.attack);
    if (o.set) p->set_loadout(o.set);
  }
}

void App::Impl::matchmaking_step(uint64_t now) {
  if (now - match_look_at < 200) return;
  match_look_at = now;
  bool any = std::any_of(peers.begin(), peers.end(), [](auto& p) { return !p->leaving(); }) || !retries.empty();
  if (!any) bot_match = 0;
  Matchmaker& mm = ctx.sessions->matchmaker;
  if (auto moved = ctx.sessions->migrated.find({1, bot_match}); bot_match && moved != ctx.sessions->migrated.end()) bot_match = moved->second.second;
  std::vector<PublicMatch> open;
  for (auto& [key, s] : ctx.sessions->all) {
    // 3 = public slots; 7 and 110 = 1 in a private match.
    if (s.type != 1 || !s.host || !ctx.is_online(s.host) || !s.attr(3, 0) || s.attr(7, 0) || s.attr(110, 0)) continue;
    PublicMatch m;
    m.id = s.id, m.host = s.host;
    m.slots = std::min(8, int(s.attr(3, 8)));
    if (int most = most_players(s.attr(117, 0))) m.slots = std::min(m.slots, most);
    for (uint32_t p : s.participants)
      if (const Account* a = ctx.store.by_pid(p); !a || !a->bot) m.humans.insert(p);
    m.humans.insert(s.host);
    if (s.id == bot_match) {
      m.bots = bots_in_match();
      for (auto& p : peers) m.round = std::max(m.round, p->matches());
    }
    open.push_back(m);
  }
  if (mm.settings.on)
    for (auto& p : peers)
      if (p->stuck_for_good() && !p->leaving()) {
        LOGI("[matchmaking] %s is stuck again and again: it leaves, another one comes", p->config().name.c_str());
        p->leave();
        return;
      }
  auto order = mm.step(now, open, any ? (bot_match ? bot_match : 0xffffffffu) : 0);
  if (order.what == Matchmaker::Do::Join) {
    if (peers.size() + std::count_if(retries.begin(), retries.end(), [](auto& r) { return r.at != UINT64_MAX; }) >= 7) return;
    if (!any) LOGI("[matchmaking] session %u: nobody has come for pid %u, so bots do", order.match, ctx.sessions->all[{1, order.match}].host);
    bot_match = order.match;
    bot_join({});
  } else if (order.what == Matchmaker::Do::Leave) {
    let_bot_go("moves on");
  } else if (order.what == Matchmaker::Do::MakeRoom) {
    let_bot_go("makes room for a player");
  }
}

// One on its way in if there is one, else from the team with the fewest real players, then from the larger team; rather
// not a team's leader, whose character the others wear, nor who carries an artifact.
void App::Impl::let_bot_go(const char* why) {
  for (size_t i = retries.size(); i-- > 0;)
    if (retries[i].at != UINT64_MAX) {
      LOGI("[matchmaking] %s, not in yet, %s", retries[i].cfg.name.c_str(), why);
      if (auto s = ctx.sessions->all.find({1, bot_match}); s != ctx.sessions->all.end()) s->second.participants.erase(retries[i].cfg.pid);
      give_back_skin(retries[i].cfg.skin);
      retries.erase(retries.begin() + i);
      return;
    }
  bots::Peer* best = nullptr;
  std::array<int, 4> best_cost{};
  for (auto& p : peers) {
    if (p->leaving()) continue;
    std::array<int, 4> cost{p->humans_in_team(), -int(p->team_size()), p->leads_team(), p->holds_something()};
    if (!best || cost < best_cost) best = p.get(), best_cost = cost;
  }
  if (!best) return;
  LOGI("[matchmaking] %s %s", best->config().name.c_str(), why);
  best->leave();
}

void App::Impl::bot_join(std::vector<std::string> args) {
  net::Endpoint host;
  uint32_t host_pid = 0;
  GameSession* session = nullptr;
  if (!find_match_host(host, host_pid, &session)) {
    LOGW("[bot] no match is running: host a match first (private Wanted), then type bot join");
    return;
  }
  if (session) bot_match = session->id;
  if (session) bots::nav_set_match_map(session->attr(101));  // the match's map (101 = map id)

  int count = 1;
  std::vector<std::string> names;
  for (auto& a : args) {
    if (!a.empty() && std::isdigit((unsigned char)a[0])) count = (std::max)(1, (std::min)(7, std::atoi(a.c_str())));
    else names.push_back(a);
  }
  if (!names.empty()) count = (int)names.size();
  if (int most = session ? most_players(session->attr(117, 0)) : 0) {  // bots count as players
    int room = std::max(0, most - (int)session->participants.size());
    if (count > room) LOGI("[bot] the rules allow %d players: %d more can join", most, room);
    count = std::min(count, room);
  }
  // Bot accounts not already in the match.
  std::vector<Account*> free;
  for (uint32_t pid : ctx.store.bot_pids()) {
    bool busy = false;
    for (auto& p : peers) busy |= p->config().pid == pid;
    Account* a = ctx.store.by_pid(pid);
    if (!busy && a) free.push_back(a);
  }
  // With more names in the roster than places, somebody else comes and not the one who has just left.
  std::stable_sort(free.begin(), free.end(), [&](const Account* a, const Account* b) {
    auto left = [&](const Account* x) { auto it = bot_left.find(x->pid); return it == bot_left.end() ? uint64_t(0) : it->second; };
    return left(a) < left(b);
  });
  for (int i = 0; i < count; i++) {
    Account* a = nullptr;
    if (i < (int)names.size()) {
      a = ctx.store.by_name(names[i]);
      if (!a || !a->bot) {
        LOGW("[bot] %s is not a bot account (see the bot roster, data/bots.txt)", names[i].c_str());
        continue;
      }
      bool busy = false;
      for (auto& p : peers) busy |= p->config().pid == a->pid;
      if (busy) {
        LOGW("[bot] %s is already in the match", a->name.c_str());
        continue;
      }
    } else {
      if (free.empty()) {
        LOGW("[bot] no free bot accounts left");
        break;
      }
      a = free.front();
    }
    free.erase(std::remove(free.begin(), free.end(), a), free.end());
    if (peers.size() >= 7) {
      LOGW("[bot] 7 bots are already in the match");
      break;
    }
    bots::PeerConfig pc;
    pc.pid = a->pid;
    pc.name = a->name;
    pc.host = host;
    pc.xp = profiles.xp_of(*a);
    pc.level = (uint8_t)profiles.level_of(*a);
    {
      int sum = 0, players = 0;
      if (session)
        for (uint32_t pid : session->participants)
          if (const Account* p = ctx.store.by_pid(pid); p && !p->bot) sum += profiles.level_of(*p), players++;
      int level = bots::playing_level(pc.level, players ? sum / players : 0);
      std::vector<const bots::Loadout*> taken;
      for (auto& p : peers) taken.push_back(p->config().loadout);
      pc.loadout = bot_set ? bot_set : bots::pick_loadout(level, std::random_device{}(), taken,
                                                       bots::mode_kind(session ? session->attr(117, 0) : 0));
      if (auto o = bot_options.find(a->pid); o != bot_options.end() && o->second.set) pc.loadout = o->second.set;
      pc.craft = bots::craft_level(level);
      LOGI("[bot] %s, level %d, plays with the %s set%s", a->name.c_str(), pc.level, pc.loadout->name,
           pc.craft ? ", crafted" : "");
    }
    const Account* look = ctx.store.look_of(a);
    if (auto b = look->stats.find(Store::kLookBoard); b != look->stats.end())
      for (int s = 0; s < 5; s++)
        if (auto v = b->second.find((uint8_t)(s + 1)); v != b->second.end()) pc.look[s] = (uint32_t)v->second.value;
    if (session) {
      pc.session_id = session->id;
      pc.game_version = session->attr(100, pc.game_version);
    }
    pc.local_ip = net::local_ip_towards(host.ip);
    if (!pc.local_ip || (host.ip >> 24) == 127) pc.local_ip = host.ip;
    // A character no bot in the match has yet. The bot swaps it just before its pick if a real player
    // has it: only then does it know which ones are locked.
    if (bot_skins) {
      pc.skin = take_skin({});
      pc.other_skin = [this](const std::vector<uint8_t>& locked) { return take_skin(locked); };
    }
    if (pc.skin && !bots::character_weapon(pc.skin))
      LOGI("[bot] character %02x: weapon id not known yet, it will carry the Count's", pc.skin);
    if (pc.skin) LOGI("[bot] %s gets character %02x %s (%zu of %zu)", a->name.c_str(), pc.skin, bots::character_name(pc.skin),
                      (next_skin + skin_order.size() - 1) % skin_order.size() + 1, skin_order.size());
    pc.mode_forced = [this] { return bot_mode != 0; };
    pc.mode = [this, host]() mutable {
      uint32_t pid = 0;
      GameSession* s = nullptr;
      return bot_mode ? bot_mode : find_match_host(host, pid, &s) && s ? s->attr(117, 0) : 0;
    };
    pc.delay_ms = (uint32_t)(i * 2500);
    pc.pose = bot_pose;
    pc.slot = int(peers.size());
    if (auto o = bot_options.find(a->pid); o != bot_options.end()) {
      pc.skill = o->second.skill;
      pc.attack = o->second.attack;
    }
    if (bot_logs) pc.log_path = "bot-" + a->name + ".peerlog.txt";
    auto peer = std::make_unique<bots::Peer>(pc);
    if (!peer->start()) {
      LOGE("[bot] could not open a socket for %s", a->name.c_str());
      continue;
    }
    if (session) session->participants.insert(a->pid);
    peers.push_back(std::move(peer));
  }
}

// Also those on their way in; not those leaving.
int App::Impl::bots_in_match() const {
  int n = 0;
  for (auto& p : peers) n += !p->leaving();
  for (auto& r : retries) n += r.at != UINT64_MAX;
  return n;
}

static std::vector<std::pair<std::string, int>> fill_rules(const MatchmakingSettings& mm) {
  return {{"fill", mm.on}, {"fill.wait", mm.wait_s}, {"fill.failed", mm.failed}, {"fill.free", mm.free_spots}, {"fill.come_go", mm.come_go}};
}

static int times100(const RewardRule& r) { return int(r.times * 100 + 0.5); }

bool App::Impl::change_rules(const std::function<void(GameRules&)>& change) {
  GameRules r = rules;
  change(r);
  std::string wrong;
  if (!r.changed().empty() || !ctx.gamesettings.empty()) {
    bool own = true;  // nothing in the bundle changes
    for (auto& c : r.changed()) own = own && r.find(c.first)->places.empty();
    std::vector<uint8_t> gs;
    if (!ctx.gamesettings.empty()) gs = r.bundle(&wrong);
    if (!ctx.gamesettings.empty() && gs.empty() && !own) {
      LOGW("[rules] not changed: %s", wrong.c_str());
      return false;
    }
    std::string name = own ? ctx.cfg.gamesettings_name : rules_name(ctx.cfg.gamesettings_name, gs);
    if (!gs.empty() && name != ctx.gamesettings_name) {
      if (ctx.gamesettings_before.size() >= 8) ctx.gamesettings_before.clear();
      ctx.gamesettings_before[ctx.gamesettings_name] = std::move(ctx.gamesettings);
      ctx.gamesettings_before.erase(name);
      ctx.gamesettings = std::move(gs);
      ctx.gamesettings_name = name;
      LOGI("[rules] game settings are now %s (%zu bytes)", name.c_str(), ctx.gamesettings.size());
    }
  }
  rules = std::move(r);
  follow_rules();
  return true;
}

void App::Impl::follow_rules() {
  ctx.xp_bonus.times = rules.value("xp") / 100.0;
  ctx.credits_bonus.times = rules.value("credits") / 100.0;
  MatchmakingSettings& mm = ctx.sessions->matchmaker.settings;
  mm.on = rules.value("fill") > 0, mm.come_go = rules.value("fill.come_go") > 0;
  mm.wait_s = rules.value("fill.wait"), mm.failed = rules.value("fill.failed"), mm.free_spots = rules.value("fill.free");
  profiles.load_levels();
  // The bots' abilities: what the rule for the duration and the one for the strength are called, "2" and "3" after them for
  // the crafting levels where the game has them.
  static const struct {
    uint32_t id;
    const char *name, *seconds, *strength;
  } kBots[] = {{bots::kAbilityKnives, "knives", "duration", "slow"},      {bots::kAbilitySmoke, "smokebomb", "duration", "radius"},
               {bots::kAbilityFirecrackers, "firecrackers", "stun", "full"}, {bots::kAbilityDisguise, "disguise", "duration", ""},
               {bots::kAbilityTripwire, "tripwire", "duration", "radius"},   {bots::kAbilityClosure, "closure", "duration", "range"},
               {bots::kAbilityMorph, "morph", "", "radius"},                 {bots::kAbilityTeleport, "teleport", "casting", "far"},
               {bots::kAbilityDecoy, "decoy", "duration", ""},               {bots::kAbilityBodyguard, "bodyguard", "duration", "guards"},
               {bots::kAbilityCharge, "charge", "duration", "range"},
               {bots::kAbilityPoison, "poison", "delay", "range"},
               {bots::kAbilityMute, "mute", "duration", "radius"},           {bots::kAbilityGun, "hiddengun", "focus", ""}};
  for (auto& a : kBots)
    for (int craft = 0; craft < 3; craft++) {
      auto value = [&](const std::string& what) {  // -1 = as the game has it
        const GameRules::Rule* r = nullptr;
        if (!what.empty() && craft) r = rules.find("ability." + std::string(a.name) + "." + what + std::to_string(craft + 1));
        if (!what.empty() && !r) r = rules.find("ability." + std::string(a.name) + "." + what);
        std::string text;
        if (!r || rules.value(*r) == r->standard) return -1.0f;
        r->text(rules.value(*r), text);
        return (float)std::atof(text.c_str());
      };
      bots::ability_rule(a.id, craft, value("cooldown"), value(a.seconds), value(a.strength));
    }
  update_rule_values();
}

int App::Impl::most_players(uint32_t mode) const {
  int most = rules.value("most");
  for (auto& m : rule_modes())
    if (m.id == (int)mode)
      if (auto r = rules.find("mode." + m.key + ".most"); r && rules.value(*r) != r->standard) most = rules.value(*r);
  return std::max(0, most);
}

void App::Impl::update_rule_values() {
  rule_values = rules.text();
  char mark[16];
  std::snprintf(mark, sizeof mark, "%zx", std::hash<std::string>()(rule_values) & 0xffffffff);
  rules_mark = mark;
}

void App::Impl::load_rules() {
  std::string wrong;
  if (!rules.load(ctx.gamesettings, &wrong) && !ctx.gamesettings.empty()) LOGW("[rules] the game's rules can't be changed: %s", wrong.c_str());
  const MatchmakingSettings& mm = ctx.sessions->matchmaker.settings;
  for (auto& [key, v] : fill_rules(mm)) rules.own_standard(key, v);
  loading_rules = true;
  std::ifstream f(rules_file());
  std::vector<std::pair<const GameRules::Rule*, int>> found;
  for (std::string line; std::getline(f, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::istringstream in(line);
    std::string name, text;
    in >> name >> text;
    int v = 0;
    const GameRules::Rule* r = rules.find(name);
    if (name == "bot") {
      for (const char* kind : {"difficulty", "attack", "near", "set", "options"})
        if (text == kind) run_command(line);
    } else if (r && GameRules::read(*r, text, v) && rules.allows(*r, v)) {
      found.push_back({r, v});
    } else if (!name.empty()) {
      LOGW("[rules] %s: \"%s\" is no rule here, left out", rules_file().c_str(), line.c_str());
    }
  }
  loading_rules = false;
  change_rules([&](GameRules& r) {
    r.set("xp", times100(ctx.xp_bonus)), r.set("credits", times100(ctx.credits_bonus));
    for (auto& [rule, v] : found) r.set(rule->key, v);
  });
}

void App::Impl::save_rules() {
  if (loading_rules) return;
  std::ofstream f(rules_file());
  std::string text, wrong;
  RewardRule xp, credits;
  set_reward(ctx.cfg.xp_bonus, &xp, &wrong);
  set_reward(ctx.cfg.credits_bonus, &credits, &wrong);
  for (auto& r : rules.all()) {
    int v = rules.value(r);
    bool ini = r.key == "xp" || r.key == "credits";
    if (ini ? v == times100(r.key == "xp" ? xp : credits) : !rules.changed().count(r.key)) continue;
    r.text(ini ? v : rules.changed().at(r.key), text);
    f << r.key << " " << text << "\n";
  }
  const bots::Skill& skill = bots::Peer::skill();
  if (bots::skill_text(skill) != bots::skill_text(ini_bots.skill)) f << "bot difficulty " << bots::skill_text(skill) << "\n";
  if (bots::Peer::attack() != ini_bots.attack) f << "bot attack " << (bots::Peer::attack() ? "on" : "off") << "\n";
  if (bots::Peer::near_host() != ini_bots.near_m) {
    if (bots::Peer::near_host() > 0) f << "bot near " << bots::Peer::near_host() << "\n";
    else f << "bot near off\n";
  }
  if (bot_set) f << "bot set " << bot_set->name << "\n";
  for (auto& [pid, o] : bot_options) {
    const Account* a = ctx.store.by_pid(pid);
    if (!a || (!o.skill && !o.attack && !o.set)) continue;
    f << "bot options " << a->name;
    if (o.skill) f << " " << bots::skill_text(*o.skill);
    if (o.attack) f << " attack " << (*o.attack ? "on" : "off");
    if (o.set) f << " set " << o.set->name;
    f << "\n";
  }
  f.flush();
  if (!f) LOGW("[rules] could not write %s: the settings last until the server closes", rules_file().c_str());
}

static const char* const kLevels[] = {"easy", "normal", "hard"};

// "match_<name> <n>" for each setting of the match, then "bot_options <name> <own> <difficulty> <attack> <set> <dials>"
// for each bot in it (own = 1 when it has settings of its own; the dials in the order of page_dials).
std::string App::Impl::match_text() const {
  bool match = false;
  for (auto& kv : ctx.sessions->all) match |= kv.second.type == 1 && kv.second.host && ctx.is_online(kv.second.host);
  auto line = [](const std::string& name, int v) { return "match_" + name + " " + std::to_string(v) + "\n"; };
  const bots::Skill& skill = bots::Peer::skill();
  std::string text = line("bots", match ? bots_in_match() : -1) + line("difficulty", bots::skill_level(skill)) +
                     line("attack", bots::Peer::attack()) + line("near", int(bots::Peer::near_host() + 0.5f)) +
                     line("set", bots::loadout_number(bot_set));
  for (auto& d : bots::page_dials()) text += line(d.name, skill.*d.value);
  for (auto& p : peers) {
    if (p->leaving()) continue;
    auto o = bot_options.find(p->config().pid);
    bool own = o != bot_options.end() && (o->second.skill || o->second.attack);
    bots::Skill s = p->skill_now();
    text += "bot_options " + p->config().name + " " + std::to_string(own) + " " + std::to_string(bots::skill_level(s)) + " " +
            std::to_string(p->attacks_now()) + " " + std::to_string(bots::loadout_number(p->loadout()));
    for (auto& d : bots::page_dials()) text += " " + std::to_string(s.*d.value);
    text += "\n";
  }
  return text;
}

// Changes only what the query names. rule.<id>=<number|std> is one of the game's rules by its rule_id, in the whole
// numbers of GameRules, reset=1 puts all of them back. With bot=<name> it is about that one bot: its own=0 (as all bots again), its
// difficulty, attack, set and dials, or remove=1. add=1 lets one more bot in.
std::string App::Impl::match_change(const std::string& query, uint32_t ip, bool may_edit, int& code) {
  const Account* who = profiles.asker(query, ip);
  code = 403;
  if (!who) return "error you are not signed in to this server under that name\n";
  if (!may_edit || !edit_allowed(ctx.cfg.match_edit, ip))
    return "error this server does not let you change the match settings (match_edit in acr-server.ini)\n";
  auto q = parse_query(query);
  std::map<std::string, int> want;
  code = 400;
  const int sets = bots::loadout_count();
  std::vector<std::pair<const char*, int>> fields = {{"difficulty", 2}, {"attack", 1}, {"set", sets}};
  for (auto& d : bots::page_dials()) fields.push_back({d.name, 100});
  const Account* bot = nullptr;
  if (auto b = q.find("bot"); b != q.end()) {
    bot = ctx.store.by_name(b->second);
    if (!bot || !bot->bot) return "error no such bot\n";
    fields.insert(fields.end(), {{"own", 0}, {"bring", 1}, {"remove", 1}});
  } else {
    fields.insert(fields.end(), {{"bots", 7}, {"add", 1}, {"near", 500}, {"bring", 1}, {"reset", 1}});
  }
  for (auto& [name, most] : fields) {
    auto it = q.find(name);
    if (it == q.end()) continue;
    const std::string& v = it->second;
    if (v.empty() || v.size() > 6 || !std::all_of(v.begin(), v.end(), [](unsigned char c) { return std::isdigit(c); }) || std::atoi(v.c_str()) > most)
      return std::string("error ") + name + " must be 0 to " + std::to_string(most) + "\n";
    want[name] = std::atoi(v.c_str());
  }
  std::vector<std::pair<std::string, int>> rule_changes;  // -1 = back to what it is without this rule
  for (auto& [name, v] : q) {
    if (bot || name.compare(0, 5, "rule.") != 0) continue;
    const GameRules::Rule* r = rules.find((uint32_t)std::strtoul(name.c_str() + 5, nullptr, 10));
    if (!r) return "error this server has no such rule\n";
    int n = -1;
    if (v != "std") {
      if (v.empty() || v.size() > 9 || !std::all_of(v.begin(), v.end(), [](unsigned char c) { return std::isdigit(c); }) || !rules.allows(*r, n = std::atoi(v.c_str()))) {
        std::string low, high;
        r->text(r->min, low), r->text(r->max, high);
        return "error " + r->key + " must be " + low + " to " + high + "\n";
      }
    }
    rule_changes.push_back({r->key, n});
  }
  const bool reset = want.count("reset") && want["reset"];
  code = 200;
  auto has = [&](const char* name) { return want.count(name) != 0; };
  std::string dials;  // as `bot difficulty` and `bot options` take them
  if (has("difficulty")) dials += std::string(" ") + kLevels[want["difficulty"]];
  for (auto& d : bots::page_dials())
    if (has(d.name)) dials += std::string(" ") + d.name + " " + std::to_string(want[d.name]);
  if (!want.empty() || !rule_changes.empty())
    LOGI("[bot] %s from %s's game:", bot ? ("settings for " + bot->name).c_str() : "match settings", who->name.c_str());
  if (bot) {
    std::string change;
    if (has("own")) change += " reset" + std::string(bot_options[bot->pid].set ? std::string(" set ") + bot_options[bot->pid].set->name : "");
    change += dials;
    if (has("attack")) change += want["attack"] ? " attack on" : " attack off";
    if (!change.empty()) run_command("bot options " + bot->name + change);
    if (const bots::Loadout* set = has("set") ? bots::loadout_at(want["set"]) : nullptr) run_command("bot options " + bot->name + " set " + set->name);
    if (want["bring"]) run_command("bot bring " + bot->name);
    if (want["remove"]) {
      for (size_t i = retries.size(); i-- > 0;)
        if (retries[i].cfg.pid == bot->pid) give_back_skin(retries[i].cfg.skin), retries.erase(retries.begin() + i);
      for (auto& p : peers)
        if (p->config().pid == bot->pid && !p->leaving()) p->leave();
    }
    return match_text();
  }
  // Settings first: bots that join now start with them.
  if (!dials.empty()) run_command("bot difficulty" + dials);
  if (has("attack")) run_command(want["attack"] ? "bot attack on" : "bot attack off");
  if (has("near")) run_command("bot near " + (want["near"] ? std::to_string(want["near"]) : std::string("off")));
  if (has("set")) {
    const bots::Loadout* set = bots::loadout_at(want["set"]);
    run_command(std::string("bot set ") + (set ? set->name : "random"));
  }
  if (reset || !rule_changes.empty()) {
    bool done = change_rules([&](GameRules& r) {
      if (reset) r.clear();
      // Those for everything first: one for a single mode or ability then counts on top of them.
      for (auto& rule : rules.all())
        for (auto& [key, v] : rule_changes) {
          if (key != rule.key) continue;
          if (v < 0) r.clear(rule);
          else r.set(rule, v);
        }
    });
    if (done) save_rules();
  }
  if (want["add"]) run_command("bot join 1");
  if (has("bots")) {
    int more = want["bots"] - bots_in_match();
    if (more > 0) run_command("bot join " + std::to_string(more));
    // The last ones in go first, and those still waiting to get in before them.
    for (size_t i = retries.size(); i-- > 0 && more < 0;)
      if (retries[i].at != UINT64_MAX) give_back_skin(retries[i].cfg.skin), retries.erase(retries.begin() + i), more++;
    for (size_t i = peers.size(); i-- > 0 && more < 0;)
      if (!peers[i]->leaving()) peers[i]->leave(), more++;
  }
  if (want["bring"]) run_command("bot bring all");
  return match_text() + mark_text();
}

std::string App::Impl::teleport_text(const std::string& query, uint32_t ip) {
  const Account* who = profiles.asker(query, ip);
  auto it = who ? teleports.find(who->pid) : teleports.end();
  if (it == teleports.end()) return "";
  if (std::chrono::steady_clock::now() > it->second.until) {
    teleports.erase(it);
    return "";
  }
  char line[96];
  const Teleport& t = it->second;
  std::snprintf(line, sizeof line, "teleport %u %.2f %.2f %.2f\n", t.number, double(t.to[0]), double(t.to[1]), double(t.to[2]));
  return line;
}

// tp <player|me> <x> <y> [z] | <lantern|leap|lift|...> <n> [roof] | <bot or host>, or tp spots [kind].
void App::Impl::teleport(const std::vector<std::string>& args) {
  static const char* usage = "tp <player|me> <x> <y> [height], tp <player|me> <lantern|leap|rope|pole|lift> <number> [roof], tp spots [kind], "
                             "tp tests, tp <player|me> next|again|test <number> [ground]";
  if (peers.empty()) bots::nav_select_named();  // bots see for themselves which map it is
  bots::NavMap& map = bots::nav_map();
  auto lower = [](std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
  };
  if (args.empty()) {
    LOGI("[tp] %s", usage);
    return;
  }
  if (lower(args[0]) == "spots") {
    if (map.spots().empty()) LOGW("[tp] no spots known: %s", map.loaded() ? "this map's file was read by an older server" : "start a match with a bot first");
    for (auto& [kind, all] : map.spots()) {
      if (args.size() > 1 && lower(args[1]) != kind) continue;
      std::string text;
      for (size_t i = 0; i < all.size(); i++) {
        char one[64];
        std::snprintf(one, sizeof one, "%s%zu: %.0f, %.0f, %.0f", i ? "  " : "", i + 1, double(all[i].x), double(all[i].y), double(all[i].z));
        text += one;
      }
      LOGI("[tp] %s  %s", kind.c_str(), text.c_str());
    }
    return;
  }
  if (lower(args[0]) == "tests") {
    auto tests = bots::test_spots(map);
    if (tests.empty()) LOGW("[tp] no test spots: %s", map.loaded() ? "this map has none" : "start a match with a bot first");
    for (size_t i = 0; i < tests.size(); i++)
      LOGI("[tp] test %zu, %s at %.0f, %.0f, %.0f: %s", i + 1, tests[i].move.c_str(), double(tests[i].at[0]), double(tests[i].at[1]),
           double(tests[i].at[2]), tests[i].todo.c_str());
    return;
  }
  const Account* who = nullptr;
  if (lower(args[0]) == "me") {
    const GameSession* match = nullptr;
    for (auto& kv : ctx.sessions->all)
      if (kv.second.type == 1 && kv.second.host && ctx.is_online(kv.second.host) && (!match || kv.second.id > match->id)) match = &kv.second;
    if (match) who = ctx.store.by_pid(match->host);
  } else {
    who = ctx.store.by_name(args[0]);
  }
  if (!who || who->bot || !ctx.is_online(who->pid)) {
    LOGW("[tp] %s", lower(args[0]) == "me" ? "nobody hosts a match here" : (args[0] + " is not a player who is online here").c_str());
    return;
  }
  Teleport t{0, {0, 0, 0}, {}};
  auto number = [](const std::string& s, float* out) {
    char* end = nullptr;
    *out = std::strtof(s.c_str(), &end);
    return !s.empty() && !*end && std::isfinite(*out) && std::fabs(*out) < 5000;
  };
  float n = 0;
  bool ok = false;
  const std::string what = args.size() > 1 ? lower(args[1]) : "";
  if (what == "next" || what == "again" || what == "test") {
    auto tests = bots::test_spots(map);
    size_t at = what == "next" ? test_spot + 1 : test_spot;
    if (what == "test") at = args.size() > 2 && number(args[2], &n) && n >= 1 ? size_t(n) : 0;
    if (what == "next" && at > tests.size() && !tests.empty()) {
      LOGI("[tp] that was the last test spot of this map. From the start: tp me test 1");
      return;
    }
    if (at < 1 || at > tests.size()) {
      LOGW("[tp] no such test spot (tp tests lists them)");
      return;
    }
    test_spot = at;
    const bots::TestSpot& s = tests[at - 1];
    bool up = s.has_roof && lower(args.back()) != "ground";
    std::copy(up ? s.roof : s.ground, (up ? s.roof : s.ground) + 3, t.to);
    t.to[2] += 0.1f;
    ok = true;
    // Bots only hear about moves close to them.
    for (auto& p : peers) p->bring(s.ground);
    LOGI("[tp] test %zu of %zu, %s at %.0f, %.0f, %.0f: %s", at, tests.size(), s.move.c_str(), double(s.at[0]), double(s.at[1]), double(s.at[2]),
         s.todo.c_str());
  }
  if (ok) {
  } else if (args.size() >= 3 && number(args[1], &t.to[0]) && number(args[2], &t.to[1])) {
    if (args.size() > 3) {
      ok = number(args[3], &t.to[2]);
    } else if (map.nearest_main(t.to[0], t.to[1], 0, t.to)) {
      ok = true;
      t.to[2] += 0.1f;
    } else {
      LOGW("[tp] this map's ground isn't known: give the height too");
      return;
    }
  } else if (args.size() >= 3 && number(args[2], &n)) {
    auto kind = map.spots().find(lower(args[1]));
    if (kind == map.spots().end() || n < 1 || n > float(kind->second.size())) {
      LOGW("[tp] this map has no %s %s (tp spots lists them)", args[1].c_str(), args[2].c_str());
      return;
    }
    const auto& s = kind->second[size_t(n) - 1];
    if (args.size() > 3 && lower(args[3]) == "roof") {
      const float at[3] = {s.x, s.y, s.z};
      if (!bots::roof_near(map, at, t.to)) {
        LOGW("[tp] no roof known next to it: going to the street below");
        ok = map.nearest_main(s.x, s.y, s.z, t.to);
      } else {
        ok = true;
      }
    } else {
      ok = map.nearest_main(s.x, s.y, s.z, t.to);
    }
    t.to[2] += 0.1f;
  }
  if (!ok) {
    LOGW("[tp] %s", usage);
    return;
  }
  // Goes up over a restart too: the game does each number once.
  uint32_t clock = (uint32_t)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  teleport_number = std::max(teleport_number + 1, clock);
  t.number = teleport_number;
  t.until = std::chrono::steady_clock::now() + std::chrono::seconds(12);
  teleports[who->pid] = t;
  LOGI("[tp] %s goes to %.1f, %.1f, %.1f within a few seconds", who->name.c_str(), double(t.to[0]), double(t.to[1]), double(t.to[2]));
}

std::string App::Impl::maps_here(const std::string& query, uint32_t ip, bool console, int& code) {
  code = 403;
  if (!profiles.asker(query, ip)) return "error you are not signed in to this server under that name\n";
  // Another PC's folder means nothing here, and nobody else should make the server read files.
  if (!console || ((ip >> 24) != 127 && net::local_ip_towards(ip) != ip)) return "error the server is not on this PC\n";
  std::string folder = parse_query(query)["folder"];
  std::error_code ec;
  code = 400;
  if (!std::filesystem::is_directory(folder, ec)) return "error no such folder\n";
  code = 200;
  if (!ctx.cfg.bot_navmesh.empty()) return "ok the server has its own maps\n";
  if (import_busy) return "ok reading\n";
  if (!bots::forge_missing(folder, (std::filesystem::path(ctx.cfg.data_dir) / "nav").string())) return "ok nothing missing\n";
  import_maps(folder, true);
  return "ok reading\n";
}

void App::Impl::import_maps(const std::string& path, bool missing) {
  if (import_busy.exchange(true)) {
    LOGW("[bot] still reading maps from the last import");
    return;
  }
  if (import_thread.joinable()) import_thread.join();
  std::string dir = (std::filesystem::path(ctx.cfg.data_dir) / "nav").string();
  LOGI("[bot] reading maps from %s; the server keeps running meanwhile", path.c_str());
  import_thread = std::thread([this, path, dir, missing] {
    int n = bots::forge_import(path, dir, [this](const std::string& file) {
      std::lock_guard<std::mutex> lk(cmd_mu);
      imported.push_back(file);
      return !import_stop;
    }, missing);
    LOGI("[bot] import finished: %d maps read into %s", n, dir.c_str());
    import_busy = false;
  });
}

void App::Impl::run_command(const std::string& line) {
  std::istringstream in(line);
  std::vector<std::string> w;
  for (std::string t; in >> t;) w.push_back(t);
  if (w.empty()) return;
  for (auto& c : w[0]) c = (char)std::tolower((unsigned char)c);
  if (w[0] == "help" || w[0] == "?") {
    LOGI("commands: bot join [n | name ...]  bot leave [name | all]  bots  bot host ip:port | auto  "
         "bot log on|off  bot skin on|off|<hex id..>  bot pose walk|stand|mirror|idle  bot nav [file|folder]  bot nav import <the game's multi folder>  "
         "bot come [name|all]  bot bring [name|all]  bot near <metres>|off  bot attack on|off  bot focus on|off  bot climb learned|on|off");
    LOGI("          bot difficulty [easy|normal|hard] [breakers|climbs|hide|check|notice|abilities|reaction <0-100>] ...");
    LOGI("          bot set random|<name>: the ability set of all bots without one of their own (%s)", bots::loadout_names().c_str());
    LOGI("          bot options <name> [easy|normal|hard|<dial> <0-100>] [attack on|off] [set <name>|random] | reset: one bot's own settings");
    LOGI("          bot matchmaking on|off [wait=<seconds>] [failed=<searches>] [free=<places>] [come_go=on|off]: bots that fill public matches");
    LOGI("          bonus xp|credits <multiplier> [min <n>] [max <n>]: what a match gives (ini: xp_bonus, credits_bonus; min and max until the server closes)");
    LOGI("          rules | rules <part of a name> | rule <name> <number>|standard ... | rule reset: the game's own rules (rules cooldown, rules mode.wanted, ...)");
    LOGI("          tp <player|me> <x> <y> [height] | tp <player|me> <lantern|leap|...> <number> [roof] | tp spots: puts a player somewhere in the match");
    LOGI("          tp tests | tp me next | tp me again | tp me test <number> [ground]: the spots for moves that bots still have to see");
    LOGI("          profile [player [level|prestige|xp|credits <n>]]");
    return;
  }
  if (w[0] == "bots" || (w[0] == "bot" && w.size() == 1)) {
    if (peers.empty()) LOGI("[bot] no bots in a match. Host a match, then type: bot join");
    for (auto& p : peers) LOGI("[bot] %s", p->status().c_str());
    return;
  }
  if (w[0] == "bonus") {
    std::string kind = w.size() > 1 ? w[1] : "", text, wrong;
    for (auto& c : kind) c = (char)std::tolower((unsigned char)c);
    if (kind == "xp" || kind == "credits") {
      for (size_t i = 2; i < w.size(); i++) text += w[i] + " ";
      if (!set_reward(text, kind == "xp" ? &ctx.xp_bonus : &ctx.credits_bonus, &wrong)) {
        LOGW("[bonus] %s", wrong.c_str());
        return;
      }
      change_rules([&](GameRules& r) { r.set(kind, std::min(10000, times100(kind == "xp" ? ctx.xp_bonus : ctx.credits_bonus))); });
      save_rules();
    }
    LOGI("[bonus] a match gives XP %s; credits %s", ctx.xp_bonus.text().c_str(), ctx.credits_bonus.text().c_str());
    return;
  }
  if (w[0] == "rule" || w[0] == "rules") {
    auto show = [&](const GameRules::Rule& r) {
      std::string now, standard, low, high;
      r.text(rules.value(r), now), r.text(r.standard, standard), r.text(r.min, low), r.text(r.max, high);
      static const std::map<std::string, const char*> units = {{"%", " percent"}, {"s", " s"}, {"m", " m"}, {"t", " s"}, {"M", " minutes"}, {"on", " (0 off, 1 on)"}};
      auto u = units.find(r.unit);
      LOGI("[rules] %s %s%s: %s to %s, standard %s", r.key.c_str(), now.c_str(), u == units.end() ? "" : u->second, low.c_str(), high.c_str(),
           r.unit == "o" ? "0 (each mode's own)" : standard.c_str());
    };
    for (size_t i = 1; i < w.size(); i++)
      for (auto& c : w[i]) c = (char)std::tolower((unsigned char)c);
    if (w.size() == 2 && w[1] != "reset") {
      int n = 0;
      for (auto& r : rules.all())
        if (r.key.find(w[1]) != std::string::npos && ++n <= 60) show(r);
      if (n > 60) LOGI("[rules] ... and %d more: give more of the name", n - 60);
      if (!n) LOGW("[rules] no rule has '%s' in its name", w[1].c_str());
      return;
    }
    bool ok = true;
    if (w.size() > 1) {
      bool done = change_rules([&](GameRules& now) {
        GameRules r = now;
        for (size_t i = 1; i < w.size() && ok; i++) {
          int v = 0;
          const GameRules::Rule* rule = r.find(w[i]);
          if (w[i] == "reset") {
            r.clear();
          } else if (!rule || ++i == w.size()) {
            LOGW("[rules] rule <name> <number>: %s", rule ? "which number?" : ("no rule is called '" + w[i] + "'. rules <part of a name> lists them").c_str());
            ok = false;
          } else if (w[i] == "standard") {
            r.clear(*rule);
          } else if (!GameRules::read(*rule, w[i], v) || !r.allows(*rule, v)) {
            show(*rule);
            ok = false;
          } else {
            r.set(*rule, v);
          }
        }
        if (ok) now = r;
      });
      if (!ok) return;
      if (done) save_rules();
    }
    int n = 0;
    for (auto& r : rules.all())
      if (rules.changed().count(r.key)) show(r), n++;
    if (!n) LOGI("[rules] all as the game has them. rules <part of a name> lists what can be changed: cooldown, mode.wanted, ability.poison, price ...");
    return;
  }
  if (w[0] == "tp") {
    teleport({w.begin() + 1, w.end()});
    return;
  }
  if (w[0] == "profile") {
    std::istringstream lines(profiles.command({w.begin() + 1, w.end()}));
    for (std::string l; std::getline(lines, l);) LOGI("[profile] %s", l.c_str());
    return;
  }
  if (w[0] != "bot") {
    LOGW("unknown command '%s' (type help)", w[0].c_str());
    return;
  }
  std::string sub = w[1];
  for (auto& c : sub) c = (char)std::tolower((unsigned char)c);
  std::vector<std::string> args(w.begin() + 2, w.end());
  if (sub == "join" || sub == "add") {
    bot_join(args);
  } else if (sub == "leave" || sub == "remove") {
    bool all = args.empty() || args[0] == "all";
    for (auto& r : retries) give_back_skin(r.cfg.skin);
    retries.clear();
    for (auto& p : peers) {
      bool match = all;
      for (auto& a : args) {
        std::string x = a, y = p->config().name;
        for (auto& c : x) c = (char)std::tolower((unsigned char)c);
        for (auto& c : y) c = (char)std::tolower((unsigned char)c);
        match |= x == y;
      }
      if (match) p->leave();
    }
  } else if (sub == "host") {
    if (args.empty() || args[0] == "auto") {
      bot_host_override = {};
      LOGI("[bot] bots join the newest match's host (from its registered address)");
    } else {
      auto c = args[0].find(':');
      bot_host_override.ip = net::parse_ipv4(args[0].substr(0, c));
      bot_host_override.port = (uint16_t)(c == std::string::npos ? 3074 : std::atoi(args[0].c_str() + c + 1));
      LOGI("[bot] bots join the host at %s", bot_host_override.str().c_str());
    }
  } else if (sub == "log" && !args.empty()) {
    bot_logs = args[0] == "on";
    LOGI("[bot] traffic logs (bot-<name>.peerlog.txt) %s", bot_logs ? "on" : "off");
  } else if (sub == "pose" && !args.empty()) {
    const std::string& p = args[0];
    bot_pose = p == "mirror" ? 1 : p == "stand" ? 2 : p == "idle" ? 3 : 0;
    static const char* what[] = {"walk where you walked, starting at the spot farthest from you",
                                 "copy your movement (a body inside yours)",
                                 "stand at the spot farthest from you that you walked",
                                 "send no position"};
    for (auto& p : peers) p->set_pose(bot_pose);
    LOGI("[bot] after spawning, bots %s (also the %zu already in)", what[bot_pose], peers.size());
  } else if (sub == "come" || sub == "bring") {
    bool any = false;
    for (auto& p : peers) {
      bool match = args.empty() || args[0] == "all";
      for (auto& a : args) {
        std::string x = a, y = p->config().name;
        for (auto& c : x) c = (char)std::tolower((unsigned char)c);
        for (auto& c : y) c = (char)std::tolower((unsigned char)c);
        match |= x == y;
      }
      if (match) p->come(sub == "bring"), any = true;
    }
    if (!any) LOGW("[bot] no such bot in the match (type: bots)");
  } else if (sub == "climb") {
    if (!args.empty() && args[0] != "on" && args[0] != "off" && args[0] != "learned") {
      LOGW("[bot] bot climb learned | on | off");
      return;
    }
    if (!args.empty()) bots::Peer::set_climb(args[0]);
    std::string mode = bots::Peer::climb();
    LOGI("[bot] climbing %s", mode == "learned" ? "learned: bots repeat the climbs they saw players do on this map"
                              : mode == "on"    ? "on: learned climbs, and wherever else the map allows (no animations there yet)"
                                                : "off: bots stay on foot");
  } else if (sub == "difficulty") {
    std::string text, wrong;
    for (auto& a : args) text += a + " ";
    bots::Skill skill = bots::Peer::skill();
    if (!bots::set_skill(text, &skill, &wrong)) {
      LOGW("[bot] %s", wrong.c_str());
      return;
    }
    bots::Peer::set_skill(skill);
    save_rules();
    LOGI("[bot] difficulty: %s", bots::skill_text(skill).c_str());
  } else if (sub == "options") {
    bot_option(args);
  } else if (sub == "set" && !args.empty()) {
    std::string name;
    for (auto& a : args) name += (name.empty() ? "" : " ") + a;
    const bots::Loadout* set = bots::find_loadout(name);
    if (!set && name != "random") {
      LOGW("[bot] no set called '%s': random, %s", name.c_str(), bots::loadout_names().c_str());
      return;
    }
    bot_set = set;
    save_rules();
    for (auto& p : peers)
      if (auto o = bot_options.find(p->config().pid); set && (o == bot_options.end() || !o->second.set)) p->set_loadout(set);
    LOGI("[bot] bots play with %s", set ? set->name : "a random set their level allows, from their next match on");
  } else if (sub == "mode") {  // for a host this server has no session of
    bot_mode = !args.empty() ? (uint32_t)std::strtoul(args[0].c_str(), nullptr, 10) : 0;
    LOGI("[bot] game mode for the bots: %s", bot_mode ? std::to_string(bot_mode).c_str() : "the session's");
  } else if (sub == "matchmaking") {
    std::string text, wrong;
    for (auto& x : args) text += x + " ";
    MatchmakingSettings mm = ctx.sessions->matchmaker.settings;
    if (!set_matchmaking(text, &mm, &wrong)) {
      LOGW("[matchmaking] %s", wrong.c_str());
      return;
    }
    if (!args.empty() && change_rules([&](GameRules& r) {
          for (auto& [key, v] : fill_rules(mm)) r.set(key, v);
        }))
      save_rules();
    LOGI("[matchmaking] bots in public matches: %s", matchmaking_text(mm).c_str());
  } else if (sub == "focus") {
    if (!args.empty()) bots::Peer::set_focus(args[0] == "on");
    LOGI("[bot] bots %s", !args.empty() && args[0] == "on" ? "go after real players first, at once (for tests)" : "share out their targets");
  } else if (sub == "attack") {
    if (!args.empty()) bots::Peer::set_attack(args[0] == "on"), save_rules();
    LOGI("[bot] attacks %s", bots::Peer::attack() ? "on: bots kill their target and stun a pursuer they notice"
                                                  : "off: bots only walk up to their target");
  } else if (sub == "near" && !args.empty()) {
    float m = args[0] == "off" ? 0.0f : (float)std::atof(args[0].c_str());
    if (m != 0) m = (std::max)(10.0f, (std::min)(500.0f, m));
    bots::Peer::set_near(m);
    save_rules();
    if (m > 0) LOGI("[bot] bots spawn and stroll within %.0f m of you", m);
    else LOGI("[bot] bots use the whole map");
  } else if (sub == "nav") {
    if (args.empty()) {
      LOGI("[bot] navmeshes: %s", bots::nav_list().c_str());
      if (!bots::nav_map().loaded()) LOGI("[bot] without one, bots walk where you walked. Load: bot nav <file or folder>");
    } else if (args[0] == "import") {
      // The path may have spaces, and quotes around it.
      std::string path;
      for (size_t i = 1; i < args.size(); i++) path += (i > 1 ? " " : "") + args[i];
      path.erase(std::remove(path.begin(), path.end(), '"'), path.end());
      if (path.empty()) LOGW("[bot] bot nav import <the game's multi folder, or one .forge file in it>");
      else import_maps(path);
    } else if (bots::nav_load(args[0]) > 0) {
      LOGI("[bot] bots now pick their own spots and routes on the navmesh (pose walk); maps: %s", bots::nav_list().c_str());
    }
  } else if (sub == "skin" && !args.empty()) {
    if (args[0] == "on" || args[0] == "off") {
      bot_skins = args[0] == "on";
      LOGI("[bot] character pick %s", bot_skins ? "on" : "off");
    } else {
      // bot skin <hex id> [...]: the next bots take these characters, in this order.
      std::vector<uint8_t> v;
      for (auto& x : args) {
        unsigned long id = std::strtoul(x.c_str(), nullptr, 16);
        if (id >= 0x33 && id <= 0x49) v.push_back(uint8_t(id));
        else LOGW("[bot] %s is not a character id (33..49 hex, see the game console: skins)", x.c_str());
      }
      if (!v.empty()) {
        for (auto c : skin_order)
          if (std::find(v.begin(), v.end(), c) == v.end()) v.push_back(c);
        skin_order = v;
        next_skin = 0;
        bot_skins = true;
        LOGI("[bot] next bots pick character %02x first (then the rest in order)", skin_order[0]);
      }
    }
  } else {
    LOGW("unknown bot command '%s' (type help)", sub.c_str());
  }
}

void App::run(const std::atomic<bool>& stop) {
  while (!stop) poll(20);
  // Take the bots out of the match first, or the host keeps their stations (and refuses new
  // joins as "busy") until they time out.
  if (!d_->peers.empty()) {
    LOGI("[bot] taking %zu bot(s) out of the match", d_->peers.size());
    for (auto& p : d_->peers) p->leave();
    for (int i = 0; i < 25; i++) poll(20);
  }
}

}  // namespace acr
