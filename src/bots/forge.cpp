#include "bots/forge.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <new>
#include <set>
#include <sstream>
#include <vector>

#include "bots/nav.h"
#include "bots/solid.h"
#include "core/log.h"
#include "core/lzo.h"

namespace acr::bots {

namespace {

const uint8_t kMagic[8] = {0x33, 0xaa, 0xfb, 0x57, 0x99, 0xfa, 0x04, 0x10};
constexpr uint32_t kWorld = 0xfbb63e47, kEntityGroup = 0x3f742d26, kChaseBreaker = 0x1f090e42, kNavManager = 0x0b4ce0e0,
                   kNavMesh = 0x5c7b52be, kNavTriangle = 0xcdd1ec12, kNavTriangleRef = 0x309f5132,
                   kNavMetaLink = 0x663f702d, kMeshShape = 0xb22b3e61, kEntity = 0x0984415e, kGuidance = 0x55af1c3e,
                   kGuidanceEdge = 0x344fa659;

// Little-endian reads that never leave the data: past the end they give 0 and ok turns false.
struct Reader {
  const std::string& b;
  size_t p = 0;
  bool ok = true;
  bool has(size_t n) { return ok = ok && n <= b.size() && p <= b.size() - n; }
  uint32_t u32() { return get(4); }
  uint32_t u16() { return get(2); }
  float f32() {
    uint32_t v = u32();
    float f;
    std::memcpy(&f, &v, 4);
    return f;
  }
  uint32_t get(int n) {
    if (!has(size_t(n))) return 0;
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v |= uint32_t(uint8_t(b[p++])) << (8 * i);
    return v;
  }
};

size_t find_u32(const std::string& b, uint32_t v, size_t from) {
  char k[4] = {char(v), char(v >> 8), char(v >> 16), char(v >> 24)};
  return b.find(k, from, 4);
}

// The file a few megabytes at a time: a map has 60 MB and more, and the game's own process, where the offline
// server runs, is short of address space.
struct File {
  std::ifstream f;
  std::string d;
  size_t p = 0;  // read up to here
  // Drops what was read and gets the next part. False at the end of the file.
  bool more() {
    d.erase(0, p), p = 0;
    size_t had = d.size(), part = 4u << 20;
    d.resize(had + part);
    f.read(&d[had], (std::streamsize)part);
    d.resize(had + (size_t)f.gcount());
    return d.size() > had;
  }
};

// The next chunk, unpacked. False at the end of the file.
bool next_chunk(File& in, std::string& out) {
  for (;;) {
    out.clear();
    size_t at = in.d.find(reinterpret_cast<const char*>(kMagic), in.p, 8);
    if (at == std::string::npos) {
      in.p = std::max(in.p, in.d.size() - std::min<size_t>(in.d.size(), 7));  // a magic may be cut in two
      if (!in.more()) return false;
      continue;
    }
    in.p = at;
    Reader r{in.d, at + 8};
    r.u16();
    bool lzo = r.get(1) == 2, good = true;
    r.u32();
    std::vector<std::pair<uint32_t, uint32_t>> blocks(r.u16());
    for (auto& [size, packed] : blocks) size = r.u16(), packed = r.u16();
    size_t total = 4 * blocks.size();
    for (auto& [size, packed] : blocks) total += packed;
    if (!r.has(total)) {
      if (in.more()) continue;
      in.p += 8;  // cut off
      return true;
    }
    for (auto& [size, packed] : blocks) {
      r.u32();
      if (size == packed) out.append(in.d, r.p, packed);
      else if (!lzo || !lzo2a(reinterpret_cast<const uint8_t*>(in.d.data()) + r.p, packed, size, out)) good = false;
      if (!good) break;
      r.p += packed;
    }
    if (!good) out.clear();
    in.p = good ? r.p : at + 8;
    return true;
  }
}

void put(std::string& s, const char* fmt, double x, double y, double z) {
  char b[96];
  std::snprintf(b, sizeof b, fmt, x, y, z);
  s += b;
}

// {u32 count, vertices of 4 floats}, {u32 count, triangles {u32 0, u32 class, u16 own number, 3 x u16 neighbour,
// 4 x u8 = numbers of references, the references as u16}}, {u32 count, u16 vertex numbers}.
bool read_mesh(Reader& r, int number, ForgeMap& m) {
  std::string s = "mesh " + std::to_string(number) + "\n";
  uint32_t vertices = r.u32();
  if (!r.has(size_t(vertices) * 16)) return false;
  for (uint32_t i = 0; i < vertices; i++) {
    float x = r.f32(), y = r.f32(), z = r.f32();
    r.f32();
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    put(s, "v %.3f %.3f %.3f\n", x, y, z);
  }
  uint32_t triangles = r.u32();
  for (uint32_t i = 0; i < triangles; i++) {
    if (r.u32() != 0 || r.u32() != kNavTriangle || r.u16() != i) return false;
    r.u32(), r.u16();
    uint32_t refs = r.get(1) + r.get(1) + r.get(1) + r.get(1);
    if (!r.has(refs * 2)) return false;
    r.p += refs * 2;
    s += "t\n";
  }
  uint32_t corners = r.u32();
  if (corners != triangles * 3 || !r.has(size_t(corners) * 2)) return false;
  s += "i";
  for (uint32_t i = 0; i < corners; i++) {
    uint32_t v = r.u16();
    if (v >= vertices) return false;
    s += " " + std::to_string(v);
  }
  m.dump += s + "\n";
  m.meshes++;
  m.triangles += int(triangles);
  return true;
}

// {..., u32 meshes at 16, ...}, then u32 own id, u32 class, u32 meshes, the meshes, the links.
bool read_manager(const std::string& name, uint32_t id, const std::string& b, ForgeMap& m) {
  auto dash = name.rfind('_');
  Reader head{b, 16};
  uint32_t meshes = head.u32();
  size_t at = 0;
  while ((at = find_u32(b, id, at)) != std::string::npos && find_u32(b, kNavManager, at) != at + 4) at++;
  if (!head.ok || at == std::string::npos || dash == std::string::npos) return false;
  m.dump += "mgr 0 id " + std::to_string(std::atoi(name.c_str() + dash + 1)) + "\n";
  Reader r{b, at + 8};
  if (r.u32() != meshes) return false;
  for (uint32_t i = 0; i < meshes; i++) {
    // Behind a mesh come its bounds and an octree; the next one starts at its class id.
    do {
      r.p = find_u32(b, kNavMesh, r.p);
      if (r.p == std::string::npos) return false;
      r.p += 4;
      Reader mesh = r;
      if (read_mesh(mesh, int(i), m)) {
        r.p = mesh.p;
        break;
      }
      r.ok = true;
    } while (true);
  }
  // A link lists the triangles it joins: {u32 0, u32 class, u16 triangle, u16 mesh, u16 manager}.
  int n = 0;
  for (size_t p = find_u32(b, kNavMetaLink, r.p); p != std::string::npos; n++) {
    size_t end = find_u32(b, kNavMetaLink, p + 4);
    std::string refs;
    for (size_t q = find_u32(b, kNavTriangleRef, p); q != std::string::npos && q < end; q = find_u32(b, kNavTriangleRef, q + 4)) {
      if (q + 10 > b.size()) break;
      char h[4];
      for (size_t k = q + 4; k < q + 10; k++) std::snprintf(h, sizeof h, "%02x", uint8_t(b[k])), refs += h;
    }
    m.dump += "link " + std::to_string(n) + " 0 e8 " + refs + "\n";
    m.links++;
    p = end;
  }
  return true;
}

// The part of a chase breaker that stops people while it is closed: a plane 3 m wide and 3.6 m high, in its own object.
// That object's matrix (its place in the world) comes 0x108 bytes before the box around the plane; the plane runs along
// the matrix's first axis, and the box is already turned with it.
bool read_wall(const std::string& b, float* wall, float* height) {
  auto f32 = [&](size_t at) {
    float v;
    std::memcpy(&v, b.data() + at, 4);
    return std::isfinite(v) ? v : 1e9f;
  };
  for (size_t at = 0x108; at + 24 <= b.size(); at++) {
    float z0 = f32(at + 8), z1 = f32(at + 20), dx = f32(at + 12) - f32(at), dy = f32(at + 16) - f32(at + 4), l = std::hypot(dx, dy);
    if (!(std::fabs(z0) < 0.1f && z1 > 2 && z1 < 8 && dx >= 0 && dy >= 0 && l > 1 && l < 8)) continue;
    size_t m = at - 0x108;
    float ux = f32(m), uy = f32(m + 4), x = f32(m + 48), y = f32(m + 52);
    if (std::fabs(ux * ux + uy * uy - 1) > 0.01f || f32(m + 60) != 1 || std::fabs(x) > 5000 || std::fabs(y) > 5000 ||
        std::fabs(std::fabs(ux) * l - dx) > 0.05f || std::fabs(std::fabs(uy) * l - dy) > 0.05f)
      continue;
    x += (f32(at) + f32(at + 12)) / 2, y += (f32(at + 4) + f32(at + 16)) / 2, l /= 2;
    wall[0] = x - ux * l, wall[1] = y - uy * l, wall[2] = x + ux * l, wall[3] = y + uy * l;
    *height = z1;
    return true;
  }
  return false;
}

// What a name says about an object made for parkour, null = nothing. The numbers are lengths: Rope_9m, Pole_2m.
const char* parkour_kind(const std::string& name) {
  std::string n = name;
  for (char& c : n) c = char(std::tolower(static_cast<unsigned char>(c)));
  for (const char* no : {"gfx", "plug", "stack", "chasebreaker"})
    if (n.find(no) != std::string::npos) return nullptr;
  static const char* const kinds[][2] = {{"cornerspinbeam", "lantern"}, {"beam_lof", "leap"}, {"pole_beam", "pole"},
                                         {"pole_2m", "pole"}, {"pole_6m", "pole"}, {"rope_9m", "rope"},
                                         {"rope_12m", "rope"}, {"rope_15m", "rope"}};
  for (auto& k : kinds)
    if (n.find(k[0]) != std::string::npos) return k[1];
  return nullptr;
}

// What the game modes put at fixed places, by name: "steal" = where the artifact of Steal the Artifact starts, "flag1" and
// "flag2" = the teams' artifacts in Artifact Assault, "chest" = the chests of Chest Capture. Every map spells them its own way:
// Hijack_Chest_01, HIJACK_Chest_02, HijackChest_01, Hijack_ChestSpawn_01; CTF_HOS_Flag_Team1, ctf_Flag_Team2, CTF_Flag_01.
const char* mode_place(std::string name) {
  for (char& c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
  auto has = [&](const char* w) { return name.find(w) != std::string::npos; };
  if (has("deathmatch")) return has("oob") ? "dmout" : has("spawn") ? "dmspawn" : nullptr;
  if (has("hijack")) return has("chest") ? "steal" : nullptr;
  if (has("ctf") && has("flag")) {
    size_t digit = name.find_last_of("0123456789");
    char team = digit == std::string::npos ? 0 : name[digit];
    return team == '1' ? "flag1" : team == '2' ? "flag2" : nullptr;
  }
  return name.rfind("chest_spawn", 0) == 0 ? "chest" : nullptr;
}

void read_mode_place(uint32_t cls, uint32_t id, const std::string& name, const std::string& b, ForgeMap& m) {
  const char* kind = mode_place(name);
  size_t at = kind ? find_u32(b, cls, 0) : std::string::npos;
  if (at == std::string::npos) return;
  Reader r{b, at + 4};
  float v[16];
  for (float& f : v) f = r.f32();
  if (!r.ok || v[15] != 1) return;
  char line[96];
  std::snprintf(line, sizeof line, "mark %s %08x %.2f %.2f %.2f\n", kind, id, double(v[12]), double(v[13]), double(v[14]));
  m.dump += line;
}

// A lift is known by its name (Elevator_8_..., 12 or 16: how many metres up), and so are the other parkour objects, which
// become "spot" lines. The place is the matrix behind the class.
void read_parkour(uint32_t cls, uint32_t id, const std::string& name, const std::string& b, ForgeMap& m) {
  size_t at = find_u32(b, cls, 0), n = name.find("Elevator_");
  int up = n == std::string::npos ? 0 : std::atoi(name.c_str() + n + 9);
  if (up < 4) up = 0;
  const char* kind = parkour_kind(name);
  if ((!up && !kind) || at == std::string::npos) return;
  Reader r{b, at + 4};
  float v[16];
  for (float& f : v) f = r.f32();
  if (!r.ok || v[15] != 1 || std::fabs(v[0] * v[0] + v[1] * v[1] - 1) > 0.02f) return;
  m.dump += std::string("spot ") + (up > 12 ? "highlift" : up ? "lift" : kind) + " ";
  put(m.dump, "%.2f %.2f %.2f\n", v[12], v[13], v[14]);
  if (kind && kind == std::string("leap")) m.beams.push_back({id, {v[12], v[13], v[14]}, {v[0], v[1]}});
  if (kind && kind == std::string("pole")) m.poles.push_back({id, {v[12], v[13], v[14]}, {v[0], v[1]}});
  if (kind && kind == std::string("rope")) m.ropes.push_back({id, {v[12], v[13], v[14]}, {v[0], v[1]}});
  if (!up) return;
  RopeLift l;
  l.id = id, l.up = float(up);
  std::copy(v + 12, v + 15, l.at), std::copy(v, v + 2, l.x);
  m.lifts.push_back(l);
}

// Where players may appear, in any mode: the host names one of these objects by its id. Their names differ from map to map and
// mode to mode (SpawnPoint_Adv_Hos_001, CTF_HOS_Spawn_Team1_001, Corruption_Team1_01), the component doesn't.
void read_spawn(uint32_t cls, uint32_t id, const std::string& b, ForgeMap& m) {
  constexpr uint32_t kSpawnPoint = 0x01edfa6b;
  size_t at = find_u32(b, kSpawnPoint, 0) == std::string::npos ? std::string::npos : find_u32(b, cls, 0);
  if (at == std::string::npos) return;
  Reader r{b, at + 4};
  float v[16];
  for (float& f : v) f = r.f32();
  if (!r.ok || v[15] != 1) return;
  char line[96];
  std::snprintf(line, sizeof line, "spawn %08x %.2f %.2f %.2f %.3f %.3f\n", id, double(v[12]), double(v[13]), double(v[14]), double(v[4]), double(v[5]));
  m.dump += line;
}

void read_object(uint32_t cls, uint32_t id, const std::string& name, const std::string& b, ForgeMap& m) {
  char hex[16];
  std::snprintf(hex, sizeof hex, "%08x", id);
  if (cls == kWorld && m.world.empty()) {
    m.world = name;
    m.dump += std::string("world ") + hex + " " + name + "\n";
  } else if (cls == kNavManager) {
    size_t before = m.dump.size();
    int triangles = m.triangles, meshes = m.meshes, links = m.links;
    if (!read_manager(name, id, b, m)) {
      LOGW("[nav] can't read %s", name.c_str());
      m.dump.resize(before);
      m.triangles = triangles, m.meshes = meshes, m.links = links;
    }
  } else if (cls == kEntity) {
    read_parkour(cls, id, name, b, m);
    read_mode_place(cls, id, name, b, m);
    read_spawn(cls, id, b, m);
  } else if (cls == kEntityGroup) {
    bool breaker = find_u32(b, kChaseBreaker, 0) != std::string::npos;
    bool hay = false;
    for (const char* kind : {"HayCart", "HayStack", "FlowerStack"}) hay |= name.find(kind) != std::string::npos;
    read_parkour(cls, id, name, b, m);
    read_mode_place(cls, id, name, b, m);
    read_spawn(cls, id, b, m);
    size_t at = find_u32(b, kEntityGroup, 0);
    if (at != std::string::npos && name.find("CornerSpinBeam") != std::string::npos) {
      // The hands go to a place in the axes of the part that hangs right at the group's own place.
      Reader r{b, at + 4 + 12 * 4};
      const float gx = r.f32(), gy = r.f32(), gz = r.f32();
      float best = 0.5f;
      HayPlace l;
      for (size_t part = at + 4 + 64; r.ok && (part = find_u32(b, kEntity, part)) != std::string::npos; part += 4) {
        Reader p{b, part + 4};
        float v[16];
        for (float& f : v) f = p.f32();
        if (!p.ok || v[15] != 1 || std::fabs(v[0] * v[0] + v[1] * v[1] - 1) > 0.02f) continue;
        const float d = std::hypot(std::hypot(v[12] - gx, v[13] - gy), v[14] - gz);
        if (d < best) best = d, l = {id, {v[12], v[13], v[14]}, {v[0], v[1]}};
      }
      if (l.id) m.lanterns.push_back(l);
    }
    if ((!breaker && !hay) || at == std::string::npos) return;
    Reader r{b, at + 4 + 12 * 4};  // a 4 x 4 matrix, the position in its last row
    float x = r.f32(), y = r.f32(), z = r.f32();
    if (!r.ok || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return;
    m.dump += std::string(breaker ? "breaker " : "hay ") + hex;
    put(m.dump, " %.2f %.2f %.2f ", x, y, z);
    m.dump += name;
    float wall[4], height;
    if (breaker && read_wall(b, wall, &height) && std::hypot((wall[0] + wall[2]) / 2 - x, (wall[1] + wall[3]) / 2 - y) < 3) {
      char gate[96];
      std::snprintf(gate, sizeof gate, " %.2f %.2f %.2f %.2f %.2f", double(wall[0]), double(wall[1]), double(wall[2]), double(wall[3]), double(height));
      m.dump += gate;
      m.walls++;
    }
    m.dump += "\n";
    // What one jumps into is the group's first part, not the group's own place (0.1 m off for carts).
    size_t part = find_u32(b, kEntity, at + 4 + 64);
    if (hay && part != std::string::npos) {
      Reader p{b, part + 4};
      float v[16];
      for (float& f : v) f = p.f32();
      if (p.ok && v[15] == 1 && std::hypot(v[12] - x, v[13] - y) < 1 && std::fabs(v[0] * v[0] + v[1] * v[1] - 1) < 0.02f)
        m.hays.push_back({id, {v[12], v[13], v[14]}, {v[0], v[1]}});
    }
    (breaker ? m.breakers : m.hay)++;
  }
}

// Collision: every shape of the file once, and each place an entity puts one at.
struct Walls {
  struct Shape {
    std::string name, text;  // "<corners> <triangles> ..." as Solids reads it
    int number = -1;
  };
  struct Put {
    uint32_t shape;
    float m[12];
  };
  std::map<uint32_t, Shape> shapes;
  std::vector<Put> put;
};

// {u16, u32 own id, u32 class, u32 corners, 3 floats each, u32 bytes, a search tree (Havok's), 4 floats, u32 count,
// u16 corner numbers, ...}
void read_shape(uint32_t id, const std::string& name, const std::string& b, Walls& w) {
  // Soft shapes only slow a crowd down, and the gates of chase breakers are open most of the time.
  if (name.find("uzzy") != std::string::npos || name.find("Chasebreaker") != std::string::npos) return;
  Reader r{b, 10};
  uint32_t corners = r.u32();
  if (!r.has(size_t(corners) * 12)) return;
  Walls::Shape s;
  s.name = name.empty() || name.find(' ') != std::string::npos ? "-" : name;
  std::string at;
  for (uint32_t i = 0; i < corners * 3; i++) {
    float v = r.f32();
    if (!std::isfinite(v) || std::fabs(v) > 10000) return;
    at += " " + std::to_string(std::lround(v * 100));
  }
  uint32_t tree = r.u32();
  if (!r.has(size_t(tree) + 16)) return;
  r.p += tree + 16;
  uint32_t n = r.u32();
  if (n % 3 || n / 3 > 65535 || corners > 65535 || !r.has(size_t(n) * 2)) return;
  for (uint32_t i = 0; i < n; i++) {
    uint32_t c = r.u16();
    if (c >= corners) return;
    at += " " + std::to_string(c);
  }
  s.text = std::to_string(corners) + " " + std::to_string(n / 3) + at;
  w.shapes[id] = std::move(s);
}

// What can be held on to in an object at `place`: {u32 class, u8, u32 edges, edges x {u32 0, u32 class, 5 bytes,
// u32 first corner, u32 second corner, 2 x {i16 x, y, z, 0}: which way the two faces that meet there look}, u32
// numbers, u16 numbers}. A corner is three numbers in steps of 5 mm, 32767 = 0.
void read_holds(const std::string& b, size_t at, const NavPlace& place, ForgeMap* out) {
  Reader r{b, at + 5};
  uint32_t n = r.u32();
  if (n > 20000 || !r.has(size_t(n) * 37 + 4)) return;
  const float* m = place.m;
  auto turn = [&](const float* l, float* w) {
    for (size_t k = 0; k < 3; k++) w[k] = l[0] * m[k] + l[1] * m[3 + k] + l[2] * m[6 + k];
  };
  std::vector<std::pair<uint32_t, uint32_t>> edges;
  std::vector<Hold> holds;
  for (uint32_t i = 0; i < n; i++) {
    size_t from = r.p;
    r.u32();
    if (r.u32() != kGuidanceEdge) return;
    r.u32(), r.get(1);
    uint32_t a = r.u32(), c = r.u32();
    edges.push_back({a, c});
    Hold h;
    float side = 0;
    for (int face = 0; face < 2; face++) {
      float l[3], w[3];
      for (float& v : l) v = float(int16_t(r.u16()));
      r.u16();
      turn(l, w);
      if (float flat = std::hypot(w[0], w[1]); flat > side) side = flat, h.out[0] = w[0] / flat, h.out[1] = w[1] / flat;
    }
    holds.push_back(h);
    r.p = from + 37;
  }
  uint32_t numbers = r.u32();
  if (numbers % 3 || !r.has(size_t(numbers) * 2)) return;
  std::vector<float> corner;
  for (uint32_t i = 0; i < numbers; i++) corner.push_back(float(int(r.u16()) - 32767) * 0.005f);
  bool any = false;
  for (size_t i = 0; i < edges.size(); i++) {
    auto [a, c] = edges[i];
    if (std::max(a, c) >= corner.size() / 3) continue;
    Hold& h = holds[i];
    turn(&corner[a * 3], h.a), turn(&corner[c * 3], h.b);
    for (size_t k = 0; k < 3; k++) h.a[k] += m[9 + k], h.b[k] += m[9 + k];
    h.place = int(out->places.size());
    out->holds.push_back(h);
    any = true;
  }
  if (any) out->places.push_back(place);
}

// An entity, alone or inside a group: its class id, a 4 x 4 matrix (its place in the world), ..., and for each
// solid part the shape's id with the same three floats behind it (10, 0.1, 0.1).
void read_entity(const std::string& b, Walls& w, ForgeMap* out) {
  static const char kBehind[12] = {0, 0, 0x20, 0x41, char(0xcd), char(0xcc), char(0xcc), 0x3d, char(0xcd), char(0xcc), char(0xcc), 0x3d};
  const std::string behind(kBehind, 12);
  std::vector<std::pair<size_t, std::array<float, 16>>> places;
  for (size_t p = find_u32(b, kEntity, 0); p != std::string::npos; p = find_u32(b, kEntity, p + 4)) {
    Reader r{b, p + 4};
    std::array<float, 16> m{};
    for (float& v : m) v = r.f32();
    bool good = r.ok && m[3] == 0 && m[7] == 0 && m[11] == 0 && m[15] == 1;
    for (int k = 0; k < 3 && good; k++)
      good = std::fabs(m[size_t(k) * 4] * m[size_t(k) * 4] + m[size_t(k) * 4 + 1] * m[size_t(k) * 4 + 1] + m[size_t(k) * 4 + 2] * m[size_t(k) * 4 + 2] - 1) < 0.02f &&
             std::fabs(m[12 + size_t(k)]) < 5000;
    if (good) places.push_back({p, m});
  }
  size_t e = 0;
  for (size_t p = b.find(behind); p != std::string::npos; p = b.find(behind, p + 12)) {
    while (e + 1 < places.size() && places[e + 1].first < p) e++;
    if (p < 4 || places.empty() || places[e].first > p) continue;
    Walls::Put t;
    t.shape = Reader{b, p - 4}.u32();
    for (size_t k = 0; k < 4; k++) std::copy(&places[e].second[k * 4], &places[e].second[k * 4] + 3, t.m + k * 3);
    w.put.push_back(t);
  }
  e = 0;
  for (size_t p = find_u32(b, kGuidance, 0); p != std::string::npos; p = find_u32(b, kGuidance, p + 4)) {
    while (e + 1 < places.size() && places[e + 1].first < p) e++;
    if (places.empty() || places[e].first > p || places[e].first < 4) continue;
    NavPlace at;
    at.id = Reader{b, places[e].first - 4}.u32();
    for (size_t k = 0; k < 4; k++) std::copy(&places[e].second[k * 4], &places[e].second[k * 4] + 3, at.m + k * 3);
    read_holds(b, p, at, out);
  }
}

bool is_bound(std::string name) {
  for (char& c : name) c = char(std::tolower((unsigned char)c));
  return name.find("oob") != std::string::npos;  // out of bounds
}

std::string place_text(int shape, const float* m) {
  std::string l = "solid " + std::to_string(shape);
  char v[24];
  for (int k = 0; k < 12; k++) std::snprintf(v, sizeof v, k < 9 ? " %.5f" : " %.3f", double(m[k])), l += v;
  return l + "\n";
}

void write_walls(Walls& w, ForgeMap& m) {
  std::string puts;
  std::set<std::string> seen;
  for (auto& p : w.put) {
    auto s = w.shapes.find(p.shape);
    if (s == w.shapes.end()) continue;
    if (is_bound(s->second.name)) {
      m.bounds.push_back("shape 0 " + s->second.name + " " + s->second.text + "\n" + place_text(0, p.m));
      continue;
    }
    if (s->second.number < 0) {
      s->second.number = m.shapes++;
      m.solids += "shape " + std::to_string(s->second.number) + " " + s->second.name + " " + s->second.text + "\n";
    }
    std::string l = place_text(s->second.number, p.m);
    if (!seen.insert(l).second) continue;
    puts += l;
    m.placed++;
  }
  m.solids += puts;
}

}  // namespace

bool forge_read(const std::string& path, ForgeMap* out) {
  File f;
  f.f.open(path, std::ios::binary);
  if (!f.more() || f.d.compare(0, 8, "scimitar") != 0) return false;
  *out = {};
  out->dump = "# acr navmesh dump v13 from " + std::filesystem::path(path).filename().string() + "\n";
  std::string index, data;
  Walls walls;
  while (next_chunk(f, index) && next_chunk(f, data)) {
    Reader e{index}, r{data};
    size_t at = 0;
    for (uint32_t n = e.u16(); n && e.ok; n--) {
      uint32_t id = e.u32(), size = e.u32();
      e.u16();
      r.p = at;
      uint32_t cls = r.u32(), bytes = r.u32(), len = r.u32();
      at += size;
      if (cls != kWorld && cls != kNavManager && cls != kEntityGroup && cls != kMeshShape && cls != kEntity) continue;
      if (!r.has(len)) break;
      std::string name = data.substr(r.p, len);
      name.resize(std::strlen(name.c_str()));
      std::string body = data.substr(r.p + len, bytes);
      if (cls == kMeshShape) read_shape(id, name, body, walls);
      else if (cls == kEntity || cls == kEntityGroup) read_entity(body, walls, out);
      read_object(cls, id, name, body, *out);
    }
  }
  write_walls(walls, *out);
  return true;
}

namespace fs = std::filesystem;

static std::vector<fs::path> forge_files(const std::string& path) {
  std::error_code ec;
  std::vector<fs::path> files;
  if (fs::is_directory(path, ec)) {
    // The game's own folder: its files are the single player's, some with the names of multiplayer maps.
    fs::path from = fs::is_directory(fs::path(path) / "multi", ec) ? fs::path(path) / "multi" : fs::path(path);
    for (auto& e : fs::directory_iterator(from, ec))
      if (e.is_regular_file() && e.path().extension() == ".forge") files.push_back(e.path());
    std::sort(files.begin(), files.end());
  } else {
    files.push_back(path);
  }
  return files;
}

static fs::path dump_of(const fs::path& forge, const std::string& dir) {
  std::string name = forge.stem().string();
  if (name.rfind("DataPC_", 0) == 0) name = name.substr(7);
  return fs::path(dir) / (name + ".txt");
}

// A file that gave no map is remembered by an empty <name>.none next to the dumps.
static bool have_dump(const fs::path& forge, const std::string& dir) {
  fs::path dump = dump_of(forge, dir);
  std::error_code ec;
  if (fs::exists(fs::path(dump).replace_extension(".none"), ec)) return true;
  std::ifstream f(dump, std::ios::binary);
  // Older servers could put a single player map there; those have neither breakers nor hay. v1 had no gates, v2 no walls, v5 no spots, v6 no leaps, v7 no places of the game modes, v8 not those of Deathmatch, v12 no spawn points.
  std::string l;
  if (!std::getline(f, l)) return false;
  for (const char* old : {"dump v1 from", "dump v2 from", "dump v3 from", "dump v4 from", "dump v5 from", "dump v6 from", "dump v7 from", "dump v8 from", "dump v9 from", "dump v10 from", "dump v11 from", "dump v12 from"})
    if (l.find(old) != std::string::npos) return false;
  while (std::getline(f, l))
    if (l.rfind("breaker ", 0) == 0 || l.rfind("hay ", 0) == 0) return true;
  return false;
}

bool forge_missing(const std::string& folder, const std::string& dir) {
  for (auto& f : forge_files(folder))
    if (!have_dump(f, dir)) return true;
  return false;
}

static bool walked_through(const NavGraph& g, const Solids& s) {
  int n = 0;
  for (int t = 0; t < g.tris; t++)
    for (int j = g.ofs[size_t(t)]; j < g.ofs[size_t(t) + 1]; j++) {
      if (g.kind[size_t(j)] == 2) continue;
      float a[3], b[3];
      for (size_t k = 0; k < 3; k++) a[k] = g.c[size_t(t) * 3 + k], b[k] = g.portal[size_t(j) * 3 + k];
      a[2] += 1.1f, b[2] += 1.1f;
      if (s.hit(a, b) && ++n > 5) return true;
    }
  return false;
}

static std::string roofs_text(const std::vector<float>& tri) {
  std::map<std::array<long, 3>, size_t> corner;
  std::string v, t, i;
  for (size_t k = 0; k < tri.size(); k += 3) {
    auto [at, fresh] = corner.insert({{std::lround(tri[k] * 100), std::lround(tri[k + 1] * 100), std::lround(tri[k + 2] * 100)}, corner.size()});
    if (fresh) put(v, "v %.2f %.2f %.2f\n", double(tri[k]), double(tri[k + 1]), double(tri[k + 2]));
    if (k % 9 == 0) t += "t\n";
    i += " " + std::to_string(at->second);
  }
  return "mgr 0 id " + std::to_string(NavMap::kRoofs) + "\nmesh 0\n" + v + t + "i" + i + "\n";
}

// An invisible wall across the streets as "wall" lines, one per upright piece: x and y of its two ends, its foot, its height.
// "dm" = that of Deathmatch (ACFE_RHO_HOS_DM_OOB_02A, ACFE_CONS_Deathmatch_OOB), "mode" = another mode's.
static std::string wall_text(const std::string& bound) {
  std::istringstream in(bound);
  std::string w, name;
  int k = 0, corners = 0, triangles = 0;
  if (!(in >> w >> k >> name >> corners >> triangles) || corners <= 0 || triangles <= 0) return "";
  std::vector<float> at(size_t(corners) * 3);
  for (float& v : at) in >> v, v /= 100;
  std::vector<size_t> tri(size_t(triangles) * 3);
  for (size_t& t : tri) in >> t;
  float m[12];
  in >> w >> k;
  for (float& v : m) in >> v;
  if (!in) return "";
  std::vector<std::array<float, 3>> p(size_t(corners), {0, 0, 0});
  for (size_t i = 0; i < p.size(); i++)
    for (size_t a = 0; a < 3; a++) p[i][a] = m[9 + a] + at[i * 3] * m[a] + at[i * 3 + 1] * m[3 + a] + at[i * 3 + 2] * m[6 + a];
  for (char& c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
  const char* kind = name.find("dm_") != std::string::npos || name.find("deathmatch") != std::string::npos ? "dm" : "mode";
  std::map<std::array<long, 4>, std::pair<float, float>> pieces;
  for (size_t t = 0; t + 2 < tri.size(); t += 3) {
    if (tri[t] >= p.size() || tri[t + 1] >= p.size() || tri[t + 2] >= p.size()) return "";
    const std::array<float, 3>* c[3] = {&p[tri[t]], &p[tri[t + 1]], &p[tri[t + 2]]};
    float longest = 0, low = 1e9f, high = -1e9f;
    size_t from = 0;
    for (size_t e = 0; e < 3; e++) {
      const auto &a = *c[e], &b = *c[(e + 1) % 3];
      float l = std::hypot(b[0] - a[0], b[1] - a[1]);
      if (l > longest) longest = l, from = e;
      low = std::min(low, a[2]), high = std::max(high, a[2]);
    }
    const auto &a = *c[from], &b = *c[(from + 1) % 3], &o = *c[(from + 2) % 3];
    // Lying flat, it is a lid or a floor.
    if (longest < 0.1f || std::fabs((b[0] - a[0]) * (o[1] - a[1]) - (b[1] - a[1]) * (o[0] - a[0])) / longest > 0.2f) continue;
    std::array<long, 4> key = {std::lround(a[0] * 100), std::lround(a[1] * 100), std::lround(b[0] * 100), std::lround(b[1] * 100)};
    if (std::make_pair(key[2], key[3]) < std::make_pair(key[0], key[1])) std::swap(key[0], key[2]), std::swap(key[1], key[3]);
    auto [it, fresh] = pieces.insert({key, {low, high}});
    if (!fresh) it->second = {std::min(low, it->second.first), std::max(high, it->second.second)};
  }
  std::string text;
  char line[128];
  for (auto& [e, z] : pieces) {
    std::snprintf(line, sizeof line, "wall %s %.2f %.2f %.2f %.2f %.2f %.2f\n", kind, double(e[0]) / 100, double(e[1]) / 100, double(e[2]) / 100,
                  double(e[3]) / 100, double(z.first), double(z.second - z.first));
    text += line;
  }
  return text;
}

// Adds the roofs that can be reached from the streets, and a "hop" line for each way from one level to another.
static int add_levels(ForgeMap* m) {
  Solids solids;
  NavMap map;
  if (!m->placed || !map.parse(m->dump)) return 0;
  // Some modes play on a part of the map only, with invisible walls of their own right across the streets. Those
  // that the navmesh goes through are not the edge of the map.
  std::sort(m->bounds.begin(), m->bounds.end());
  m->bounds.erase(std::unique(m->bounds.begin(), m->bounds.end()), m->bounds.end());
  for (auto& b : m->bounds) {
    Solids one;
    if (!one.parse(b)) continue;
    if (walked_through(*map.graph(), one)) {
      m->dump += wall_text(b);
      continue;
    }
    std::string n = std::to_string(m->shapes++);
    size_t place = b.find("\nsolid 0 ");
    m->solids += "shape " + n + b.substr(7, place - 6) + "solid " + n + b.substr(place + 8);
    m->placed++;
  }
  if (!solids.parse(m->solids)) return 0;
  std::vector<float> roofs = find_roofs(*map.graph(), solids, m->ropes, m->holds, m->places), reached;
  NavMap all;
  if (!all.parse(m->dump + roofs_text(roofs))) return 0;
  auto ways = [&](const NavGraph& g) {
    auto hops = find_hops(g, solids, m->holds), lifts = find_lifts(g, solids, m->lifts), leaps = find_leaps(g, solids, m->beams, m->hays);
    auto lanterns = find_lanterns(g, solids, m->lanterns, m->holds), poles = find_poles(g, solids, m->poles);
    hops.insert(hops.end(), lifts.begin(), lifts.end());
    hops.insert(hops.end(), leaps.begin(), leaps.end());
    hops.insert(hops.end(), lanterns.begin(), lanterns.end());
    hops.insert(hops.end(), poles.begin(), poles.end());
    auto ropes = find_ropes(g, solids, m->ropes, m->holds, m->places);
    hops.insert(hops.end(), ropes.begin(), ropes.end());
    return hops;
  };
  std::vector<bool> in = nav_reached(*all.graph(), ways(*all.graph()));
  const NavGraph& g = *all.graph();
  for (int t = g.roofs_from; t < g.tris; t++)
    if (in[size_t(t)]) reached.insert(reached.end(), &g.tv[size_t(t) * 9], &g.tv[size_t(t) * 9] + 9);
  if (!reached.empty()) m->dump += roofs_text(reached);
  m->roofs = int(reached.size() / 9);
  if (!map.parse(m->dump)) return 0;
  auto hops = ways(*map.graph());
  m->dump += hops_text(m->places, hops);
  return int(hops.size());
}

int forge_import(const std::string& path, const std::string& dir, const std::function<bool(const std::string&)>& wrote,
                 bool missing) {
  std::error_code ec;
  std::vector<fs::path> files = forge_files(path);
  if (files.empty()) LOGW("[nav] no .forge files in %s", path.c_str());
  int n = 0;
  for (auto& f : files) {
    if (missing && have_dump(f, dir)) continue;
    ForgeMap m;
    std::string name = f.stem().string();
    bool read = false;
    try {
      read = forge_read(f.string(), &m);
    } catch (const std::bad_alloc&) {  // inside a game that has used up its memory
    }
    if (!read) {
      LOGW("[nav] can't read %s", f.string().c_str());
      continue;
    }
    fs::create_directories(dir, ec);
    fs::path to = dump_of(f, dir);
    name = to.stem().string();
    if (!m.triangles || (!m.breakers && !m.hay)) {
      LOGI("[nav] %s has %s", name.c_str(), m.triangles ? "no chase breakers and no hay: not a multiplayer map, left out" : "no navmesh");
      if (!fs::exists(to, ec)) std::ofstream(fs::path(to).replace_extension(".none"));
      continue;
    }
    int hops = 0;
    std::string streets = m.dump;
    try {
      hops = add_levels(&m);
    } catch (const std::bad_alloc&) {
      m.dump = streets;
      LOGW("[nav] not enough memory for the roofs of %s", name.c_str());
    }
    std::ofstream(fs::path(to).replace_extension(".walls"), std::ios::binary) << m.solids;
    std::ofstream o(to, std::ios::binary);
    o << m.dump;
    o.close();
    if (!o) {
      LOGW("[nav] can't write %s in %s", name.c_str(), dir.c_str());
      continue;
    }
    LOGI("[nav] %s: %d triangles, %d links, %d chase breakers (%d with their gate), %d hay spots, %d solid parts, %d roof triangles, %d ways between its levels",
         name.c_str(), m.triangles, m.links, m.breakers, m.walls, m.hay, m.placed, m.roofs, hops);
    n++;
    if (wrote && !wrote(to.string())) break;
  }
  return n;
}

}  // namespace acr::bots
