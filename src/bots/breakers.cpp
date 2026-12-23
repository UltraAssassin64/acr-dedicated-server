#include "bots/breakers.h"

#include <cmath>
#include <cstdio>
#include <deque>
#include <sstream>

namespace acr::bots {
namespace {

uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }
// A u32 that starts `shift` bits into p (bits run from the top of each byte; the bytes are little endian).
uint32_t le32_at_bit(const uint8_t* p, int shift) {
  uint8_t b[4];
  for (int i = 0; i < 4; i++) b[i] = uint8_t(p[i] << shift | p[i + 1] >> (8 - shift));
  return le32(b);
}
void put(std::vector<uint8_t>& o, uint32_t v) {
  for (int i = 0; i < 4; i++) o.push_back(uint8_t(v >> (8 * i)));
}

std::deque<Breaker>& known() {
  static std::deque<Breaker> list;
  return list;
}

}  // namespace

bool read_trigger(const std::vector<uint8_t>& a, Trigger& t) {
  if (a.size() != 21 || !(a[16] & 0x80)) return false;
  t = {le32(&a[0]), le32(&a[4]), le32(&a[8]), le32(&a[12]), le32_at_bit(&a[16], 1)};
  return true;
}

std::vector<uint8_t> trigger_args(const Trigger& t) {
  std::vector<uint8_t> a, who;
  for (uint32_t v : {t.station, t.step, t.world, t.id}) put(a, v);
  put(who, t.player);
  uint8_t carry = 0x80;  // the reference starts with a 1 bit: a handle follows
  for (uint8_t b : who) a.push_back(uint8_t(carry | b >> 1)), carry = uint8_t(b << 7);
  a.push_back(carry);
  return a;
}

uint32_t created_breaker(const std::vector<uint8_t>& m) {
  // {u8 18, u32 object, u32 master, 4 bytes, two 1 bits, u32 id, 0 bits}
  if (m.size() < 18 || (m[13] & 0xc0) != 0xc0) return 0;
  return le32_at_bit(&m[13], 2);
}

Breaker* find_breaker(uint32_t id) {
  for (auto& b : known())
    if (id && b.id == id) return &b;
  return nullptr;
}

void learn_breaker(const Breaker& b) {
  if (Breaker* old = find_breaker(b.id)) {
    if (b.world) old->world = b.world;
    if (b.h > 0) old->x = b.x, old->y = b.y, old->z = b.z, old->h = b.h, std::copy(b.wall, b.wall + 4, old->wall);
    return;
  }
  known().push_back(b);
  if (known().size() > 4096) known().pop_front();
}

int learn_breakers(uint32_t world, const std::string& list) {
  std::istringstream in(list);
  std::vector<Breaker> read;
  for (std::string one; std::getline(in, one, ';');) {
    Breaker b;
    b.world = world;
    char extra;
    if (std::sscanf(one.c_str(), "%x,%f,%f,%f%c", &b.id, &b.x, &b.y, &b.z, &extra) != 4 || !b.id ||
        !(std::fabs(b.x) < 5000 && std::fabs(b.y) < 5000 && std::fabs(b.z) < 5000) || read.size() >= 128)
      return -1;
    read.push_back(b);
  }
  for (auto& b : read) {
    if (Breaker* old = find_breaker(b.id); old && old->h <= 0) old->x = b.x, old->y = b.y, old->z = b.z;  // better than what we learned
    learn_breaker(b);
  }
  return int(read.size());
}

}  // namespace acr::bots
