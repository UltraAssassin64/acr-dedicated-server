#include "bots/forge.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#include "core/log.h"
#include "core/lzo.h"

namespace acr::bots {

namespace {

const uint8_t kMagic[8] = {0x33, 0xaa, 0xfb, 0x57, 0x99, 0xfa, 0x04, 0x10};
constexpr uint32_t kWorld = 0xfbb63e47, kEntityGroup = 0x3f742d26, kChaseBreaker = 0x1f090e42, kNavManager = 0x0b4ce0e0,
                   kNavMesh = 0x5c7b52be, kNavTriangle = 0xcdd1ec12, kNavTriangleRef = 0x309f5132,
                   kNavMetaLink = 0x663f702d;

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

// The next chunk at or after p, unpacked. False at the end of the file.
bool next_chunk(const std::string& d, size_t& p, std::string& out) {
  out.clear();
  p = d.find(reinterpret_cast<const char*>(kMagic), p, 8);
  if (p == std::string::npos) return false;
  Reader r{d, p + 8};
  r.u16();
  bool lzo = r.get(1) == 2;
  r.u32();
  std::vector<std::pair<uint32_t, uint32_t>> blocks(r.u16());
  for (auto& [size, packed] : blocks) size = r.u16(), packed = r.u16();
  for (auto& [size, packed] : blocks) {
    r.u32();
    if (!r.has(packed)) break;
    if (size == packed) out.append(d, r.p, packed);
    else if (!lzo || !lzo2a(reinterpret_cast<const uint8_t*>(d.data()) + r.p, packed, size, out)) r.ok = false;
    r.p += packed;
  }
  if (!r.ok) out.clear();
  p = std::max(r.ok ? r.p : p, p + 8);
  return true;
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

void read_object(uint32_t cls, uint32_t id, const std::string& name, const std::string& b, ForgeMap& m) {
  char hex[16];
  std::snprintf(hex, sizeof hex, "%08x", id);
  if (cls == kWorld && m.world.empty()) {
    m.world = name;
    m.dump += std::string("world ") + hex + " " + name + "\n";
  } else if (cls == kNavManager) {
    size_t before = m.dump.size();
    ForgeMap keep = {m.world, m.triangles, m.meshes, m.links, m.breakers, m.hay, ""};
    if (!read_manager(name, id, b, m)) {
      LOGW("[nav] can't read %s", name.c_str());
      m.dump.resize(before);
      m.triangles = keep.triangles, m.meshes = keep.meshes, m.links = keep.links;
    }
  } else if (cls == kEntityGroup) {
    bool breaker = find_u32(b, kChaseBreaker, 0) != std::string::npos;
    bool hay = false;
    for (const char* kind : {"HayCart", "HayStack", "FlowerStack"}) hay |= name.find(kind) != std::string::npos;
    size_t at = find_u32(b, kEntityGroup, 0);
    if ((!breaker && !hay) || at == std::string::npos) return;
    Reader r{b, at + 4 + 12 * 4};  // a 4 x 4 matrix, the position in its last row
    float x = r.f32(), y = r.f32(), z = r.f32();
    if (!r.ok || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return;
    m.dump += std::string(breaker ? "breaker " : "hay ") + hex;
    put(m.dump, " %.2f %.2f %.2f ", x, y, z);
    m.dump += name + "\n";
    (breaker ? m.breakers : m.hay)++;
  }
}

}  // namespace

bool forge_read(const std::string& path, ForgeMap* out) {
  std::ifstream f(path, std::ios::binary);
  std::string d(8, '\0');
  if (!f.read(&d[0], 8) || d != "scimitar") return false;
  f.seekg(0, std::ios::end);
  d.resize((size_t)f.tellg());
  f.seekg(0);
  if (!f.read(&d[0], (std::streamsize)d.size())) return false;
  *out = {};
  out->dump = "# acr navmesh dump v1 from " + std::filesystem::path(path).filename().string() + "\n";
  std::string index, data;
  for (size_t p = 0; next_chunk(d, p, index) && next_chunk(d, p, data);) {
    Reader e{index}, r{data};
    size_t at = 0;
    for (uint32_t n = e.u16(); n && e.ok; n--) {
      uint32_t id = e.u32(), size = e.u32();
      e.u16();
      r.p = at;
      uint32_t cls = r.u32(), bytes = r.u32(), len = r.u32();
      at += size;
      if (cls != kWorld && cls != kNavManager && cls != kEntityGroup) continue;
      if (!r.has(len)) break;
      std::string name = data.substr(r.p, len);
      name.resize(std::strlen(name.c_str()));
      read_object(cls, id, name, data.substr(r.p + len, bytes), *out);
    }
  }
  return true;
}

int forge_import(const std::string& path, const std::string& dir, const std::function<bool(const std::string&)>& wrote) {
  namespace fs = std::filesystem;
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
  if (files.empty()) LOGW("[nav] no .forge files in %s", path.c_str());
  int n = 0;
  for (auto& f : files) {
    ForgeMap m;
    std::string name = f.stem().string();
    if (!forge_read(f.string(), &m)) {
      LOGW("[nav] can't read %s", f.string().c_str());
      continue;
    }
    if (!m.triangles) {
      LOGI("[nav] %s has no navmesh", name.c_str());
      continue;
    }
    if (!m.breakers && !m.hay) {
      LOGI("[nav] %s has no chase breakers and no hay: not a multiplayer map, left out", name.c_str());
      continue;
    }
    if (name.rfind("DataPC_", 0) == 0) name = name.substr(7);
    fs::create_directories(dir, ec);
    fs::path to = fs::path(dir) / (name + ".txt");
    std::ofstream o(to, std::ios::binary);
    o << m.dump;
    o.close();
    if (!o) {
      LOGW("[nav] can't write %s in %s", name.c_str(), dir.c_str());
      continue;
    }
    LOGI("[nav] %s: %d triangles, %d links, %d chase breakers, %d hay spots", name.c_str(), m.triangles, m.links,
         m.breakers, m.hay);
    n++;
    if (wrote && !wrote(to.string())) break;
  }
  return n;
}

}  // namespace acr::bots
