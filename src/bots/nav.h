// Navmesh for network bots: the game's own navmesh triangles, read from a dump the client
// console writes (`nav dump <file>` in a match), turned into a route graph (navgraph.h).
#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "bots/navgraph.h"
#include "bots/solid.h"

namespace acr::bots {

// The lines of a map file for its hops: "hop" with the holds of a climb behind it, and a "place" for each object
// these belong to.
std::string hops_text(const std::vector<NavPlace>& places, const std::vector<NavHop>& hops);

// The part of a map that is in play in Deathmatch: the shape around every place we know to be in it, and a little more.
class PlayArea {
 public:
  bool add(float x, float y);  // true = it grew
  bool known() const { return hull_.size() >= 6; }
  bool has(float x, float y, float room = 1.5f) const;
  void clear() { hull_.clear(); }
  const std::vector<float>& hull() const { return hull_; }  // x, y per corner, counter-clockwise

 private:
  std::vector<float> hull_;
};

class NavMap {
 public:
  static constexpr int kRoofs = 9999;  // the "mgr" number of the ground find_roofs adds
  // Reads a `nav dump` file. False (and a log line) when it can't.
  bool load(const std::string& path);
  bool parse(const std::string& text);  // the same from its text, with the roofs that are in it
  bool loaded() const { return g_ != nullptr; }
  bool has_ground(float x, float y, float z) const;
  const NavGraph* graph() const { return g_.get(); }
  const std::string& path() const { return path_; }
  uint32_t map_id = 0;
  // The name its other files go by (learned climbs): the file name, or that of a dump it took the place of.
  std::string name;
  // Read from the game's own files (bot nav import): then the map's hiding spots are known too.
  bool imported() const { return world_ != 0; }
  uint32_t world() const { return world_; }
  // Read from a file of the single player, as older servers did when given the game's own folder.
  bool single_player() const { return imported() && !things_; }
  // Hay a character jumps into at its very place. Not the stores: their hay lies somewhere inside.
  struct Hay {
    uint32_t id;
    float x, y, z;
  };
  const std::vector<Hay>& hay() const { return hay_; }
  // A place where players appear, by the id in the host's answer to a spawn request. Null when the map doesn't tell.
  struct SpawnPlace {
    float at[3], fx, fy;  // and the way a character looks there: the matrix's second axis
  };
  const std::map<uint32_t, SpawnPlace>& spawn_places() const { return spawns_; }
  const SpawnPlace* spawn_place(uint32_t id) const {
    auto it = spawns_.find(id);
    return it == spawns_.end() ? nullptr : &it->second;
  }
  // Fixed places of the game modes, by kind: steal, flag1, flag2, chest (forge.cpp). Empty when the map doesn't tell.
  const std::vector<Hay>& marks(const std::string& kind) const {
    static const std::vector<Hay> none;
    auto it = marks_.find(kind);
    return it == marks_.end() ? none : it->second;
  }
  // Places for a player to try a move at, by kind (lantern, leap, rope, pole, lift, and highlift for more than 12 m), each kind sorted by x, then y.
  struct Spot {
    float x, y, z;
  };
  const std::map<std::string, std::vector<Spot>>& spots() const { return spots_; }
  bool same_ground(const NavMap& o) const;  // two files of one map
  // Walking route a -> b (waypoints xyz, ending at b's snapped point). Only on foot: false when
  // b is not on a's walkable part.
  // shut: places to keep out of (closed gates).
  bool walk_route(const float* a, const float* b, std::vector<float>& out, const std::vector<NavShut>* shut = nullptr);
  // The same with climbs, drops and jumps (the game's freerun links). jump: one flag per waypoint, 1 = get
  // there by freerunning from the one before it. False when b can't be reached that way either.
  bool climb_route(const float* a, const float* b, std::vector<float>& out, std::vector<uint8_t>& jump,
                   const std::vector<NavShut>* shut = nullptr);
  // On foot and over the ways between levels (hops), which the search takes for `cost` times as long as they are: any
  // level to any other. hop: for each waypoint the hop that leads to it (an index of graph()->hops) or -1.
  bool level_route(const float* a, const float* b, std::vector<float>& out, std::vector<int>& hop, float cost,
                   const std::vector<NavShut>* shut = nullptr);
  bool levels() const { return g_ && !g_->hops.empty(); }
  // Whether a wall, floor or anything else solid is between two points. Never, when the map came without its solids.
  // normal: which way the nearest one's surface faces.
  bool blocked(const float* a, const float* b, float* normal = nullptr) const { return solids_ && solids_->hit(a, b, nullptr, normal); }
  bool solids_known() const { return solids_ != nullptr; }
  // For the map in play: its roofs, the ways to them, and its solids from the .walls file beside it. They take too much
  // room to have those of every map: load() leaves them out, and use(false) lets go of them again.
  void use(bool on);
  // Snap a point to the mesh: the triangle centre nearest (x, y, z) within `radius`, any part
  // that allows walking. -1 if none.
  int locate(float x, float y, float z, float radius) const;
  // Height of the ground at (x, y) nearest to z, within maxdz. False when no triangle is there.
  bool height(float x, float y, float z, float maxdz, float* out) const;
  // The same, but only the ground of the game's own navmesh, where people are expected: not the roofs we added.
  bool street(float x, float y, float z, float maxdz) const;
  // (x, y) itself when it is on the main walkable part, else the centre of the part's nearest
  // triangle; height counts little, so
  // a player on a roof maps to the street below. False if the map is empty.
  bool nearest_main(float x, float y, float z, float* out) const;
  // Standing on the main walkable part, not above or below it.
  bool on_main(float x, float y, float z) const;
  // Only this part is in play from now on: random points and routes stay in it. An area not known = the whole map.
  void limit(const PlayArea& area);
  // The part Deathmatch is played on, when the map file tells: from its spawn points up to its invisible walls.
  // A map can hold the walls of several such parts; without spawn points it is the one around `seen`, where a player stands.
  bool limit_deathmatch(const float* seen = nullptr);
  // The part every other mode is played on: from where a player stands up to the ordinary invisible walls.
  bool limit_ordinary(const float* seen);
  const std::vector<NavShut>& limits() const { return limits_; }  // those walls; none unless limited to them
  // Whether this place is in the part in play, and not right at its edge.
  bool playable(float x, float y, float z) const;
  bool outside(const float* p) const;                  // on ground that isn't in play
  bool leaves(const float* a, const float* b) const;  // from the part in play to outside of it
  size_t in_play() const;  // triangles; all of them without a limit
  // A random walkable triangle centre (of the main part), not right at a wall; false if the map is empty.
  bool random_point(uint32_t& seed, float* out, bool roofs = false) const;  // roofs: anywhere a climb leads to
  // The upper end of a way up of 2 m or more that starts within `reach` of (x, y). False if there is none.
  bool random_roof(uint32_t& seed, float x, float y, float reach, float* out) const;
  int walk_part(int tri) const { return tri >= 0 && tri < (int)wcomp_.size() ? wcomp_[tri] : -1; }

 private:
  std::string read(bool all);  // the file, without the roofs unless `all`
  std::unique_ptr<NavGraph> g_;
  std::unique_ptr<Solids> solids_;
  bool more_ = false;  // it has a .walls file, and with that perhaps roofs
  NavAStar w_;
  std::vector<int> wcomp_;  // walk-only connected part per triangle (walk + seam links)
  int main_walk_ = -1;
  uint32_t world_ = 0;
  int things_ = 0;  // chase breakers and hay
  std::vector<Hay> hay_;
  std::map<std::string, std::vector<Hay>> marks_;
  std::map<std::string, std::vector<NavShut>> walls_;  // invisible ones of the modes that use a part of the map
  bool fill(const std::vector<NavShut>& walls, const std::vector<Hay>& from, const float* seen, size_t most);
  std::map<uint32_t, SpawnPlace> spawns_;
  std::vector<NavShut> limits_;
  std::map<std::string, std::vector<Spot>> spots_;
  std::string path_;
};

// The map the bots use now. With several maps loaded (a folder of dumps) it is the one whose
// navmesh lies under the host's player (nav_select).
NavMap& nav_map();
// Loads one dump file, or every *.txt dump in a folder. Returns how many maps loaded.
int nav_load(const std::string& file_or_folder);
// Makes the map the match is on current, going by a player's place (x, y, z): of the maps with ground
// there, first the one the host's game named (nav_set_world), then the one of the match's map id, then the
// current one. False if none fits. The game goes on to another map after a match, so it is asked again and
// again during a match: the map changes when the game names another one, or when the player has been on another
// map's ground far more often (now = milliseconds).
bool nav_select(float x, float y, float z, uint64_t now);
// The same without a player's place, for a match without bots: only the map the host's game named. False if it
// named none, or one we don't have.
bool nav_select_named();
// Goes up whenever another map becomes the current one.
uint32_t nav_changes();
// The world id the host's game gave for its map (with its chase breakers).
void nav_set_world(uint32_t world);
// A chase breaker of this match, by its id in the host's messages: the map files say which map it stands on. Known before
// the game names the map, which took 40 s in a second match, with the bots on another map until then.
void nav_saw_breaker(uint32_t id);
// The match's map id (session setting 101, e.g. 1292044030 = Knights Hospital). A dump has that id when its
// file name starts with it, or <folder>/maps.txt has "<id> <file>". The game can leave the id of the match
// before in there, so it only counts where the players' places fit.
void nav_set_match_map(uint32_t map_id);
// The host goes on to its next match, on a map not known yet.
void nav_new_match();
// Whether the game has named this match's map, or never names any (no client of ours).
bool nav_named();
// "name (n triangles)" per loaded map, current first.
std::string nav_list();

}  // namespace acr::bots
