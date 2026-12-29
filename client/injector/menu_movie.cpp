// Adds the page compiled from client/menu/levels.as to the game's main menu movie. The movie is a plain
// Flash file with its own signature: "UEF", u8 version, u32 size, frame size and rate, then tags
// {u16 type << 6 | size, u32 size if the short one is 63}.
#include <algorithm>
#include <cstring>
#include "menu_page.h"

namespace acrc {
namespace {

const uint8_t kPage[] = {
#include "menu_page.inc"
};
const char kClass[] = "__Packages.Menu.GamePages.feAcrLevels";
// Only the main menu movie has this class; our page borrows its layout.
const char kNeeds[] = "__Packages.Menu.GamePages.feGraphicsOptions";

const unsigned kShowFrame = 1, kDefineSprite = 39, kExportAssets = 56, kDoInitAction = 59;

uint32_t rd(const uint8_t* p, unsigned n) {
  uint32_t v = 0;
  for (unsigned i = 0; i < n; ++i) v |= uint32_t(p[i]) << (8 * i);
  return v;
}
void put(std::vector<uint8_t>& o, uint32_t v, unsigned n) {
  for (unsigned i = 0; i < n; ++i) o.push_back(uint8_t(v >> (8 * i)));
}
void put_tag(std::vector<uint8_t>& o, unsigned type, const std::vector<uint8_t>& body) {
  put(o, type << 6 | 63, 2);
  put(o, uint32_t(body.size()), 4);
  o.insert(o.end(), body.begin(), body.end());
}

}  // namespace

bool menu_page_add(const uint8_t* m, uint32_t size, std::vector<uint8_t>& out) {
  if (size < 32 || memcmp(m, "UEF\x08", 4) != 0 || rd(m + 4, 4) != size) return false;
  uint32_t at = 8 + (5 + 4 * (m[8] >> 3) + 7) / 8 + 4;  // frame size (bit-packed), u16 rate, u16 frames
  uint32_t insert = 0, highest = 0;
  bool found = false;
  while (at + 2 <= size && !insert) {
    uint32_t start = at, head = rd(m + at, 2), n = head & 63;
    unsigned type = head >> 6;
    at += 2;
    if (n == 63) {
      if (at + 4 > size) return false;
      n = rd(m + at, 4);
      at += 4;
    }
    if (n > size - at) return false;
    if (type == kDefineSprite && n >= 2) highest = std::max(highest, rd(m + at, 2));
    if (type == kExportAssets && n >= 4 + sizeof kNeeds && memcmp(m + at + 4, kNeeds, sizeof kNeeds) == 0) found = true;
    if (type == kExportAssets && n >= 4 + sizeof kClass && memcmp(m + at + 4, kClass, sizeof kClass) == 0) return false;
    if (type == kShowFrame) insert = start;  // the first frame's classes end here
    at += n;
  }
  if (!found || !insert) return false;
  // Other tags define ids as well; stay well above all of them.
  const uint32_t id = highest + 1000;
  std::vector<uint8_t> tags, body;
  put(body, id, 2);
  put(body, 0, 4);  // no frames, end
  put_tag(tags, kDefineSprite, body);
  body.clear();
  put(body, 1, 2);
  put(body, id, 2);
  body.insert(body.end(), kClass, kClass + sizeof kClass);
  put_tag(tags, kExportAssets, body);
  body.clear();
  put(body, id, 2);
  body.insert(body.end(), kPage, kPage + sizeof kPage);
  put_tag(tags, kDoInitAction, body);
  out.assign(m, m + insert);
  out.insert(out.end(), tags.begin(), tags.end());
  out.insert(out.end(), m + insert, m + size);
  uint32_t total = uint32_t(out.size());
  for (unsigned i = 0; i < 4; ++i) out[4 + i] = uint8_t(total >> (8 * i));
  return true;
}

}  // namespace acrc
