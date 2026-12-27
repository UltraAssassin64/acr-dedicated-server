#pragma once
// What stands on a map: the walls, floors and roofs the game itself collides with, read from its files (forge.h).
// The navmesh only says where one can walk. This says what is in the way of a look, a step or a climb, and with
// both together where one level of a map leads to another.
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "bots/navgraph.h"
#include "bots/parkour.h"

namespace acr::bots {

class Solids {
 public:
  // Reads a .walls file: lines "shape <number> <name> <corners> <triangles> <x y z in cm>... <corner numbers>..." and
  // "solid <shape> <12 numbers: the first three rows of its matrix and its place>".
  bool load(const std::string& file);
  bool parse(const std::string& text);
  bool empty() const { return put_.empty(); }
  size_t size() const { return put_.size(); }
  // Whether something is between a and b. at: how far along (0 to 1) the nearest thing is, normal: which way its
  // surface faces, towards a.
  bool hit(const float* a, const float* b, float* at = nullptr, float* normal = nullptr) const;
  // Calls f with every triangle in the world's axes (9 numbers).
  void each_triangle(const std::function<void(const float*)>& f) const;

 private:
  struct Shape {
    std::vector<float> tri;  // 9 numbers each
    std::array<float, 6> box{};
  };
  struct Put {
    int shape;
    float m[12];
    std::array<float, 6> box;
  };
  std::vector<Shape> shapes_;
  std::vector<Put> put_;
  static constexpr float kCell = 8;
  float x0_ = 0, y0_ = 0;
  int w_ = 0, h_ = 0;
  std::vector<int> ofs_, in_;  // grid cell -> what stands in it
};

// An edge that characters can hold on to.
struct Hold {
  float a[3] = {}, b[3] = {};  // its ends
  float out[2] = {};           // away from the wall
  int place = -1;              // the object it belongs to
};

// The ground the game's navmesh leaves out, which is nearly every roof: triangles (9 numbers each) over whatever is
// flat enough to stand on, with headroom and away from walls. The map is cut into squares, and each square has a
// list of heights.
std::vector<float> find_roofs(const NavGraph& g, const Solids& s, const std::vector<HayPlace>& ropes = {}, const std::vector<Hold>& holds = {},
                              const std::vector<NavPlace>& places = {});

// Every place where one level of the map leads to another: low steps, walls one can run up, ledges to drop from,
// gaps to jump, and higher walls with something to hold on to all the way. Only where the solids leave room for it.
std::vector<NavHop> find_hops(const NavGraph& g, const Solids& s, const std::vector<Hold>& holds = {}, float drop = kFallMost);

// A lift: a rope that pulls whoever cuts its counterweight loose up onto a roof.
struct RopeLift {
  uint32_t id = 0;
  float at[3] = {}, x[2] = {};  // its place on the ground and its first axis
  float up = 8;                 // metres: 8, 12 or 16
};

// The ways up with lifts, from each open side of their foot.
std::vector<NavHop> find_lifts(const NavGraph& g, const Solids& s, const std::vector<RopeLift>& lifts);

// Leaps of faith: from the roof at the root of each beam into the hay ahead of it, and out of that onto the street.
std::vector<NavHop> find_leaps(const NavGraph& g, const Solids& s, const std::vector<HayPlace>& beams, const std::vector<HayPlace>& hays);

// Corner lanterns: from a place near a beam onto it, round the corner to the next beam and off that, or straight on.
std::vector<NavHop> find_lanterns(const NavGraph& g, const Solids& s, const std::vector<HayPlace>& lanterns, const std::vector<Hold>& holds);

// Swing poles: from a place to jump at one, and with a swing to a place on its other side.
std::vector<NavHop> find_poles(const NavGraph& g, const Solids& s, const std::vector<HayPlace>& poles);

// Ropes between two roofs, both ways.
std::vector<NavHop> find_ropes(const NavGraph& g, const Solids& s, const std::vector<HayPlace>& ropes, const std::vector<Hold>& holds,
                               const std::vector<NavPlace>& places);

// Per triangle, whether one gets there from the largest part of the map, on foot and over the hops.
std::vector<bool> nav_reached(const NavGraph& g, const std::vector<NavHop>& hops);

}  // namespace acr::bots
