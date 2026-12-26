#pragma once
// Reads a map out of the game's own files (multi/DataPC_*.forge), so nobody has to dump each navmesh in a match.
//
// The file is a row of chunks: magic 33aafb5799fa0410, u16 1, u8 2 (LZO2A), u16, u16, u16 count, count x {u16
// size, u16 packed size}, then per block u32 checksum + data (as is when both sizes are equal). Chunks come in
// pairs: an index {u16 count, count x {u32 id, u32 size, u16}} and the objects it lists, each {u32 class id =
// crc32 of the class name, u32 size, u32 name length, name, data}.
#include <functional>
#include <string>
#include <vector>

#include "bots/solid.h"

namespace acr::bots {

struct ForgeMap {
  std::string world;  // the World object's name; empty = this file is no map
  int triangles = 0, meshes = 0, links = 0, breakers = 0, walls = 0, hay = 0;
  std::string dump;   // what `nav dump` writes, plus "world", "breaker" and "hay" lines with id, x y z and name;
                     // breakers also with the closed gate: x y of both ends and its height
  std::string solids; // what Solids reads: the shapes the game collides with, and where each stands
  std::vector<std::string> bounds;  // the invisible walls around the map, each as such a text of its own
  std::vector<Hold> holds;       // the edges characters hold on to
  std::vector<NavPlace> places;  // and the objects these belong to
  std::vector<RopeLift> lifts;
  std::vector<HayPlace> beams, hays;  // for leaps of faith: where they start and end
  std::vector<HayPlace> lanterns;     // at the corners of buildings
  std::vector<HayPlace> poles;        // to swing on
  std::vector<HayPlace> ropes;        // between roofs, along their second axis
  int shapes = 0, placed = 0, roofs = 0;
};

// False when the file can't be read or isn't a forge file.
bool forge_read(const std::string& path, ForgeMap* out);

// Writes <dir>/<map>.txt and <map>.walls for a forge file, or for every map in a folder of them (DataPC_ACFE_Rhodes.forge ->
// ACFE_Rhodes.txt). Returns how many maps it wrote. Takes about half a second per map: call it off the
// server's own thread. missing: only maps that <dir> doesn't have yet. `wrote` gets each finished file and returns false to stop there.
int forge_import(const std::string& file_or_folder, const std::string& dir,
                 const std::function<bool(const std::string& file)>& wrote = nullptr, bool missing = false);
// Whether forge_import with `missing` would have something to do. Quick.
bool forge_missing(const std::string& folder, const std::string& dir);

}  // namespace acr::bots
