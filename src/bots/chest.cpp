#include "bots/chest.h"

namespace acr::bots {

// `n` bytes, low byte first, from any bit on.
static uint32_t at_bit(const std::vector<uint8_t>& d, size_t bit, size_t n) {
  uint32_t v = 0;
  for (size_t k = 0; k < 8 * n; k++, bit++) v |= uint32_t((d[bit / 8] >> (7 - bit % 8)) & 1) << (8 * (k / 8) + 7 - k % 8);
  return v;
}

// Three signed 16-bit numbers in centimetres.
static bool read_place(const std::vector<uint8_t>& d, size_t bit, Chest* c) {
  if (bit + 48 > d.size() * 8) return false;
  for (size_t i = 0; i < 3; i++) c->at[i] = float(int16_t(at_bit(d, bit + 16 * i, 2))) / 100;
  return true;
}

bool read_chest_create(const std::vector<uint8_t>& data, Chest* out) {
  Chest c;
  if (data.size() < 9 || data[0] != 0xc0 || !read_place(data, 20, &c)) return false;
  c.open = (data[2] >> 4) == 3;
  *out = c;
  return true;
}

bool read_chest(const std::vector<uint8_t>& d, Chest* c) {
  if (d.size() < 3) return false;
  switch (d[0] >> 4) {
    case 0xa:  // its place
      return read_place(d, 4, c);
    case 0xb: {  // who is at it: u16 length, u8 count, the players
      if (d.size() < 4) return false;
      size_t n = at_bit(d, 20, 1);
      if (n > 8 || at_bit(d, 4, 2) != 1 + 4 * n || 28 + 32 * n > d.size() * 8) return false;
      c->thieves.clear();
      for (size_t i = 0; i < n; i++) c->thieves.push_back(at_bit(d, 28 + 32 * i, 4));
      return true;
    }
    case 0xc:  // emptied, or put up at a new place
      c->open = (d[2] >> 4) == 3;
      if (c->open) return read_place(d, 20, c);
      c->thieves.clear();
      return true;
  }
  return false;
}

int choose_chest(const std::vector<float>& metres, const std::vector<int>& mates, int now) {
  int best = -1;
  float least = 1e9f;
  for (size_t i = 0; i < metres.size(); i++) {
    float cost = metres[i] + 25.0f * float(mates[i]) - (int(i) == now ? 15.0f : 0.0f);
    if (cost < least) least = cost, best = int(i);
  }
  return best;
}

}  // namespace acr::bots
