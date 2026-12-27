#pragma once
// Where the walking civilians are. The host tells it for each of its NetGenericNPC objects (class 24), in ds 1 and
// inside the message that creates one: 6 bits 100111, u8 speed (x 40 m/s), s16 x, s16 y (cm). No height. A walking
// one gets a new place about every 2.2 s, which lies some 1.5 m ahead of it.
#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

namespace acr::bots {

struct Passer {
  float x = 0, y = 0, vx = 0, vy = 0;  // now, and metres per second
};

// The group of civilians somebody belongs to, as one u32 of the game's m_BlendData: a civilian tells it in ds2 (6 bits 100110,
// 6 bits its place in the group, u32), a player who blends with the group repeats it (6 bits 100100, u32, 1 bit blended).
bool read_npc_group(const uint8_t* d, size_t n, uint32_t* group);
std::vector<uint8_t> blend_update(uint32_t group, bool blended);

// Its counterpart, for a civilian that is ours for a while.
std::vector<uint8_t> npc_place(float x, float y, float speed);
bool read_npc_place(const uint8_t* d, size_t n, float* x, float* y, float* speed);

class Crowd {
 public:
  void on_place(uint32_t npc, const uint8_t* d, size_t n, uint64_t now, bool created);
  void on_group(uint32_t npc, uint32_t group) { all_[npc].group = group; }
  void on_gone(uint32_t npc) { all_.erase(npc); }
  void clear() { all_.clear(); }
  size_t size() const { return all_.size(); }
  // Where one of them is. False = never told.
  bool find(uint32_t npc, uint64_t now, Passer* out) const;
  // What was last told of it: the place it walks to, how fast (m/s), which way (0, 0 = not known) and when.
  struct Told {
    float x, y, speed, dx, dy;
    uint64_t at;
  };
  bool told(uint32_t npc, Told* out) const;
  // The nearest one within r metres of (x, y); 0 = none.
  uint32_t nearest(float x, float y, float r, uint64_t now) const;
  // Those within r metres of (x, y).
  std::vector<Passer> near_to(float x, float y, float r, uint64_t now) const;

  // Three or more who stand or walk together, with somebody within r metres of (x, y).
  struct Group {
    float x = 0, y = 0, vx = 0, vy = 0;  // the middle, and how it moves
    std::vector<Passer> who;
  };
  // The group of the nearest one within r metres of (x, y), if another of its members is about as well. 0 = none.
  uint32_t group_at(float x, float y, float r, uint64_t now) const;
  std::vector<Group> groups(float x, float y, float r, uint64_t now) const;

 private:
  struct One {
    float x = 0, y = 0, speed = 0, dx = 0, dy = 0;
    uint64_t at = 0;
    uint32_t group = 0;
  };
  static Passer guess(const One& o, uint64_t now);
  std::map<uint32_t, One> all_;
};

// The first of `who` that somebody on the way `way` (x, y, z per point, from `me`, at `pace` m/s) would walk into
// within `look` metres. False when the way is clear. at: metres along the way; hit: where that one is by then.
struct Bump {
  float at = 0, x = 0, y = 0;    // the place on the way
  float ux = 1, uy = 0;          // the way's direction there
  Passer hit;
};
constexpr float kPassRoom = 0.75f;  // between the middles of two people passing
bool first_bump(const float* me, const float* way, size_t points, float pace, float look, const std::vector<Passer>& who, Bump* out);

}  // namespace acr::bots
