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
  const NavGraph* graph() const { return g_.get(); }
  const std::string& path() const { return path_; }
  // Walking route a -> b (waypoints xyz, ending at b's snapped point). Only on foot: false when
  // b is not on a's walkable part.
  bool walk_route(const float* a, const float* b, std::vector<float>& out);
  // Snap a point to the mesh: the triangle centre nearest (x, y, z) within `radius`, any part
  // that allows walking. -1 if none.
  int locate(float x, float y, float z, float radius) const;
  // A random walkable triangle centre (of the main part); false if the map is empty.
  bool random_point(uint32_t& seed, float* out) const;
  int walk_part(int tri) const { return tri >= 0 && tri < (int)wcomp_.size() ? wcomp_[tri] : -1; }

 private:
  std::unique_ptr<NavGraph> g_;
  NavAStar w_;
  std::vector<int> wcomp_;  // walk-only connected part per triangle (walk + seam links)
  int main_walk_ = -1;
  std::string path_;
};

// The map all bots of this server use (one at a time).
NavMap& nav_map();

}  // namespace acr::bots
