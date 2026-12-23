// Navmesh for network bots: the game's own navmesh triangles, read from a dump the client
// console writes (`nav dump <file>` in a match), turned into a route graph (navgraph.h).
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "bots/navgraph.h"

namespace acr::bots {

class NavMap {
 public:
  // Reads a `nav dump` file. False (and a log line) when it can't.
  bool load(const std::string& path);
  bool loaded() const { return g_ != nullptr; }
  bool has_ground(float x, float y, float z) const;
  const NavGraph* graph() const { return g_.get(); }
  const std::string& path() const { return path_; }
  uint32_t map_id = 0;
  // The name its other files go by (learned climbs): the file name, or that of a dump it took the place of.
  std::string name;
  // Read from the game's own files (bot nav import): then the map's hiding spots are known too.
  bool imported() const { return world_ != 0; }
  // Hay a character jumps into at its very place. Not the stores: their hay lies somewhere inside.
  struct Hay {
    uint32_t id;
    float x, y, z;
  };
  const std::vector<Hay>& hay() const { return hay_; }
  bool same_ground(const NavMap& o) const;  // two files of one map
  // Walking route a -> b (waypoints xyz, ending at b's snapped point). Only on foot: false when
  // b is not on a's walkable part.
  // shut: places to keep out of (closed gates).
  bool walk_route(const float* a, const float* b, std::vector<float>& out, const std::vector<NavShut>* shut = nullptr);
  // The same with climbs, drops and jumps (the game's freerun links). jump: one flag per waypoint, 1 = get
  // there by freerunning from the one before it. False when b can't be reached that way either.
  bool climb_route(const float* a, const float* b, std::vector<float>& out, std::vector<uint8_t>& jump,
                   const std::vector<NavShut>* shut = nullptr);
  // Snap a point to the mesh: the triangle centre nearest (x, y, z) within `radius`, any part
  // that allows walking. -1 if none.
  int locate(float x, float y, float z, float radius) const;
  // Height of the ground at (x, y) nearest to z, within maxdz. False when no triangle is there.
  bool height(float x, float y, float z, float maxdz, float* out) const;
  // (x, y) itself when it is on the main walkable part, else the centre of the part's nearest
  // triangle; height counts little, so
  // a player on a roof maps to the street below. False if the map is empty.
  bool nearest_main(float x, float y, float z, float* out) const;
  // Standing on the main walkable part, not above or below it.
  bool on_main(float x, float y, float z) const;
  // A random walkable triangle centre (of the main part), not right at a wall; false if the map is empty.
  bool random_point(uint32_t& seed, float* out, bool roofs = false) const;  // roofs: anywhere a climb leads to
  int walk_part(int tri) const { return tri >= 0 && tri < (int)wcomp_.size() ? wcomp_[tri] : -1; }

 private:
  std::unique_ptr<NavGraph> g_;
  NavAStar w_;
  std::vector<int> wcomp_;  // walk-only connected part per triangle (walk + seam links)
  int main_walk_ = -1;
  uint32_t world_ = 0;
  std::vector<Hay> hay_;
  std::string path_;
};

// The map the bots use now. With several maps loaded (a folder of dumps) it is the one whose
// navmesh lies under the host's player (nav_select).
NavMap& nav_map();
// Loads one dump file, or every *.txt dump in a folder. Returns how many maps loaded.
int nav_load(const std::string& file_or_folder);
// Makes the map with ground under (x, y, z) current; true if one has (or the current one does).
bool nav_select(float x, float y, float z);
// The current map carries the match's map id, so no position check is needed.
bool nav_match_known();
// The match's map id (session setting 101, e.g. 1292044030 = Knights Hospital). Picks the dump
// with that id at once: its file name starts with the id, or <folder>/maps.txt has "<id> <file>".
// A dump picked by position while the id is unknown gets the id written to maps.txt.
void nav_set_match_map(uint32_t map_id);
// "name (n triangles)" per loaded map, current first.
std::string nav_list();

}  // namespace acr::bots
