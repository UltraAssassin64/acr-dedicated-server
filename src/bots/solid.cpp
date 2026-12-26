#include "bots/solid.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <sstream>
#include <unordered_map>

namespace acr::bots {

namespace {

// Where the ray o + d * t (0 < t < *t) meets a triangle; keeps the nearest and that triangle's normal.
bool ray_tri(const float* o, const float* d, const float* v, float* t, float* n) {
  float e1[3], e2[3], h[3], s[3], q[3];
  for (int k = 0; k < 3; k++) e1[k] = v[3 + k] - v[k], e2[k] = v[6 + k] - v[k], s[k] = o[k] - v[k];
  h[0] = d[1] * e2[2] - d[2] * e2[1], h[1] = d[2] * e2[0] - d[0] * e2[2], h[2] = d[0] * e2[1] - d[1] * e2[0];
  float a = e1[0] * h[0] + e1[1] * h[1] + e1[2] * h[2];
  if (std::fabs(a) < 1e-9f) return false;
  float u = (s[0] * h[0] + s[1] * h[1] + s[2] * h[2]) / a;
  if (u < 0 || u > 1) return false;
  q[0] = s[1] * e1[2] - s[2] * e1[1], q[1] = s[2] * e1[0] - s[0] * e1[2], q[2] = s[0] * e1[1] - s[1] * e1[0];
  float w = (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]) / a;
  if (w < 0 || u + w > 1) return false;
  float f = (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]) / a;
  if (f <= 0 || f >= *t) return false;
  *t = f;
  n[0] = e1[1] * e2[2] - e1[2] * e2[1], n[1] = e1[2] * e2[0] - e1[0] * e2[2], n[2] = e1[0] * e2[1] - e1[1] * e2[0];
  return true;
}

// Whether the ray o + d * t, t up to `end`, touches a box.
bool ray_box(const float* o, const float* d, const std::array<float, 6>& b, float end) {
  float lo = 0, hi = end;
  for (int k = 0; k < 3; k++) {
    if (std::fabs(d[k]) < 1e-9f) {
      if (o[k] < b[k] || o[k] > b[3 + k]) return false;
      continue;
    }
    float p = (b[k] - o[k]) / d[k], q = (b[3 + k] - o[k]) / d[k];
    lo = std::max(lo, std::min(p, q)), hi = std::min(hi, std::max(p, q));
    if (lo > hi) return false;
  }
  return true;
}

void grow(std::array<float, 6>& b, const float* p) {
  for (int k = 0; k < 3; k++) b[k] = std::min(b[k], p[k]), b[3 + k] = std::max(b[3 + k], p[k]);
}

constexpr std::array<float, 6> kNoBox = {1e9f, 1e9f, 1e9f, -1e9f, -1e9f, -1e9f};

}  // namespace

bool Solids::load(const std::string& file) {
  std::ifstream f(file, std::ios::binary);
  std::stringstream s;
  s << f.rdbuf();
  return f && parse(s.str());
}

bool Solids::parse(const std::string& text) {
  shapes_.clear(), put_.clear(), ofs_.clear(), in_.clear();
  std::istringstream in(text);
  std::vector<float> v;
  for (std::string line; std::getline(in, line);) {
    std::istringstream s(line);
    std::string w, name;
    size_t id = 0, corners = 0, triangles = 0;
    s >> w >> id;
    if (w == "shape" && s >> name >> corners >> triangles && id == shapes_.size() && corners < 65536 && triangles < 65536) {
      Shape sh;
      sh.box = kNoBox;
      v.assign(corners * 3, 0);
      for (float& x : v) s >> x, x /= 100;
      sh.tri.reserve(triangles * 9);
      for (size_t i = 0, c; i < triangles * 3; i++) {
        if (!(s >> c) || c >= corners) return false;
        sh.tri.insert(sh.tri.end(), &v[c * 3], &v[c * 3] + 3);
        grow(sh.box, &v[c * 3]);
      }
      shapes_.push_back(std::move(sh));
    } else if (w == "solid" && id < shapes_.size() && !shapes_[id].tri.empty()) {
      Put p;
      p.shape = int(id);
      for (float& x : p.m) s >> x;
      if (!s) return false;
      p.box = kNoBox;
      const auto& b = shapes_[id].box;
      for (int c = 0; c < 8; c++) {
        float l[3] = {b[c & 1 ? 3 : 0], b[c & 2 ? 4 : 1], b[c & 4 ? 5 : 2]}, q[3];
        for (int k = 0; k < 3; k++) q[k] = l[0] * p.m[k] + l[1] * p.m[3 + k] + l[2] * p.m[6 + k] + p.m[9 + k];
        grow(p.box, q);
      }
      put_.push_back(p);
    }
  }
  if (put_.empty()) return false;
  std::array<float, 6> all = kNoBox;
  for (auto& p : put_) grow(all, &p.box[0]), grow(all, &p.box[3]);
  x0_ = all[0], y0_ = all[1];
  if (all[3] - x0_ > 8000 || all[4] - y0_ > 8000) return put_.clear(), false;
  w_ = int((all[3] - x0_) / kCell) + 1, h_ = int((all[4] - y0_) / kCell) + 1;
  std::vector<std::vector<int>> cells(size_t(w_) * size_t(h_));
  for (size_t i = 0; i < put_.size(); i++) {
    const auto& b = put_[i].box;
    for (int y = int((b[1] - y0_) / kCell); y <= int((b[4] - y0_) / kCell) && y < h_; y++)
      for (int x = int((b[0] - x0_) / kCell); x <= int((b[3] - x0_) / kCell) && x < w_; x++) cells[size_t(y) * size_t(w_) + size_t(x)].push_back(int(i));
  }
  ofs_.assign(1, 0);
  for (auto& c : cells) in_.insert(in_.end(), c.begin(), c.end()), ofs_.push_back(int(in_.size()));
  return true;
}

bool Solids::hit(const float* a, const float* b, float* at, float* normal) const {
  if (put_.empty()) return false;
  float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, t = 1, best[3] = {0, 0, 0};
  bool any = false;
  auto cell = [](float v, float from, int n) { return std::max(0, std::min(n - 1, int(std::floor((v - from) / kCell)))); };
  int cx0 = cell(std::min(a[0], b[0]), x0_, w_), cx1 = cell(std::max(a[0], b[0]), x0_, w_);
  int cy0 = cell(std::min(a[1], b[1]), y0_, h_), cy1 = cell(std::max(a[1], b[1]), y0_, h_);
  for (int cy = cy0; cy <= cy1; cy++)
    for (int cx = cx0; cx <= cx1; cx++) {
      if (cx0 != cx1 || cy0 != cy1) {
        float x = x0_ + float(cx) * kCell, y = y0_ + float(cy) * kCell;
        if (!ray_box(a, d, {x, y, -1e9f, x + kCell, y + kCell, 1e9f}, t)) continue;
      }
      size_t c = size_t(cy) * size_t(w_) + size_t(cx);
      for (int j = ofs_[c]; j < ofs_[c + 1]; j++) {
        const Put& p = put_[size_t(in_[size_t(j)])];
        if (!ray_box(a, d, p.box, t)) continue;
        // Into the shape's own axes. Its matrix only turns, so the transpose turns back.
        const float* m = p.m;
        float r[3] = {a[0] - m[9], a[1] - m[10], a[2] - m[11]}, o[3], e[3], n[3];
        for (int k = 0; k < 3; k++) {
          o[k] = r[0] * m[k * 3] + r[1] * m[k * 3 + 1] + r[2] * m[k * 3 + 2];
          e[k] = d[0] * m[k * 3] + d[1] * m[k * 3 + 1] + d[2] * m[k * 3 + 2];
        }
        const auto& tri = shapes_[size_t(p.shape)].tri;
        for (size_t i = 0; i < tri.size(); i += 9) {
          if (!ray_tri(o, e, &tri[i], &t, n)) continue;
          any = true;
          if (!at && !normal) return true;
          for (int k = 0; k < 3; k++) best[k] = n[0] * m[k] + n[1] * m[3 + k] + n[2] * m[6 + k];
        }
      }
    }
  if (at) *at = t;
  if (normal && any) {
    float l = std::sqrt(best[0] * best[0] + best[1] * best[1] + best[2] * best[2]);
    if (best[0] * d[0] + best[1] * d[1] + best[2] * d[2] > 0) l = -l;
    for (int k = 0; k < 3; k++) normal[k] = l != 0 ? best[k] / l : 0;
  }
  return any;
}

void Solids::each_triangle(const std::function<void(const float*)>& f) const {
  for (auto& p : put_) {
    const auto& tri = shapes_[size_t(p.shape)].tri;
    for (size_t i = 0; i < tri.size(); i += 9) {
      float v[9];
      for (int c = 0; c < 3; c++)
        for (int k = 0; k < 3; k++)
          v[c * 3 + k] = tri[i + size_t(c) * 3] * p.m[k] + tri[i + size_t(c) * 3 + 1] * p.m[3 + k] + tri[i + size_t(c) * 3 + 2] * p.m[6 + k] + p.m[9 + k];
      f(v);
    }
  }
}

// Points along the middle of a rope from end to end, left = metres from its place; empty when it has no edges to go by.
static std::vector<NavGrab> rope_line(const HayPlace& rope, const std::vector<Hold>& holds, const std::vector<NavPlace>& places) {
  // It has an edge along each side, in short pieces as it sags: those of one side tell how it runs.
  const float d[2] = {-rope.x[1], rope.x[0]};
  std::vector<NavGrab> line;
  for (auto& h : holds) {
    if (h.place < 0 || h.place >= int(places.size()) || places[size_t(h.place)].id != rope.id || h.out[0] * rope.x[0] + h.out[1] * rope.x[1] < 0.5f) continue;
    for (const float* p : {h.a, h.b}) {
      const float t = (p[0] - rope.at[0]) * d[0] + (p[1] - rope.at[1]) * d[1];
      NavGrab q;
      q.place = h.place, q.left = t;
      q.at[0] = rope.at[0] + d[0] * t, q.at[1] = rope.at[1] + d[1] * t, q.at[2] = p[2];
      if (std::none_of(line.begin(), line.end(), [&](const NavGrab& o) { return std::fabs(o.left - t) < 0.05f; })) line.push_back(q);
    }
  }
  std::sort(line.begin(), line.end(), [](const NavGrab& a, const NavGrab& b) { return a.left < b.left; });
  if (line.size() < 3 || line.back().left - line.front().left < 5) line.clear();
  return line;
}

std::vector<float> find_roofs(const NavGraph& g, const Solids& s, const std::vector<HayPlace>& ropes, const std::vector<Hold>& holds,
                              const std::vector<NavPlace>& places) {
  // One doesn't walk on a rope as on a roof: find_ropes has the ways over them.
  std::vector<std::pair<const HayPlace*, std::vector<NavGrab>>> lines;
  for (auto& r : ropes) lines.emplace_back(&r, rope_line(r, holds, places));
  auto on_rope = [&](const float* p) {
    for (auto& [r, line] : lines) {
      const float dx = p[0] - r->at[0], dy = p[1] - r->at[1], t = dy * r->x[0] - dx * r->x[1];
      if (line.empty() || std::fabs(dx * r->x[0] + dy * r->x[1]) > 0.5f || t < line.front().left || t > line.back().left) continue;
      for (auto& q : line)
        if (std::fabs(q.left - t) < 0.7f && std::fabs(q.at[2] - p[2]) < 0.4f) return true;
    }
    return false;
  };
  constexpr float kSquare = 0.5f, kHead = 1.8f, kFlat = 0.75f;  // the cosine of the steepest roof one can walk on
  std::vector<float> out;
  if (!g.tris) return out;
  int w = int(float(g.gw) * g.cell / kSquare), h = int(float(g.gh) * g.cell / kSquare);
  struct Level {
    float z, sx, sy;  // height in the middle, and how it rises along x and y
    bool flat;        // to stand on
    bool used = false;
  };
  std::vector<std::vector<Level>> at(size_t(w) * size_t(h));
  auto mid = [&](int c, float from) { return from + (float(c) + 0.5f) * kSquare; };
  s.each_triangle([&](const float* v) {
    float nx = (v[4] - v[1]) * (v[8] - v[2]) - (v[5] - v[2]) * (v[7] - v[1]), ny = (v[5] - v[2]) * (v[6] - v[0]) - (v[3] - v[0]) * (v[8] - v[2]);
    float nz = (v[3] - v[0]) * (v[7] - v[1]) - (v[4] - v[1]) * (v[6] - v[0]), l = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (l < 1e-6f || std::fabs(nz) < 0.02f * l) return;
    Level e{0, -nx / nz, -ny / nz, std::fabs(nz) > kFlat * l};
    int x0 = std::max(0, int((std::min({v[0], v[3], v[6]}) - g.gx0) / kSquare)), x1 = std::min(w - 1, int((std::max({v[0], v[3], v[6]}) - g.gx0) / kSquare));
    int y0 = std::max(0, int((std::min({v[1], v[4], v[7]}) - g.gy0) / kSquare)), y1 = std::min(h - 1, int((std::max({v[1], v[4], v[7]}) - g.gy0) / kSquare));
    for (int y = y0; y <= y1; y++)
      for (int x = x0; x <= x1; x++) {
        float px = mid(x, g.gx0), py = mid(y, g.gy0);
        float a = ((v[3] - px) * (v[7] - py) - (v[4] - py) * (v[6] - px)) / nz, b = ((v[6] - px) * (v[1] - py) - (v[7] - py) * (v[0] - px)) / nz;
        if (a < -1e-4f || b < -1e-4f || a + b > 1.0001f) continue;
        e.z = v[2] + e.sx * (px - v[0]) + e.sy * (py - v[1]);
        at[size_t(y) * size_t(w) + size_t(x)].push_back(e);
      }
  });
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      auto& c = at[size_t(y) * size_t(w) + size_t(x)];
      std::sort(c.begin(), c.end(), [](const Level& a, const Level& b) { return a.z < b.z; });
      std::vector<Level> keep;
      for (size_t i = 0; i < c.size(); i++) {
        if (!c[i].flat || (i + 1 < c.size() && c[i + 1].z - c[i].z < kHead && c[i + 1].z - c[i].z > 0.02f)) continue;
        if (!keep.empty() && c[i].z - keep.back().z < 0.05f) continue;
        float p[3] = {mid(x, g.gx0), mid(y, g.gy0), c[i].z};
        if (nav_locate(&g, p[0], p[1], p[2], 0.7f, false) >= 0 || on_rope(p)) continue;  // the game's own ground
        bool wall = false;
        for (float up : {0.45f, 1.1f})
          for (int k = 0; k < 4 && !wall; k++) {
            float a[3] = {p[0], p[1], p[2] + up}, b[3] = {p[0] + (k == 0 ? kSquare : k == 1 ? -kSquare : 0), p[1] + (k == 2 ? kSquare : k == 3 ? -kSquare : 0), p[2] + up};
            wall = s.hit(a, b);
          }
        if (!wall) keep.push_back(c[i]);
      }
      c.swap(keep);
    }
  // Squares of one height in a row and then in a block become one rectangle, up to 5 m long.
  constexpr int kMost = 10;
  auto find = [&](int x, int y, const Level& like) -> Level* {
    if (x >= w || y >= h) return nullptr;
    for (auto& e : at[size_t(y) * size_t(w) + size_t(x)])
      if (!e.used && std::fabs(e.z - like.z) < 0.02f && std::fabs(e.sx) < 0.01f && std::fabs(e.sy) < 0.01f) return &e;
    return nullptr;
  };
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++)
      for (auto& e : at[size_t(y) * size_t(w) + size_t(x)]) {
        if (e.used) continue;
        int nx = 1, ny = 1;
        const Level like = e;
        if (std::fabs(like.sx) < 0.01f && std::fabs(like.sy) < 0.01f) {
          while (nx < kMost && find(x + nx, y, like)) nx++;
          for (bool all = true; ny < kMost; ny++) {
            for (int k = 0; k < nx && all; k++) all = find(x + k, y + ny, like) != nullptr;
            if (!all) break;
          }
          for (int j = 0; j < ny; j++)
            for (int k = 0; k < nx; k++) find(x + k, y + j, like)->used = true;
        }
        e.used = true;
        float x0 = g.gx0 + float(x) * kSquare, y0 = g.gy0 + float(y) * kSquare, x1 = x0 + float(nx) * kSquare, y1 = y0 + float(ny) * kSquare;
        float cx = mid(x, g.gx0), cy = mid(y, g.gy0);
        auto put = [&](float px, float py) {
          float z = nx * ny > 1 ? like.z : like.z + like.sx * (px - cx) + like.sy * (py - cy);
          out.insert(out.end(), {px, py, z});
        };
        put(x0, y0), put(x1, y0), put(x1, y1);
        put(x0, y0), put(x1, y1), put(x0, y1);
      }
  return out;
}

std::vector<NavHop> find_hops(const NavGraph& g, const Solids& s, const std::vector<Hold>& holds) {
  std::vector<NavHop> out;
  std::vector<int> ofs(1, 0), nb, walk;  // which part of the map a triangle is in, on foot
  for (int t = 0; t < g.tris; t++) {
    for (int j = g.ofs[size_t(t)]; j < g.ofs[size_t(t) + 1]; j++)
      if (g.kind[size_t(j)] != 2) nb.push_back(g.nb[size_t(j)]);
    ofs.push_back(int(nb.size()));
  }
  nav_components(g.tris, ofs, nb, walk);
  constexpr float kStep = 1.3f;                   // as high as a bot gets up without its hands
  constexpr float kRunLow = 2.6f, kRunHigh = 3.4f;  // recorded runs up a wall: 3.0 to 3.3 m
  constexpr float kDrop = 5.0f, kGap = 3.4f, kClimb = 16.0f;
  // Room for a body all along: rays at both shoulders.
  auto open = [&](const float* a, const float* b, float up) {
    float dx = b[0] - a[0], dy = b[1] - a[1], l = std::max(0.01f, float(std::hypot(dx, dy)));
    for (float side : {-0.22f, 0.22f}) {
      float p[3] = {a[0] - dy / l * side, a[1] + dx / l * side, a[2] + up}, q[3] = {b[0] - dy / l * side, b[1] + dx / l * side, b[2] + up};
      if (s.hit(p, q)) return false;
    }
    return true;
  };
  // The holds by square of 2 m.
  std::unordered_map<int64_t, std::vector<size_t>> near_hold;
  auto square = [](float x, float y) { return (int64_t(std::floor(x / 2)) << 32) ^ int64_t(uint32_t(int32_t(std::floor(y / 2)))); };
  for (size_t i = 0; i < holds.size(); i++) {
    const Hold& e = holds[i];
    int n = int(std::hypot(e.b[0] - e.a[0], e.b[1] - e.a[1])) + 1;
    for (int k = 0; k <= n; k++) {
      auto& c = near_hold[square(e.a[0] + (e.b[0] - e.a[0]) * float(k) / float(n), e.a[1] + (e.b[1] - e.a[1]) * float(k) / float(n))];
      if (c.empty() || c.back() != i) c.push_back(i);
    }
  }
  // The way up a wall from hold to hold, from the ground at p to a roof whose edge is at `top`; (nx, ny) = away from
  // the wall. All limits are from recorded climbs: the run up the wall ends with the hands 3.8 to 4.35 m above the
  // street, one hand after the other gets 0.6 to 1.4 m further, a leap from the feet up to 3 m. Empty = no way.
  // wide: also up to 3 m along the edges, to a roof that starts where it comes out: `out` gets that place.
  auto climb = [&](const float* p, const float* top, float nx, float ny, bool wide, float* over) {
    struct Step {
      NavGrab g;
      float cost;
      int from;
      bool feet;  // the feet are on the wall too: what a leap and a quick pull up need
      bool done = false;
    };
    std::vector<NavGrab> at;
    std::vector<size_t> seen, edge;  // edge: which one each of them is on
    const float aside = wide ? 3.0f : 0.6f;
    const int cells = wide ? 2 : 1;
    for (int cy = -cells; cy <= cells; cy++)
      for (int cx = -cells; cx <= cells; cx++) {
        auto c = near_hold.find(square(top[0] + 2.0f * float(cx), top[1] + 2.0f * float(cy)));
        if (c == near_hold.end()) continue;
        for (size_t i : c->second) {
          const Hold& e = holds[i];
          if (e.out[0] * nx + e.out[1] * ny < 0.8f || std::max(e.a[2], e.b[2]) < p[2] + 3 || std::min(e.a[2], e.b[2]) > top[2] + 0.4f) continue;
          if (std::find(seen.begin(), seen.end(), i) != seen.end()) continue;
          seen.push_back(i);
          // Along the wall: the edge's piece in reach, and its point nearest to the way up.
          float sa = (e.a[0] - top[0]) * -ny + (e.a[1] - top[1]) * nx, sb = (e.b[0] - top[0]) * -ny + (e.b[1] - top[1]) * nx;
          float lo = std::min(sa, sb), hi = std::max(sa, sb), s = std::max(lo, std::min(hi, 0.0f));
          if (std::fabs(s) > aside) continue;
          auto add = [&](float s) {
            float f = hi - lo > 0.01f ? (s - sa) / (sb - sa) : 0.5f;
            NavGrab h;
            for (int k = 0; k < 3; k++) h.at[k] = e.a[k] + (e.b[k] - e.a[k]) * f;
            float depth = (h.at[0] - top[0]) * nx + (h.at[1] - top[1]) * ny;
            if (std::fabs(depth) > 1.2f) return;
            h.place = e.place;
            h.wall[0] = -e.out[0], h.wall[1] = -e.out[1];
            h.right = std::min(0.3f, hi - s), h.left = std::min(0.3f, s - lo);  // seen by who faces the wall: +s is to the right
            at.push_back(h), edge.push_back(i);
          };
          add(s);
          for (float way : {0.75f, -0.75f})
            for (float t = s + way; wide && std::fabs(t) <= aside && t > lo + 0.1f && t < hi - 0.1f; t += way) add(t);
        }
      }
    auto body = [](const NavGrab& h, float up, float* o) { o[0] = h.at[0] - h.wall[0] * 0.5f, o[1] = h.at[1] - h.wall[1] * 0.5f, o[2] = h.at[2] - 1.1f + up; };
    std::vector<Step> steps;
    auto along = [&](const NavGrab& h) { return (h.at[0] - top[0]) * -ny + (h.at[1] - top[1]) * nx; };
    for (auto& h : at)
      if (float up = h.at[2] - p[2]; up >= 3.7f && up <= 4.4f && std::fabs(along(h)) <= 0.6f) steps.push_back({h, 0, -1, true}), steps.back().g.move = NavGrab::Catch;
    std::vector<NavGrab> way;
    for (;;) {
      int best = -1;
      for (int i = 0; i < int(steps.size()); i++)
        if (!steps[size_t(i)].done && (best < 0 || steps[size_t(i)].cost < steps[size_t(best)].cost)) best = i;
      if (best < 0) return way;
      steps[size_t(best)].done = true;
      const Step now = steps[size_t(best)];
      if (wide && now.cost > 12) return way;
      if (now.g.at[2] > top[2] - 0.35f && (!wide || [&] {
            float x = now.g.at[0] + now.g.wall[0] * 0.5f, y = now.g.at[1] + now.g.wall[1] * 0.5f;
            int t = nav_locate(&g, x, y, now.g.at[2], 0.5f, false);
            if (t < 0) return false;
            over[0] = x, over[1] = y, over[2] = nav_height_in(&g, t, x, y);
            return std::fabs(over[2] - top[2]) < 0.3f;
          }())) {
        for (int i = best; i >= 0; i = steps[size_t(i)].from) way.push_back(steps[size_t(i)].g);
        std::reverse(way.begin(), way.end());
        return way;
      }
      size_t mine = 0;
      for (size_t i = 0; wide && i < at.size(); i++)
        if (!std::memcmp(at[i].at, now.g.at, sizeof now.g.at)) mine = i;
      for (auto& h : at) {
        float up = h.at[2] - now.g.at[2], away = std::hypot(h.at[0] - now.g.at[0], h.at[1] - now.g.at[1]);
        bool reach = up >= 0.55f && up <= 1.4f && away < 0.5f, leap = now.feet && up > 1.4f && up <= 3.0f && away < 0.5f;
        // Sideways only hanging by the hands: that's how it was recorded.
        bool side = wide && !now.feet && now.g.move == NavGrab::Reach && away > 0.3f && edge[size_t(&h - at.data())] == edge[mine];
        if (!reach && !leap && !side) continue;
        // About its seconds. Players leap less often than they reach.
        float cost = now.cost + (side ? nav_side_time(away) : !leap ? 0.67f : 1.5f) + away * 0.2f, a[3], b[3];
        auto known = std::find_if(steps.begin(), steps.end(), [&](const Step& x) { return x.feet == leap && !std::memcmp(x.g.at, h.at, sizeof h.at); });
        if (known != steps.end() && (known->done || known->cost <= cost)) continue;
        body(now.g, 0.3f, a), body(h, side ? 0.3f : 1.6f, b);
        if (s.hit(a, b)) continue;
        Step n{h, cost, best, leap};
        n.g.move = side ? NavGrab::Side : leap ? NavGrab::Leap : NavGrab::Reach;
        if (known != steps.end()) *known = n;
        else steps.push_back(n);
      }
    }
  };
  // Over the edge at `top` and down the wall to where a drop to the ground at p is no higher than recorded ones.
  auto down = [&](const float* p, const float* top, float nx, float ny) {
    std::vector<NavGrab> way;
    float z = top[2] + 0.2f, side = 0;
    for (;;) {
      if (!way.empty() && way.back().at[2] - 1.1f - p[2] < 4.4f) return way;
      const bool first = way.empty();
      NavGrab best;
      float most = 9;
      for (int cy = -1; cy <= 1; cy++)
        for (int cx = -1; cx <= 1; cx++) {
          auto c = near_hold.find(square(top[0] + 2.0f * float(cx), top[1] + 2.0f * float(cy)));
          if (c == near_hold.end()) continue;
          for (size_t i : c->second) {
            const Hold& e = holds[i];
            if (e.out[0] * nx + e.out[1] * ny < 0.8f) continue;
            float sa = (e.a[0] - top[0]) * -ny + (e.a[1] - top[1]) * nx, sb = (e.b[0] - top[0]) * -ny + (e.b[1] - top[1]) * nx;
            float lo = std::min(sa, sb), hi = std::max(sa, sb), at = std::max(lo, std::min(hi, side)), f = hi - lo > 0.01f ? (at - sa) / (sb - sa) : 0.5f;
            NavGrab h;
            for (int k = 0; k < 3; k++) h.at[k] = e.a[k] + (e.b[k] - e.a[k]) * f;
            float below = z - h.at[2], depth = (h.at[0] - top[0]) * nx + (h.at[1] - top[1]) * ny;
            if (std::fabs(at - side) > 0.45f || std::fabs(at) > 0.8f || below < (first ? 0.0f : 0.95f) || below > (first ? 0.45f : 1.45f)) continue;
            if (std::fabs(first ? depth : (h.at[0] - way.back().at[0]) * nx + (h.at[1] - way.back().at[1]) * ny) > (first ? 0.8f : 0.45f)) continue;
            // As far down as goes; the first one is the roof's own edge.
            float cost = std::fabs(at - side) + (first ? std::fabs(depth) + below : 1.45f - below);
            if (cost >= most) continue;
            h.move = first ? NavGrab::Catch : NavGrab::Reach;
            h.place = e.place;
            h.wall[0] = -e.out[0], h.wall[1] = -e.out[1];
            h.right = std::min(0.3f, hi - at), h.left = std::min(0.3f, at - lo);
            float a[3] = {h.at[0] + e.out[0] * 0.5f, h.at[1] + e.out[1] * 0.5f, z}, b[3] = {a[0], a[1], h.at[2] - 1.0f};
            if (s.hit(a, b)) continue;
            most = cost, best = h;
          }
        }
      if (most == 9) return std::vector<NavGrab>();
      way.push_back(best);
      z = best.at[2], side = (best.at[0] - top[0]) * -ny + (best.at[1] - top[1]) * nx;
    }
  };
  for (size_t i = 0; i + 6 <= g.border.size(); i += 6) {
    const float *a = &g.border[i], *b = a + 3;
    float dx = b[0] - a[0], dy = b[1] - a[1], l = std::hypot(dx, dy);
    if (l < 0.3f) continue;
    int parts = std::max(1, int(l / 1.2f));
    for (int k = 0; k < parts; k++) {
      float f = (float(k) + 0.5f) / float(parts), e[3] = {a[0] + dx * f, a[1] + dy * f, a[2] + (b[2] - a[2]) * f};
      for (float side : {1.0f, -1.0f}) {
        float nx = dy / l * side, ny = -dx / l * side;  // away from the ground this edge belongs to
        float top[3] = {0, 0, 0};
        int from = -1;
        for (float back : {0.4f, 0.2f}) {
          top[0] = e[0] - nx * back, top[1] = e[1] - ny * back;
          from = nav_locate(&g, top[0], top[1], e[2], 0.5f, false);
          if (from >= 0) break;
        }
        if (from < 0) continue;
        top[2] = nav_height_in(&g, from, top[0], top[1]);
        if (nav_locate(&g, e[0] + nx * 0.15f, e[1] + ny * 0.15f, e[2], 0.3f, false) >= 0) continue;  // no edge
        std::vector<int> met;
        for (float r = 0.35f; r <= kGap; r += r < 1.5f ? 0.3f : 0.5f) {
          float x = e[0] + nx * r, y = e[1] + ny * r;
          int cx = int(std::floor((x - g.gx0) / g.cell)), cy = int(std::floor((y - g.gy0) / g.cell));
          if (cx < 0 || cy < 0 || cx >= g.gw || cy >= g.gh) continue;
          for (int j = g.gofs[size_t(cy * g.gw + cx)]; j < g.gofs[size_t(cy * g.gw + cx + 1)]; j++) {
            int t = g.gtri[size_t(j)];
            const float *p = &g.tv[size_t(t) * 9], *q = p + 3, *w = p + 6;
            float d = (q[1] - w[1]) * (p[0] - w[0]) + (w[0] - q[0]) * (p[1] - w[1]);
            if (std::fabs(d) < 1e-6f) continue;
            float u = ((q[1] - w[1]) * (x - w[0]) + (w[0] - q[0]) * (y - w[1])) / d, v = ((w[1] - p[1]) * (x - w[0]) + (p[0] - w[0]) * (y - w[1])) / d;
            if (u < 0 || v < 0 || u + v > 1) continue;
            float z = u * p[2] + v * q[2] + (1 - u - v) * w[2], high = top[2] - z;  // of this edge above that ground
            if (high < -0.6f || high > (r > 1.5f ? kDrop : kClimb)) continue;  // the other way round is found from the other edge
            float low[3] = {x, y, z};
            // One hop per piece of edge and level.
            if (std::any_of(met.begin(), met.end(), [&](int m) { return std::fabs(nav_height_in(&g, m, x, y) - z) < 0.6f; })) continue;
            // Up in the open, then over the edge. Coming down is the same way back.
            float over[3] = {x, y, std::max(top[2], z)};
            float foot[3] = {x, y, z + 0.5f}, head[3] = {x, y, over[2] + 1.7f};
            if (s.hit(foot, head) || !open(over, top, 1.0f) || !open(over, top, 1.6f)) continue;
            met.push_back(t);
            auto add = [&](NavHop::Kind kind, int ta, const float* pa, int tb, const float* pb) {
              NavHop h;
              h.kind = kind, h.a = ta, h.b = tb;
              std::copy(pa, pa + 3, h.from), std::copy(pb, pb + 3, h.to);
              out.push_back(h);
              return &out.back();
            };
            if (std::fabs(high) <= 0.6f) {
              if (r < 0.9f && std::fabs(high) < 0.05f && walk[size_t(from)] == walk[size_t(t)]) continue;  // a crack in the mesh, no gap
              add(NavHop::Jump, from, top, t, low), add(NavHop::Jump, t, low, from, top);
              continue;
            }
            if (high <= kDrop) add(NavHop::Drop, from, top, t, low);
            else if (auto way = down(low, e, nx, ny); !way.empty() && r > 0.6f) add(NavHop::Down, from, top, t, low)->grabs = std::move(way);
            if (r > 1.5f) continue;
            if (high <= kStep) {
              add(NavHop::Step, t, low, from, top);
            } else {
              bool run = high >= kRunLow && high <= kRunHigh;
              std::vector<NavGrab> grabs;
              float over2[3] = {top[0], top[1], top[2]};
              if (!run && !holds.empty()) {
                grabs = climb(low, e, nx, ny, false, over2);
                if (grabs.empty()) grabs = climb(low, e, nx, ny, true, over2);
              }
              if (!run && grabs.empty()) continue;
              // The wall is straight ahead a metre above the ground; one to run up without holds, to near its top.
              float n[3], n2[3], at, chest[3] = {x, y, z + 1.0f}, wall[3] = {x - nx * (r + 0.6f), y - ny * (r + 0.6f), z + 1.0f};
              if (!s.hit(chest, wall, &at, n) || std::fabs(n[2]) > 0.3f || n[0] * nx + n[1] * ny < 0.9f) continue;
              float away = at * (r + 0.6f);
              chest[2] = wall[2] = z + high - 0.5f;
              if (run && (!s.hit(chest, wall, &at, n2) || std::fabs(at * (r + 0.6f) - away) > 0.4f)) continue;
              // Half a metre from the wall is where players start, or a little further where the ground ends before.
              float hl = std::hypot(n[0], n[1]), foot2[3] = {x, y, z};
              int ft = -1;
              for (float off : {0.5f, 0.6f, 0.75f}) {
                foot2[0] = x - nx * away + n[0] / hl * off, foot2[1] = y - ny * away + n[1] / hl * off;
                if ((ft = nav_locate(&g, foot2[0], foot2[1], z, 0.5f, false)) >= 0) break;
              }
              if (ft < 0) continue;
              const int roof = nav_locate(&g, over2[0], over2[1], over2[2], 0.5f, false);
              if (roof < 0) continue;
              NavHop* h = add(run ? NavHop::Run : NavHop::Climb, ft, foot2, roof, over2);
              h->grabs = std::move(grabs);
              h->wall[0] = -n[0] / hl, h->wall[1] = -n[1] / hl;
            }
          }
        }
      }
    }
  }
  return out;
}

std::vector<NavHop> find_lifts(const NavGraph& g, const Solids& s, const std::vector<RopeLift>& lifts) {
  std::vector<NavHop> out;
  for (auto& l : lifts) {
    // In the lift's own axes, from recorded rides: the rope is at (0, 1.35), one is let go over the roof at (0.7, -0.7).
    auto world = [&](float x, float y, float* p) { p[0] = l.at[0] + l.x[0] * x - l.x[1] * y, p[1] = l.at[1] + l.x[1] * x + l.x[0] * y; };
    float top[3];
    int b = -1;
    for (auto [x, y] : {std::pair{0.7f, -0.7f}, {0.4f, -1.0f}, {0.0f, -1.2f}, {0.7f, -1.4f}}) {
      world(x, y, top);
      for (float z = l.at[2] + l.up + 1; b < 0 && z > l.at[2] + l.up - 2; z -= 0.5f) b = nav_locate(&g, top[0], top[1], z, 0.6f, false);
      if (b >= 0) break;
    }
    if (b < 0) continue;
    top[2] = nav_height_in(&g, b, top[0], top[1]);
    // The foot is a box: 1.76 m wide, and as far in front. One jumps at its side from 1.3 m away.
    const float sides[3][4] = {{0, 1.76f, 0, 1}, {0.88f, 1.35f, 1, 0}, {-0.88f, 1.35f, -1, 0}};
    for (auto& side : sides) {
      NavHop h;
      h.kind = NavHop::Lift;
      world(side[0] + side[2] * 1.3f, side[1] + side[3] * 1.3f, h.from);
      h.a = nav_locate(&g, h.from[0], h.from[1], l.at[2], 1.0f, false);
      if (h.a < 0) continue;
      h.from[2] = nav_height_in(&g, h.a, h.from[0], h.from[1]);
      float edge[3], eye[3] = {h.from[0], h.from[1], h.from[2] + 1.5f};
      world(side[0] + side[2] * 0.15f, side[1] + side[3] * 0.15f, edge);
      edge[2] = l.at[2] + 1.5f;
      if (s.hit(eye, edge)) continue;
      h.b = b;
      std::copy(top, top + 3, h.to);
      h.wall[0] = -(l.x[0] * side[2] - l.x[1] * side[3]), h.wall[1] = -(l.x[1] * side[2] + l.x[0] * side[3]);
      h.lift = l.id;
      std::copy(l.at, l.at + 3, h.lift_at), std::copy(l.x, l.x + 2, h.lift_x);
      out.push_back(h);
    }
  }
  return out;
}

std::vector<NavHop> find_leaps(const NavGraph& g, const Solids& s, const std::vector<HayPlace>& beams, const std::vector<HayPlace>& hays) {
  std::vector<NavHop> out;
  for (auto& beam : beams) {
    NavHop h;
    h.kind = NavHop::Leap;
    std::copy(beam.at, beam.at + 3, h.beam), std::copy(beam.x, beam.x + 2, h.wall);
    const float *d = beam.x, edge[3] = {beam.at[0] + d[0] * kLeapEdge, beam.at[1] + d[1] * kLeapEdge, beam.at[2]};
    // The roof ends at the beam's root, or a little before it.
    for (float back : {0.25f, 0.5f, 0.8f, 0.0f, 1.2f}) {
      for (float side : {0.0f, 0.3f, -0.3f}) {
        h.from[0] = beam.at[0] - d[0] * back - d[1] * side, h.from[1] = beam.at[1] - d[1] * back + d[0] * side;
        if ((h.a = nav_locate(&g, h.from[0], h.from[1], beam.at[2], 0.7f, false)) >= 0) break;
      }
      if (h.a >= 0) break;
    }
    if (h.a < 0) continue;
    h.from[2] = nav_height_in(&g, h.a, h.from[0], h.from[1]);
    // The hay the beam points at: every beam of the maps has one 3 to 12 m ahead and up to 3 m aside.
    const HayPlace* hay = nullptr;
    float best = 14;
    for (auto& k : hays) {
      float x = k.at[0] - edge[0], y = k.at[1] - edge[1], ahead = x * d[0] + y * d[1], aside = std::fabs(y * d[0] - x * d[1]), l = std::hypot(x, y);
      if (ahead < 2 || aside > 3.5f || aside > 0.65f * ahead || k.at[2] > edge[2] - 4.5f || l > best) continue;
      best = l, hay = &k;
    }
    if (!hay) continue;
    const float land = leap_time(edge[2] - hay->at[2]);
    bool free = true;
    float last[3];
    leap_place(0.1f, edge, d, hay->at, last);
    for (float t = 0.25f; free && t < land - 0.05f; t += 0.15f) {
      float next[3];
      leap_place(t, edge, d, hay->at, next);
      free = next[2] < hay->at[2] + 2.5f || !s.hit(last, next);
      std::copy(next, next + 3, last);
    }
    if (!free) continue;
    // Out of the hay: straight on, else to the side it finds room on.
    const float ahead = std::atan2(hay->at[1] - edge[1], hay->at[0] - edge[0]);
    for (float turn : {0.0f, 0.7f, -0.7f, 1.4f, -1.4f, 2.2f, -2.2f, 3.1f}) {
      float x = hay->at[0] + std::cos(ahead + turn) * 2, y = hay->at[1] + std::sin(ahead + turn) * 2;
      if ((h.b = nav_locate(&g, x, y, hay->at[2], 1.0f, false)) < 0) continue;
      h.to[0] = x, h.to[1] = y, h.to[2] = nav_height_in(&g, h.b, x, y);
      const float up[3] = {hay->at[0], hay->at[1], hay->at[2] + 2.0f}, over[3] = {x, y, h.to[2] + 1.6f};
      if (!s.hit(up, over)) break;
      h.b = -1;
    }
    if (h.b < 0) continue;
    h.lift = hay->id;
    std::copy(hay->at, hay->at + 3, h.lift_at), std::copy(hay->x, hay->x + 2, h.lift_x);
    out.push_back(h);
  }
  return out;
}

namespace {

struct Place {
  int t;
  float at[3];
};

// The best places to stand within `far` metres: one per level.
std::vector<Place> stand_places(const NavGraph& g, const float* c, float near, float far, float below, float above, const std::function<bool(const float*)>& good) {
  std::vector<Place> found;
  std::vector<float> score;
  for (int r = 0; r < 24; r++)
    for (float d = near; d <= far; d += 0.5f) {
      float x = c[0] + std::cos(float(r) * 0.2618f) * d, y = c[1] + std::sin(float(r) * 0.2618f) * d;
      for (float z = c[2] - below; z <= c[2] + above; z += 1.0f) {
        Place p{nav_locate(&g, x, y, z, 0.6f, false), {x, y, 0}};
        if (p.t < 0) continue;
        p.at[2] = nav_height_in(&g, p.t, x, y);
        if (p.at[2] < c[2] - below || p.at[2] > c[2] + above || nav_clearance(&g, x, y, p.at[2], 0.3f) < 0.25f || !good(p.at)) continue;
        float cost = std::fabs(d - 2) + std::fabs(p.at[2] - c[2]) * 0.3f;
        size_t i = 0;
        while (i < found.size() && std::fabs(found[i].at[2] - p.at[2]) > 1.5f) i++;
        if (i == found.size()) found.push_back(p), score.push_back(cost);
        else if (cost < score[i]) found[i] = p, score[i] = cost;
      }
    }
  return found;
}

// Room for a body along a way given by its feet.
bool open_way(const Solids& s, const float* a, const float* b) {
  for (float up : {0.5f, 1.5f}) {
    float p[3] = {a[0], a[1], a[2] + up}, q[3] = {b[0], b[1], b[2] + up};
    if (s.hit(p, q)) return false;
  }
  return true;
}

// A jump or a fall from a to b: up a little first, down at the end.
bool open_arc(const Solids& s, const float* a, const float* b) {
  float top[3] = {(a[0] + b[0]) / 2, (a[1] + b[1]) / 2, std::max(a[2], b[2]) + 0.4f}, first[3] = {a[0], a[1], a[2] + 0.3f}, last[3] = {b[0], b[1], b[2] + 0.3f};
  return open_way(s, first, top) && open_way(s, top, last);
}

}  // namespace

std::vector<NavHop> find_lanterns(const NavGraph& g, const Solids& s, const std::vector<HayPlace>& lanterns, const std::vector<Hold>& holds) {
  std::vector<NavHop> out;
  struct Side {
    float way[2];     // along the wall, away from the corner
    NavGrab in, off;  // the beam's edge towards the lantern and the one away from it, both as one touches them
    bool any = false;
  };
  auto places = [&](const float* c, float near, float far, float below, float above, const std::function<bool(const float*)>& good) {
    return stand_places(g, c, near, far, below, above, good);
  };
  auto open = [&](const float* a, const float* b) { return open_way(s, a, b); };
  auto arc = [&](const float* a, const float* b) { return open_arc(s, a, b); };
  for (auto& l : lanterns) {
    float hands[3];
    lantern_hands(l, hands);
    const float low = hands[2] - kLanternBody;
    Side sides[2];
    for (int k = 0; k < 2; k++) {
      Side& e = sides[k];
      const float turn = k ? -0.70711f : 0.70711f;  // 135 degrees to either side of where the lantern points
      e.way[0] = -0.70711f * l.x[0] - turn * l.x[1], e.way[1] = turn * l.x[0] - 0.70711f * l.x[1];
      float best = 9;
      auto along = [&](const float* p) { return (p[0] - hands[0]) * e.way[0] + (p[1] - hands[1]) * e.way[1]; };
      auto aside = [&](const float* p) { return (p[1] - hands[1]) * e.way[0] - (p[0] - hands[0]) * e.way[1]; };
      for (auto& h : holds) {
        if (std::hypot(h.a[0] - hands[0], h.a[1] - hands[1]) > 9 || h.place < 0 || std::fabs(h.a[2] - h.b[2]) > 0.05f) continue;
        // An edge across the way, facing the lantern, 1.5 to 2.6 m long, where one passes by. Recorded: 4.2 and 5 m on, and
        // 0.1 m below and above the body.
        const float on = along(h.a), a = aside(h.a), b = aside(h.b), f = std::fabs(a - b) < 0.1f ? 0.5f : a / (a - b);
        if (h.out[0] * e.way[0] + h.out[1] * e.way[1] > -0.95f || std::fabs(on - along(h.b)) > 0.15f || on < 2.4f || on > 5.6f) continue;
        if (std::fabs(a - b) < 1.5f || std::fabs(a - b) > 2.6f || f < 0.1f || f > 0.9f || std::fabs(h.a[2] - low) > 0.8f) continue;
        const Hold* other = nullptr;  // its other side: that makes it a beam
        for (auto& o : holds)
          if (o.place == h.place && o.out[0] * e.way[0] + o.out[1] * e.way[1] > 0.95f && along(o.a) - on > 0.05f && along(o.a) - on < 0.4f &&
              std::fabs(o.a[2] - h.a[2]) < 0.05f && std::fabs(std::fabs(aside(o.a) - aside(o.b)) - std::fabs(a - b)) < 0.3f)
            other = &o;
        if (!other || std::fabs(on - 4.5f) >= best) continue;
        best = std::fabs(on - 4.5f), e.any = true;
        for (int q = 0; q < 3; q++) e.in.at[q] = h.a[q] + (h.b[q] - h.a[q]) * f;
        std::copy(e.in.at, e.in.at + 3, e.off.at);
        const float wide = along(other->a) - on;
        e.off.at[0] += e.way[0] * wide, e.off.at[1] += e.way[1] * wide;
        e.in.place = e.off.place = h.place;
        e.off.wall[0] = -e.way[0], e.off.wall[1] = -e.way[1];
        // The ends as somebody sees them who comes from the lantern: left is where aside is more.
        e.in.wall[0] = e.way[0], e.in.wall[1] = e.way[1];
        e.in.left = std::max(a, b), e.in.right = -std::min(a, b);
      }
    }
    for (int k = 0; k < 2; k++) {
      const Side &one = sides[k], &two = sides[1 - k];
      if (!one.any) continue;
      const float in[2] = {-one.way[0], -one.way[1]};
      const float under[3] = {hands[0], hands[1], low};
      if (!open(one.in.at, under)) continue;
      const auto starts = places(one.in.at, 1.0f, 3.6f, 0.8f, 5.0f, [&](const float* p) { return arc(p, one.in.at); });
      if (starts.empty()) continue;
      NavGrab run = one.in;  // now seen by who runs the other way
      run.wall[0] = in[0], run.wall[1] = in[1];
      std::swap(run.left, run.right);
      auto add = [&](NavHop::Kind kind, const Place& to) {
        for (auto& p : starts) {
          if (std::fabs(p.at[2] - to.at[2]) < 1 && std::hypot(p.at[0] - to.at[0], p.at[1] - to.at[1]) < 4) continue;
          NavHop h;
          h.kind = kind, h.a = p.t, h.b = to.t;
          std::copy(p.at, p.at + 3, h.from), std::copy(to.at, to.at + 3, h.to);
          std::copy(in, in + 2, h.wall);
          h.lift = l.id;
          std::copy(l.at, l.at + 3, h.lift_at), std::copy(l.x, l.x + 2, h.lift_x);
          // One comes down on the side one jumps from.
          const bool behind = (p.at[0] - one.off.at[0]) * one.way[0] + (p.at[1] - one.off.at[1]) * one.way[1] > -0.1f;
          NavGrab touch = behind ? one.off : one.in;
          h.grabs = {touch, run};
          if (kind == NavHop::Turn) h.grabs.push_back(two.in);
          out.push_back(h);
        }
      };
      if (two.any) {
        float last[3] = {under[0], under[1], under[2]};
        bool room = true;
        for (float t = 0.1f; room && t < kTurnLand; t += 0.1f) {
          float next[3];
          turn_place(t, hands, in, two.way, two.in.at, next);
          room = open(last, next);
          std::copy(next, next + 3, last);
        }
        if (room)
          for (auto& to : places(two.in.at, 1.0f, 3.5f, 6.0f, 0.3f, [&](const float* p) { return arc(two.in.at, p); })) add(NavHop::Turn, to);
      }
      float last[3];
      far_place(0, hands, in, last);
      for (float t = 0.1f; t < 2.6f; t += 0.1f) {
        float next[3];
        far_place(t, hands, in, next);
        if (t > 0.7f) {
          const int tri = nav_locate(&g, next[0], next[1], next[2] + 0.4f, 0.6f, false);
          if (tri >= 0) {
            Place to{tri, {next[0], next[1], nav_height_in(&g, tri, next[0], next[1])}};
            if (to.at[2] >= next[2] - 0.1f) {
              if (nav_clearance(&g, next[0], next[1], to.at[2], 0.4f) > 0.3f) add(NavHop::Far, to);
              break;
            }
          }
        }
        if (next[2] < low - 8 || !open(last, next)) break;
        std::copy(next, next + 3, last);
      }
    }
  }
  return out;
}

std::vector<NavHop> find_poles(const NavGraph& g, const Solids& s, const std::vector<HayPlace>& poles) {
  std::vector<NavHop> out;
  for (auto& p : poles) {
    float hands[3], floor;
    pole_hands(p, hands);
    const float hang[3] = {hands[0], hands[1], hands[2] - kPoleBody};
    // The body hangs free, not on the ground.
    if (const int under = nav_locate(&g, hang[0], hang[1], hang[2], 0.8f, false); under >= 0) {
      floor = nav_height_in(&g, under, hang[0], hang[1]);
      if (floor > hang[2] - 0.5f && floor < hands[2]) continue;
    }
    for (float side : {1.0f, -1.0f}) {
      const float d[2] = {-p.x[1] * side, p.x[0] * side};  // the way one swings
      auto on = [&](const float* q) { return (q[0] - hands[0]) * d[0] + (q[1] - hands[1]) * d[1]; };
      auto aside = [&](const float* q) { return std::fabs((q[1] - hands[1]) * d[0] - (q[0] - hands[0]) * d[1]); };
      // Recorded jumps: 2.1 to 5.5 m, with the pole from 0.7 m below to 1.9 m above the feet.
      const auto starts = stand_places(g, hands, 2.0f, 5.5f, 2.0f, 0.8f, [&](const float* q) {
        if (on(q) > -1.9f || aside(q) > -0.35f * on(q)) return false;
        const float near[3] = {hands[0] - d[0] * 0.5f, hands[1] - d[1] * 0.5f, hang[2] + 0.4f}, first[3] = {q[0], q[1], q[2] + 0.3f};
        return open_way(s, first, near);
      });
      if (starts.empty()) continue;
      // Recorded swings: up to 5.7 m on, from 1.1 m above the body to 3.6 m below it.
      const auto ends = stand_places(g, hang, 2.0f, 6.0f, 5.0f, 1.0f, [&](const float* q) {
        if (on(q) < 1.9f || aside(q) > 0.35f * on(q)) return false;
        const float time = pole_swing_time(hands, q);
        float last[3] = {hang[0], hang[1], hang[2]};
        for (float t = kPoleWind + 0.1f; t < time - 0.05f; t += 0.1f) {
          float next[3];
          pole_swing_place(t, hands, q, next);
          if (!open_way(s, last, next)) return false;
          std::copy(next, next + 3, last);
        }
        return true;
      });
      for (auto& a : starts)
        for (auto& b : ends) {
          if (nav_walkable(&g, a.at, b.at)) continue;
          NavHop h;
          h.kind = NavHop::Pole, h.a = a.t, h.b = b.t;
          std::copy(a.at, a.at + 3, h.from), std::copy(b.at, b.at + 3, h.to);
          std::copy(d, d + 2, h.wall);
          h.lift = p.id;
          std::copy(p.at, p.at + 3, h.lift_at), std::copy(p.x, p.x + 2, h.lift_x);
          out.push_back(h);
        }
    }
  }
  return out;
}

std::vector<NavHop> find_ropes(const NavGraph& g, const Solids& s, const std::vector<HayPlace>& ropes, const std::vector<Hold>& holds,
                               const std::vector<NavPlace>& places) {
  std::vector<NavHop> out;
  for (auto& rope : ropes) {
    const std::vector<NavGrab> line = rope_line(rope, holds, places);
    if (line.empty()) continue;
    const float d[2] = {-rope.x[1], rope.x[0]};
    std::vector<Place> ends[2];
    for (int k = 0; k < 2; k++) {
      const NavGrab& e = k ? line.back() : line.front();
      const float way = k ? 1.0f : -1.0f;
      ends[k] = stand_places(g, e.at, 0.0f, 2.5f, 0.8f, 0.8f, [&](const float* p) {
        return ((p[0] - e.at[0]) * d[0] + (p[1] - e.at[1]) * d[1]) * way > -0.3f && open_way(s, p, e.at);
      });
    }
    bool room = true;
    for (size_t i = 1; i < line.size(); i++) room &= open_way(s, line[i - 1].at, line[i].at);
    if (!room) continue;
    for (int k = 0; k < 2; k++)
      for (auto& a : ends[k])
        for (auto& b : ends[1 - k]) {
          NavHop h;
          h.kind = NavHop::Rope, h.a = a.t, h.b = b.t;
          std::copy(a.at, a.at + 3, h.from), std::copy(b.at, b.at + 3, h.to);
          h.wall[0] = k ? -d[0] : d[0], h.wall[1] = k ? -d[1] : d[1];
          h.lift = rope.id;
          std::copy(rope.at, rope.at + 3, h.lift_at), std::copy(rope.x, rope.x + 2, h.lift_x);
          h.grabs = line;
          if (k) std::reverse(h.grabs.begin(), h.grabs.end());
          for (auto& q : h.grabs) std::copy(h.wall, h.wall + 2, q.wall), q.left = q.right = 0;
          out.push_back(h);
        }
  }
  return out;
}

std::vector<bool> nav_reached(const NavGraph& g, const std::vector<NavHop>& hops) {
  std::vector<std::vector<int>> to(size_t(g.tris));
  std::vector<int> ofs(1, 0), nb, walk, open;
  for (int t = 0; t < g.tris; t++) {
    for (int j = g.ofs[size_t(t)]; j < g.ofs[size_t(t) + 1]; j++)
      if (g.kind[size_t(j)] != 2) nb.push_back(g.nb[size_t(j)]), to[size_t(t)].push_back(nb.back());
    ofs.push_back(int(nb.size()));
  }
  for (auto& h : hops) to[size_t(h.a)].push_back(h.b);
  std::vector<int> size(size_t(nav_components(g.tris, ofs, nb, walk)), 0);
  std::vector<bool> in(size_t(g.tris), false);
  if (size.empty()) return in;
  for (int t = 0; t < g.roofs_from; t++) size[size_t(walk[size_t(t)])]++;
  int streets = int(std::max_element(size.begin(), size.end()) - size.begin());
  for (int t = 0; t < g.tris; t++)
    if (walk[size_t(t)] == streets) in[size_t(t)] = true, open.push_back(t);
  while (!open.empty()) {
    int t = open.back();
    open.pop_back();
    for (int u : to[size_t(t)])
      if (!in[size_t(u)]) in[size_t(u)] = true, open.push_back(u);
  }
  return in;
}

}  // namespace acr::bots
