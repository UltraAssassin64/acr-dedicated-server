#include "bots/learned.h"

#include <cstdio>

namespace acr::bots {

namespace {
struct File {
  const unsigned char* data;
  size_t size;
};
// Written by cmake/acr_core_sources.cmake: a byte array per file and `kFiles`, a list of them.
#include "bots_learned.inc"
}  // namespace

std::string learned_before(uint32_t world) {
  char head[24];
  std::snprintf(head, sizeof head, "world %08x\n", (unsigned)world);
  for (auto& f : kFiles) {
    std::string text(reinterpret_cast<const char*>(f.data), f.size);
    if (world && text.compare(0, 15, head) == 0) return text;
  }
  return "";
}

}  // namespace acr::bots
