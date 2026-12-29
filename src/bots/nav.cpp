#include "bots/nav.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <new>
#include <sstream>
#include <tuple>

#include "bots/breakers.h"
#include "core/log.h"

namespace acr::bots {

static std::vector<std::unique_ptr<NavMap>>& maps() {
  static std::vector<std::unique_ptr<NavMap>> v;
  return v;
}
static size_t g_current = 0;
static uint32_t g_match_map = 0;
static uint32_t g_world = 0;      // the map's id as the host's game gave it
static bool g_world_new = false;     // ... and it did so in this very match
static uint32_t g_seen_world = 0;  // the map whose chase breakers the host put into this match
static bool g_chosen = false;     // g_current is this match's map
static std::vector<int> g_fits;    // per map: how often the host's player had its ground underfoot
static uint64_t g_counted_at = 0;
static uint32_t g_changes = 0;
static std::string g_folder;  // where maps.txt lives (the folder loaded last)

static std::string file_name(const std::string& p) { return std::filesystem::path(p).filename().string(); }

// "<id> <file name>" lines of maps.txt -> ids on the loaded maps; file names starting with digits too.
static void nav_read_ids() {
  for (auto& m : maps()) {
    std::string n = file_name(m->path());
    if (!n.empty() && std::isdigit((unsigned char)n[0])) m->map_id = (uint32_t)std::strtoul(n.c_str(), nullptr, 10);
  }
  if (g_folder.empty()) return;
  std::ifstream f((std::filesystem::path(g_folder) / "maps.txt").string());
  for (std::string ln; std::getline(f, ln);) {
    std::istringstream s(ln);
    uint32_t id = 0;
    std::string name;
    if (!(s >> id >> name)) continue;
    for (auto& m : maps())
      if (file_name(m->path()) == name || m->name == name) m->map_id = id;
  }
}

void nav_set_match_map(uint32_t id) {
  nav_new_match();
  g_match_map = id;
}

NavMap& nav_map() {
  static NavMap none;
  auto& v = maps();
  return g_current < v.size() ? *v[g_current] : none;
}

int nav_load(const std::string& p) {
  namespace fs = std::filesystem;
  std::error_code ec;
  std::vector<std::string> files;
  if (fs::is_directory(p, ec)) {
    for (auto& e : fs::directory_iterator(p, ec))
      if (e.is_regular_file() && e.path().extension() == ".txt" && e.path().filename() != "maps.txt")
        files.push_back(e.path().string());
    std::sort(files.begin(), files.end());
  } else {
    files.push_back(p);
  }
  // Loading maps during a match must not move the bots in it to another one.
  std::string playing = g_chosen && g_current < maps().size() ? maps()[g_current]->name : "";
  int n = 0;
  for (auto& f : files) {
    auto& v = maps();
    auto m = std::make_unique<NavMap>();
    m->name = file_name(f);
    auto old = std::find_if(v.begin(), v.end(), [&](auto& o) { return o->path() == f; });
    if (old != v.end()) {  // loaded again
      m->name = (*old)->name, m->map_id = (*old)->map_id;
      v.erase(old);
    }
    if (!m->load(f)) continue;
    if (m->single_player()) {
      LOGW("[nav] %s is of the single player, so it isn't used. For the multiplayer maps: bot nav import <game folder>\\multi", f.c_str());
      continue;
    }
    n++;
    // A map read from the game's files takes the place of a dump of the same map, and keeps its name and id.
    auto same = std::find_if(v.begin(), v.end(), [&](auto& o) { return o->imported() != m->imported() && m->same_ground(*o); });
    if (same != v.end()) {
      NavMap &game = m->imported() ? *m : **same, &dump = m->imported() ? **same : *m;
      LOGI("[nav] %s is the same map as %s: using the first", game.path().c_str(), dump.path().c_str());
      game.name = dump.name;
      if (!game.map_id) game.map_id = dump.map_id;
      if (&game != m.get()) continue;
      v.erase(same);
    }
    v.push_back(std::move(m));
    g_current = v.size() - 1;  // the newest load is current until a host position picks one
  }
  if (files.empty()) LOGW("[nav] no navmesh dumps (*.txt) in %s", p.c_str());
  g_folder = fs::is_directory(p, ec) ? p : fs::path(p).parent_path().string();
  g_fits.clear();
  nav_read_ids();
  if (!playing.empty())
    for (size_t i = 0; i < maps().size(); i++)
      if (maps()[i]->name == playing) g_current = i, maps()[i]->use(true);
  return n;
}

bool NavMap::same_ground(const NavMap& o) const {
  if (!g_ || !o.g_ || main_walk_ < 0 || o.main_walk_ < 0) return false;
  auto sum = [](const NavMap& m) {
    int n = 0;
    double x = 0, y = 0;
    for (int t = 0; t < m.g_->tris; t++)
      if (m.wcomp_[t] == m.main_walk_) n++, x += m.g_->c[t * 3], y += m.g_->c[t * 3 + 1];
    return std::make_tuple(n, x / std::max(n, 1), y / std::max(n, 1));
  };
  auto [n, x, y] = sum(*this);
  auto [on, ox, oy] = sum(o);
  return n && n == on && std::abs(x - ox) < 0.1 && std::abs(y - oy) < 0.1;
}

bool NavMap::has_ground(float x, float y, float z) const {
  return g_ && nav_locate(g_.get(), x, y, z, 2.0f, false) >= 0;
}

static void nav_use(size_t i, const char* why) {
  if (i < maps().size())
    for (size_t k = 0; k < maps().size(); k++) maps()[k]->use(k == i);  // only one map's at a time: they are large
  if (i == g_current) return;
  g_current = i;
  g_changes++;
  LOGI("[nav] this match is on %s (%s)", maps()[i]->path().c_str(), why);
}

uint32_t nav_changes() { return g_changes; }

void nav_set_world(uint32_t world) {
  g_world = world;
  g_world_new = world != 0;
}

void nav_saw_breaker(uint32_t id) {
  if (const Breaker* b = find_breaker(id); b && b->world) g_seen_world = b->world;
}

bool nav_select_named() {
  auto& v = maps();
  if (!g_world) return false;
  for (size_t i = 0; i < v.size(); i++)
    if (v[i]->world() == g_world) {
      nav_use(i, "the game says so");
      return true;
    }
  return false;
}

bool nav_select(float x, float y, float z, uint64_t now) {
  auto& v = maps();
  if (v.empty()) return false;
  // Ground right under the player, or (on a wall, a roof edge, in the air) ground close by.
  auto on = [&](size_t i) { return v[i]->has_ground(x, y, z); };
  auto near_by = [&](size_t i) { return on(i) || v[i]->locate(x, y, z, 12.0f) >= 0; };
  // The chase breakers of this very match are the surest; what the game named may still be the map before.
  if (const uint32_t named = g_seen_world ? g_seen_world : g_world)
    for (size_t i = 0; i < v.size(); i++)
      if (v[i]->world() == named) {
        if (i == g_current && g_chosen) return true;  // wherever the player climbs
        if (!g_seen_world && !g_world_new && !near_by(i)) break;  // still the name of the map before
        nav_use(i, g_seen_world ? "its chase breakers are there" : "the game says so");
        g_chosen = true;
        return true;
      }
  if (g_chosen && g_current < v.size()) {
    // Any player stands off the navmesh at times, so the maps compete over the whole match.
    if (now - g_counted_at < 900) return true;
    g_counted_at = now;
    g_fits.resize(v.size());
    size_t best = g_current;
    for (size_t i = 0; i < v.size(); i++) {
      g_fits[i] += on(i);
      if (g_fits[i] > g_fits[best]) best = i;
    }
    if (g_fits[best] > 30)
      for (int& n : g_fits) n /= 2;  // where the player is now counts most
    if (g_fits[best] >= 2 * g_fits[g_current] + 5) nav_use(best, "the players are there");
    return true;
  }
  for (int pass = 0; pass < 2; pass++) {
    size_t found = v.size();
    int best = 0;
    for (size_t i = 0; i < v.size(); i++) {
      int rank = g_match_map && v[i]->map_id == g_match_map ? 3 : i == g_current ? 2 : 1;
      if (rank > best && (pass == 0 ? on(i) : near_by(i))) best = rank, found = i;
    }
    if (found == v.size()) continue;
    nav_use(found, "the players are there");
    g_chosen = true;
    return true;
  }
  return false;
}

bool nav_named() { return !g_world || g_world_new || g_seen_world; }
void nav_new_match() { g_chosen = g_world_new = false, g_seen_world = 0, g_match_map = 0, g_fits.clear(), g_counted_at = 0; }

std::string nav_list() {
  std::string s;
  auto& v = maps();
  for (size_t i = 0; i < v.size(); i++) {
    if (!s.empty()) s += ", ";
    s += v[i]->path() + " (" + std::to_string(v[i]->graph()->tris) + " triangles)" + (i == g_current ? " [current]" : "");
  }
  return s.empty() ? "none" : s;
}

std::string NavMap::read(bool all) {
  std::ifstream f(path_, std::ios::binary);
  std::stringstream s;
  s << f.rdbuf();
  std::string text = s.str();
  size_t roofs = text.find("\nmgr 0 id " + std::to_string(kRoofs) + "\n"), end = roofs;
  if (end == std::string::npos) end = std::min(text.find("\nplace "), text.find("\nhop "));
  more_ = std::filesystem::exists(std::filesystem::path(path_).replace_extension(".walls"));
  if (end != std::string::npos && !(more_ && all)) text.resize(end + 1);
  return text;
}

bool NavMap::load(const std::string& path) {
  if (!std::ifstream(path)) {
    LOGW("[nav] can't open %s", path.c_str());
    return false;
  }
  path_ = path;
  if (!parse(read(false))) {
    LOGW("[nav] %s is not a navmesh dump (from the client console: nav dump <file>)", path.c_str());
    return false;
  }
  int n = g_->walk_comps, big = 0;
  for (int c : wcomp_) big += c == main_walk_;
  LOGI("[nav] loaded %s: %d triangles, %d walkable parts (largest %d triangles), %d freerun links%s", path.c_str(),
       g_->tris, n, big, g_->jumps, more_ ? ", its roofs when it is played" : "");
  return true;
}

std::string hops_text(const std::vector<NavPlace>& places, const std::vector<NavHop>& hops) {
  std::string out;
  std::map<int, int> number;  // only the objects that are climbed
  char l[200];
  for (auto& h : hops)
    for (auto& g : h.grabs) {
      if (g.place < 0 || g.place >= int(places.size()) || !number.insert({g.place, int(number.size())}).second) continue;
      const NavPlace& p = places[size_t(g.place)];
      std::snprintf(l, sizeof l, "place %08x", p.id), out += l;
      for (int k = 0; k < 12; k++) std::snprintf(l, sizeof l, k < 9 ? " %.5f" : " %.3f", double(p.m[k])), out += l;
      out += "\n";
    }
  for (auto& h : hops) {
    std::snprintf(l, sizeof l, "hop %d %d %d %.2f %.2f %.2f %.2f %.2f %.2f %.3f %.3f", int(h.kind), h.a, h.b, double(h.from[0]), double(h.from[1]),
                  double(h.from[2]), double(h.to[0]), double(h.to[1]), double(h.to[2]), double(h.wall[0]), double(h.wall[1]));
    out += l;
    if (h.by_object())
      std::snprintf(l, sizeof l, " %08x %.2f %.2f %.2f %.4f %.4f", h.lift, double(h.lift_at[0]), double(h.lift_at[1]), double(h.lift_at[2]), double(h.lift_x[0]), double(h.lift_x[1])), out += l;
    if (h.kind == NavHop::Leap) std::snprintf(l, sizeof l, " %.3f %.3f %.3f", double(h.beam[0]), double(h.beam[1]), double(h.beam[2])), out += l;
    for (auto& g : h.grabs) {
      auto n = number.find(g.place);
      std::snprintf(l, sizeof l, " %d %d %.3f %.3f %.3f %.3f %.3f %.2f %.2f", int(g.move), n == number.end() ? -1 : n->second, double(g.at[0]), double(g.at[1]),
                    double(g.at[2]), double(g.wall[0]), double(g.wall[1]), double(g.left), double(g.right));
      out += l;
    }
    out += "\n";
  }
  return out;
}

bool NavMap::parse(const std::string& text) {
  std::istringstream f(text);
  std::vector<NavHop> hops;
  std::vector<NavPlace> places;
  NavInput in;
  std::map<std::tuple<int, int, int>, int> idx;  // (manager id, mesh, triangle) -> triangle index
  int mid = -1, mesh = -1, ntri = 0, base = 0;
  std::vector<float> V;
  std::vector<int> I;
  std::vector<std::pair<int, std::string>> links;
  auto flush = [&]() {
    for (int t = 0; t < ntri; t++) {
      for (int k = 0; k < 3; k++) {
        size_t vi = t * 3 + k < (int)I.size() ? size_t(I[t * 3 + k]) : 0;
        for (int q = 0; q < 3; q++) in.tv.push_back(vi * 3 + q < V.size() ? V[vi * 3 + q] : 0.0f);
      }
      idx[{mid, mesh, t}] = base + t;
    }
    base += ntri;
    V.clear();
    I.clear();
    ntri = 0;
  };
  std::string ln;
  bool header = false;
  while (std::getline(f, ln)) {
    std::istringstream s(ln);
    std::string w;
    s >> w;
    if (w == "#") header |= ln.find("navmesh dump") != std::string::npos;
    else if (w == "world") {
      s >> std::hex >> world_;
    } else if (w == "breaker" || w == "hay") {
      Breaker b;
      std::string name;
      if (!(s >> std::hex >> b.id >> b.x >> b.y >> b.z >> name)) continue;
      b.world = world_;
      if (s >> b.wall[0] >> b.wall[1] >> b.wall[2] >> b.wall[3] >> b.h && b.h > 0)
        b.x = (b.wall[0] + b.wall[2]) / 2, b.y = (b.wall[1] + b.wall[3]) / 2;  // the middle of the passage
      else
        b.h = 0;
      things_++;
      if (w == "breaker") learn_breaker(b);
      else if (name.find("Store") == std::string::npos) hay_.push_back({b.id, b.x, b.y, b.z});
    } else if (w == "spot") {
      std::string kind;
      Spot p;
      if (s >> kind >> p.x >> p.y >> p.z) spots_[kind].push_back(p);
    } else if (w == "mark") {
      std::string kind;
      Hay p;
      if (s >> kind >> std::hex >> p.id >> p.x >> p.y >> p.z) marks_[kind].push_back(p);
    } else if (w == "spawn") {
      uint32_t id = 0;
      SpawnPlace p{};
      if (s >> std::hex >> id >> p.at[0] >> p.at[1] >> p.at[2] >> p.fx >> p.fy) spawns_[id] = p;
    } else if (w == "wall") {
      std::string kind;
      NavShut p{};
      if (!(s >> kind >> p.wall[0] >> p.wall[1] >> p.wall[2] >> p.wall[3] >> p.z >> p.h)) continue;
      p.x = (p.wall[0] + p.wall[2]) / 2, p.y = (p.wall[1] + p.wall[3]) / 2, p.r = 1;
      walls_[kind].push_back(p);
    } else if (w == "hop") {
      NavHop h;
      int kind = 0;
      if (!(s >> kind >> h.a >> h.b >> h.from[0] >> h.from[1] >> h.from[2] >> h.to[0] >> h.to[1] >> h.to[2] >> h.wall[0] >> h.wall[1]) || kind < 0 || kind > NavHop::Rope) continue;
      h.kind = uint8_t(kind);
      if (h.by_object() && !(s >> std::hex >> h.lift >> std::dec >> h.lift_at[0] >> h.lift_at[1] >> h.lift_at[2] >> h.lift_x[0] >> h.lift_x[1])) continue;
      if (h.kind == NavHop::Leap && !(s >> h.beam[0] >> h.beam[1] >> h.beam[2])) continue;
      NavGrab g;
      for (int move = 0; s >> move >> g.place >> g.at[0] >> g.at[1] >> g.at[2] >> g.wall[0] >> g.wall[1] >> g.left >> g.right;) {
        g.move = uint8_t(move);
        if (g.place >= 0 && g.place < int(places.size())) h.grabs.push_back(g);
      }
      if (h.grabs.size() >= (h.kind == NavHop::Turn ? 3 : h.kind == NavHop::Far || h.kind == NavHop::Rope ? 2 : h.kind == NavHop::Climb || h.kind == NavHop::Down ? 1 : 0)) hops.push_back(std::move(h));
    } else if (w == "place") {
      NavPlace p;
      s >> std::hex >> p.id >> std::dec;
      for (float& v : p.m) s >> v;
      if (s) places.push_back(p);
    } else if (w == "mgr") {
      if (mesh >= 0) flush();
      mesh = -1;
      std::string a, id;
      s >> a >> id >> mid;
      if (mid == kRoofs) in.roofs_from = base;
    } else if (w == "mesh") {
      if (mesh >= 0) flush();
      s >> mesh;
    } else if (w == "v") {
      float x, y, z;
      s >> x >> y >> z;
      V.push_back(x), V.push_back(y), V.push_back(z);
    } else if (w == "t") {
      ntri++;
    } else if (w == "i") {
      for (int x; s >> x;) I.push_back(x);
    } else if (w == "link") {
      std::string n, raw, tag, e8;
      s >> n >> raw >> tag;
      if (tag == "e8" && (s >> e8)) links.push_back({mid, e8});
    }
  }
  if (mesh >= 0) flush();
  if (!header || in.tv.empty()) return false;
  for (auto& kind : spots_)
    std::sort(kind.second.begin(), kind.second.end(), [](const Spot& a, const Spot& b) { return std::tie(a.x, a.y) < std::tie(b.x, b.y); });
  for (auto& l : links) {
    std::vector<int> v;
    auto& h = l.second;
    auto rd = [&](size_t o) {
      return (int)std::strtol(h.substr(o + 2, 2).c_str(), nullptr, 16) * 256 +
             (int)std::strtol(h.substr(o, 2).c_str(), nullptr, 16);
    };
    for (size_t k = 0; k + 12 <= h.size(); k += 12) {
      auto it = idx.find({rd(k + 8), rd(k + 4), rd(k)});
      v.push_back(it == idx.end() ? -1 : it->second);
    }
    in.links.push_back(v);
  }
  g_.reset(nav_build_graph(in));
  nav_set_hops(g_.get(), std::move(hops));
  g_->places = std::move(places);
  // Walk-only parts: like g->comp but without freerun jumps, which a bot can't play out yet.
  std::vector<int> ofs(g_->tris + 1, 0), nb;
  for (int t = 0; t < g_->tris; t++) {
    for (int j = g_->ofs[t]; j < g_->ofs[t + 1]; j++)
      if (g_->kind[j] != 2) nb.push_back(g_->nb[j]);
    ofs[t + 1] = (int)nb.size();
  }
  int n = nav_components(g_->tris, ofs, nb, wcomp_);
  std::vector<int> size(n, 0);
  for (int c : wcomp_) size[c]++;
  main_walk_ = int(std::max_element(size.begin(), size.end()) - size.begin());
  return true;
}

int NavMap::locate(float x, float y, float z, float radius) const {
  if (!g_) return -1;
  int t = nav_locate(g_.get(), x, y, z, 2.5f, true);
  if (t >= 0) return t;
  float best = radius * radius;
  for (int i = 0; i < g_->tris; i++) {
    const float* c = &g_->c[i * 3];
    float dx = c[0] - x, dy = c[1] - y, dz = (c[2] - z) * 2;
    float d = dx * dx + dy * dy + dz * dz;
    if (d < best) best = d, t = i;
  }
  return t;
}

bool NavMap::walk_route(const float* a, const float* b, std::vector<float>& out, const std::vector<NavShut>* shut) {
  if (!g_) return false;
  int ta = locate(a[0], a[1], a[2], 4), tb = locate(b[0], b[1], b[2], 4);
  if (ta < 0 || tb < 0 || wcomp_[ta] != wcomp_[tb]) return false;
  std::vector<uint8_t> jump;
  int expanded = 0;
  // Go to b itself when it is on the ground, else to the middle of the nearest triangle.
  float e[3] = {b[0], b[1], b[2]};
  if (!height(b[0], b[1], b[2], 2.5f, &e[2])) std::copy(&g_->c[tb * 3], &g_->c[tb * 3] + 3, e);
  if (!nav_route(g_.get(), w_, a, e, out, &expanded, &jump, true, shut)) return false;
  for (auto j : jump)
    if (j) return false;
  return out.size() >= 3;
}

bool NavMap::climb_route(const float* a, const float* b, std::vector<float>& out, std::vector<uint8_t>& jump,
                         const std::vector<NavShut>* shut) {
  if (!g_) return false;
  int ta = locate(a[0], a[1], a[2], 4), tb = locate(b[0], b[1], b[2], 4);
  if (ta < 0 || tb < 0 || g_->comp[ta] != g_->comp[tb]) return false;
  float e[3] = {b[0], b[1], b[2]};
  if (!height(b[0], b[1], b[2], 1.5f, &e[2])) std::copy(&g_->c[tb * 3], &g_->c[tb * 3] + 3, e);
  return nav_route(g_.get(), w_, a, e, out, nullptr, &jump, false, shut) && out.size() >= 3;
}

bool NavMap::level_route(const float* a, const float* b, std::vector<float>& out, std::vector<int>& hop, float cost,
                         const std::vector<NavShut>* shut) {
  if (!levels()) return false;
  float e[3] = {b[0], b[1], b[2]};
  if (!height(b[0], b[1], b[2], 1.5f, &e[2])) {
    int t = locate(b[0], b[1], b[2], 4);  // in the air or on a wall
    if (t < 0) return false;
    std::copy(&g_->c[t * 3], &g_->c[t * 3] + 3, e);
  }
  return nav_route(g_.get(), w_, a, e, out, nullptr, nullptr, true, shut, cost, &hop) && out.size() >= 3;
}

void NavMap::use(bool on) {
  if (on == (solids_ != nullptr) || !imported() || !more_) return;
  things_ = 0, hay_.clear(), spots_.clear(), marks_.clear(), walls_.clear(), spawns_.clear();
  if (!on) {
    solids_.reset();
    parse(read(false));
    return;
  }
  auto s = std::make_unique<Solids>();
  try {
    if (!s->load(std::filesystem::path(path_).replace_extension(".walls").string()) || !parse(read(true))) s.reset();
  } catch (const std::bad_alloc&) {  // inside a game that has used up its memory
    s.reset();
  }
  if (!s) {
    LOGW("[nav] %s: no roofs and walls, the bots stay in the streets", path_.c_str());
    more_ = false;
    things_ = 0, hay_.clear(), spots_.clear(), marks_.clear(), walls_.clear(), spawns_.clear();
    parse(read(false));
    return;
  }
  solids_ = std::move(s);
  LOGI("[nav] %s: %d roof triangles, %zu ways between levels, %zu solid parts", path_.c_str(), g_->tris - g_->roofs_from, g_->hops.size(), solids_->size());
}

bool NavMap::height(float x, float y, float z, float maxdz, float* out) const {
  if (!g_) return false;
  int t = nav_locate(g_.get(), x, y, z, maxdz, false);
  if (t < 0) return false;
  const float *a = &g_->tv[t * 9], *b = a + 3, *c = a + 6;
  float d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1]);
  if (std::fabs(d) < 1e-6f) return false;
  float l0 = ((b[1] - c[1]) * (x - c[0]) + (c[0] - b[0]) * (y - c[1])) / d;
  float l1 = ((c[1] - a[1]) * (x - c[0]) + (a[0] - c[0]) * (y - c[1])) / d;
  *out = l0 * a[2] + l1 * b[2] + (1 - l0 - l1) * c[2];
  return true;
}

bool NavMap::street(float x, float y, float z, float maxdz) const {
  int t = g_ ? nav_locate(g_.get(), x, y, z, maxdz, false) : -1;
  return t >= 0 && t < g_->roofs_from;
}

bool NavMap::nearest_main(float x, float y, float z, float* out) const {
  if (!g_ || main_walk_ < 0) return false;
  int t = nav_locate(g_.get(), x, y, z, 2.0f, false);
  if (t >= 0 && wcomp_[t] == main_walk_ && height(x, y, z, 2.0f, &out[2])) {
    out[0] = x, out[1] = y;
    return true;
  }
  {
    float best = 1e30f;
    t = -1;
    for (int i = 0; i < g_->tris; i++) {
      if (wcomp_[i] != main_walk_) continue;
      const float* c = &g_->c[i * 3];
      float dx = c[0] - x, dy = c[1] - y, dz = c[2] - z, d = dx * dx + dy * dy + 0.25f * dz * dz;
      if (d < best) best = d, t = i;
    }
  }
  if (t < 0) return false;
  for (int k = 0; k < 3; k++) out[k] = g_->c[t * 3 + k];
  return true;
}

bool NavMap::on_main(float x, float y, float z) const {
  int t = g_ ? nav_locate(g_.get(), x, y, z, 0.6f, false) : -1;
  return t >= 0 && wcomp_[t] == main_walk_;
}

bool NavMap::limit_deathmatch(const float* seen) {
  w_.off.clear(), limits_.clear(), w_.walls = false;
  if (!g_) return false;
  auto& from = marks("dmspawn");
  auto walls = walls_.find("dm");
  if (walls == walls_.end() && !from.empty()) walls = walls_.find("mode");
  // Walls that leave nearly all of it open are not the right ones.
  return walls != walls_.end() && fill(walls->second, from, seen, size_t(g_->tris) * 8 / 10);
}

bool NavMap::limit_ordinary(const float* seen) {
  w_.off.clear(), limits_.clear(), w_.walls = false;
  auto walls = walls_.find("mode");
  return g_ && walls != walls_.end() && fill(walls->second, {}, seen, size_t(g_->tris) - 1);
}

// In play is what can be reached from those places, or else from `seen`, without going through the walls.
bool NavMap::fill(const std::vector<NavShut>& walls, const std::vector<Hay>& from, const float* seen, size_t most) {
  // They stand on the streets, but nobody gets by below (over a canal, say) or above them either.
  std::vector<NavShut> shut = walls;
  for (auto& s : shut) s.z -= 20, s.h += 40;
  std::vector<uint8_t> off(size_t(g_->tris), 1);
  std::vector<int> next;
  // Close to a wall, the middle of a place's triangle can lie beyond it: from there it would be all of the map but this part.
  auto begin = [&](const float* at, int t) {
    if (t < 0 || !off[size_t(t)] || nav_shut(&shut, at, &g_->c[size_t(t) * 3])) return;
    off[size_t(t)] = 0, next.push_back(t);
  };
  for (auto& p : from) {
    const float at[3] = {p.x, p.y, p.z};
    begin(at, locate(p.x, p.y, p.z, 2));
  }
  if (from.empty() && seen) begin(seen, nav_locate(g_.get(), seen[0], seen[1], seen[2], 1.5f, false));
  if (next.empty()) return false;
  size_t in = next.size();
  while (!next.empty()) {
    int u = next.back();
    next.pop_back();
    // By their middles, hops too: one can begin on a triangle that the wall cuts, on the far side of it.
    auto go = [&](int v) {
      if (!off[size_t(v)] || nav_shut(&shut, &g_->c[size_t(u) * 3], &g_->c[size_t(v) * 3])) return;
      off[size_t(v)] = 0, in++, next.push_back(v);
    };
    for (int j = g_->ofs[size_t(u)]; j < g_->ofs[size_t(u) + 1]; j++) go(g_->nb[size_t(j)]);
    if (!g_->hofs.empty())
      for (int j = g_->hofs[size_t(u)]; j < g_->hofs[size_t(u) + 1]; j++) go(g_->hops[size_t(j)].b);
  }
  if (in < 20 || in > most) {
    LOGW("[nav] %s: %zu invisible walls leave %zu of %d triangles in play, so they are left out", path_.c_str(), shut.size(), in, g_->tris);
    return false;
  }
  w_.off = std::move(off), limits_ = std::move(shut), w_.walls = true;
  return true;
}

bool NavMap::outside(const float* p) const {
  if (!g_ || int(w_.off.size()) != g_->tris) return false;
  const int t = nav_locate(g_.get(), p[0], p[1], p[2], 2.5f, true);
  if (t < 0) return false;
  if (limits_.empty()) return w_.off[size_t(t)];
  // A wall can cut a triangle: which side of it is p on? In play is who has no wall between them and ground in play.
  auto open = [&](int v) { return !w_.off[size_t(v)] && !nav_shut(&limits_, p, &g_->c[size_t(v) * 3]); };
  if (!w_.off[size_t(t)]) return !open(t);
  auto walk = [&](int u, auto&& what) {
    for (int j = g_->ofs[size_t(u)]; j < g_->ofs[size_t(u) + 1]; j++)
      if (g_->kind[size_t(j)] != 2 && what(g_->nb[size_t(j)])) return true;
    return false;
  };
  return !walk(t, [&](int v) { return open(v) || walk(v, open); });
}

bool NavMap::leaves(const float* a, const float* b) const { return outside(b) && !outside(a); }

bool NavMap::playable(float x, float y, float z) const {
  if (!g_ || int(w_.off.size()) != g_->tris) return true;
  int t = locate(x, y, z, 3);
  if (t < 0 || w_.off[size_t(t)]) return false;
  for (auto& s : limits_) {
    const float *a = s.wall, dx = a[2] - a[0], dy = a[3] - a[1];
    const float f = std::max(0.0f, std::min(1.0f, ((x - a[0]) * dx + (y - a[1]) * dy) / std::max(0.01f, dx * dx + dy * dy)));
    if (std::hypot(a[0] + dx * f - x, a[1] + dy * f - y) < 2) return false;
  }
  return true;
}

size_t NavMap::in_play() const {
  if (!g_) return 0;
  return int(w_.off.size()) == g_->tris ? size_t(std::count(w_.off.begin(), w_.off.end(), 0)) : size_t(g_->tris);
}

void NavMap::limit(const PlayArea& area) {
  w_.off.clear(), limits_.clear(), w_.walls = false;
  if (!g_ || !area.known()) return;
  w_.off.resize(g_->tris);
  for (int t = 0; t < g_->tris; t++) w_.off[t] = !area.has(g_->c[t * 3], g_->c[t * 3 + 1]);
}

bool PlayArea::add(float x, float y) {
  if (known() && has(x, y, 0)) return false;
  // Andrew's hull over the corners so far and the new point.
  std::vector<std::pair<float, float>> p;
  for (size_t i = 0; i + 1 < hull_.size(); i += 2) p.push_back({hull_[i], hull_[i + 1]});
  p.push_back({x, y});
  std::sort(p.begin(), p.end());
  p.erase(std::unique(p.begin(), p.end()), p.end());
  std::vector<std::pair<float, float>> h;
  for (int pass = 0; pass < 2; pass++) {
    size_t from = h.size();
    for (auto& q : p) {
      while (h.size() >= from + 2) {
        auto &a = h[h.size() - 2], &b = h.back();
        if ((b.first - a.first) * (q.second - a.second) - (b.second - a.second) * (q.first - a.first) > 0) break;
        h.pop_back();
      }
      h.push_back(q);
    }
    h.pop_back();
    std::reverse(p.begin(), p.end());
  }
  if (p.size() < 3) h.assign(p.begin(), p.end());
  hull_.clear();
  for (auto& q : h) hull_.push_back(q.first), hull_.push_back(q.second);
  return true;
}

bool PlayArea::has(float x, float y, float room) const {
  const size_t n = hull_.size() / 2;
  for (size_t i = 0; i < n; i++) {  // counter-clockwise: inside is to the left of every edge
    const float *a = &hull_[i * 2], *b = &hull_[(i + 1) % n * 2];
    float dx = b[0] - a[0], dy = b[1] - a[1], l = std::hypot(dx, dy);
    if (dx * (y - a[1]) - dy * (x - a[0]) < -room * l) return false;
  }
  return n >= 3;
}

bool NavMap::random_point(uint32_t& seed, float* out, bool roofs) const {
  if (!g_ || main_walk_ < 0) return false;
  for (int tries = 0; tries < 2000; tries++) {
    seed = seed * 1664525u + 1013904223u;
    int t = int((seed >> 8) % uint32_t(g_->tris));
    if (roofs ? g_->comp[t] != g_->main_comp : wcomp_[t] != main_walk_) continue;
    if (int(w_.off.size()) == g_->tris && w_.off[t]) continue;
    out[0] = g_->c[t * 3], out[1] = g_->c[t * 3 + 1], out[2] = g_->c[t * 3 + 2];
    if (tries < 1000 && nav_clearance(g_.get(), out[0], out[1], out[2], kNavRoom) < kNavRoom - 0.01f) continue;
    return true;
  }
  return false;
}

bool NavMap::random_roof(uint32_t& seed, float x, float y, float reach, float* out) const {
  if (!levels()) return false;
  for (int tries = 0; tries < 400; tries++) {
    seed = seed * 1664525u + 1013904223u;
    const NavHop& h = g_->hops[(seed >> 8) % g_->hops.size()];
    if (h.to[2] - h.from[2] < 2 || std::hypot(h.from[0] - x, h.from[1] - y) > reach || (int(w_.off.size()) == g_->tris && w_.off[h.b])) continue;
    std::copy(h.to, h.to + 3, out);
    return true;
  }
  return false;
}

}  // namespace acr::bots
