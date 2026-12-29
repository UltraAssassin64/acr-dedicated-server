// Navmesh route graph for bots: plain data in, A* routes out. No game memory access here, so the same code runs
// in the injector (fed from the game's NavMeshManager objects) and in offline tests (fed from a `nav dump`).
//
// Links between triangles:
//  - walk: two triangles share an edge (vertex positions rounded to 5 cm);
//  - seam: an edge nobody shares lies along another triangle's open edge (meshes of neighbouring map parts meet
//    with different vertices: overlap >= 0.2 m, <= 0.15 m apart sideways, <= 0.6 m in height);
//  - jump: the game's meta links (climbs, drops, jumps between ledges) list triangles on both sides; we link the
//    ones that are in different walkable parts and within 12 m. A bot crosses a jump link with freerun.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <queue>
#include <unordered_map>
#include <utility>
#include <vector>

// A way from one level to another that isn't walking (solid.h finds them): from and to are both on the ground.
// Something to hold on to in a climb.
struct NavGrab {
  enum Move : uint8_t { Catch, Reach, Leap, Side };  // from a run up the wall, one hand after the other, a jump from the feet, along the same edge
  uint8_t move = Reach;
  int place = -1;        // the object it belongs to (NavPlace)
  float at[3] = {};      // where the hands go
  float wall[2] = {};    // which way the wall is
  float left = 0, right = 0;  // how far the edge goes on to either side, up to 0.3 m
};

// Where an object of the map stands. Hands and feet on a wall are told to the other games in its own axes.
struct NavPlace {
  uint32_t id = 0;
  float m[12] = {};  // the first three rows of its matrix and its place
};

struct NavHop {
  // Up a low step, running up a wall, down, over a gap, from hold to hold, on a lift's rope, off a beam into hay, over
  // the edge and down from hold to hold until one can drop, onto a beam and round a corner lantern to the next beam and off
  // it, or past the lantern in one long jump, or to a pole, and with a swing off it on the other side, or over a
  // rope between two roofs.
  enum Kind : uint8_t { Step, Run, Drop, Jump, Climb, Lift, Leap, Down, Turn, Far, Pole, Rope };
  bool by_object() const { return kind == Lift || kind == Leap || kind == Turn || kind == Far || kind == Pole || kind == Rope; }
  uint8_t kind = Step;
  int a = -1, b = -1;  // the triangles
  float from[3] = {}, to[3] = {};
  float wall[2] = {};  // Run, Climb: which way the wall is
  // Climb, Down: every hold on the way. Turn, Far: where one lands on the beam, where one runs off it (wall = which way),
  // and for a turn where one lands on the next beam (wall = which way one comes). Rope: every point of it. left, right = to the beam's ends there.
  std::vector<NavGrab> grabs;
  uint32_t lift = 0;           // Lift: its object's id, place and first axis (`wall` = which way one jumps at it). Leap: the hay's. Turn, Far: the lantern's
  float lift_at[3] = {}, lift_x[2] = {};
  float beam[3] = {};          // Leap: the root of the beam; `wall` = which way it points
};

struct NavInput {
  std::vector<float> tv;                // 9 floats per triangle: its 3 vertices
  std::vector<std::vector<int>> links;  // meta links: triangle indices (into tv) of their elements
  int roofs_from = -1;                  // the triangles from here on are ours (find_roofs), not the game's
};

struct NavGraph {
  std::vector<float> tv;      // 9 floats per triangle: its 3 vertices
  std::vector<float> c;       // 3 per triangle: centre
  std::vector<int> ofs, nb;   // neighbours of t: nb[ofs[t] .. ofs[t + 1])
  std::vector<float> portal;  // 3 per nb entry: middle of the shared edge (a jump: the far triangle's centre)
  std::vector<float> ends;    // 6 per nb entry: the two ends of the shared edge (a jump: both the far centre)
  std::vector<uint8_t> kind;  // per nb entry: 0 walk, 1 seam, 2 jump
  std::vector<int> comp;      // connected part of each triangle (all link kinds)
  float gx0 = 0, gy0 = 0, cell = 4.0f;
  int gw = 0, gh = 0;
  std::vector<int> gofs, gtri;  // grid cell -> triangles touching it
  std::vector<float> border;    // 6 per piece: where the walkable ground ends (walls, corners, ledges)
  std::vector<int> bofs, bseg;  // grid cell -> border pieces in it
  std::vector<NavPlace> places;  // what the holds of the hops belong to
  std::vector<NavHop> hops;     // sorted by the triangle they start on
  std::vector<int> hofs;        // the hops of t: hops[hofs[t] .. hofs[t + 1]); empty without hops
  int roofs_from = 0;           // the first triangle that isn't the game's own (tris without any)
  std::vector<int> hcomp;       // connected part of each triangle, on foot and by hops
  int tris = 0, links = 0, seams = 0, jumps = 0, managers = 0, comps = 0, walk_comps = 0, metalinks = 0;
  int main_comp = -1;  // the part with the most triangles (the map's streets and roofs joined by jumps)
  uint32_t build_ms = 0;
};

struct NavAStar {  // search buffers (one per thread that plans)
  std::vector<float> gs, at;  // cost so far; where the path enters the triangle (3 per triangle)
  std::vector<int> came, came_j;
  std::vector<uint32_t> stamp;
  std::vector<uint8_t> off;  // 1 per triangle that isn't in play (Deathmatch); empty = the whole map is
  bool walls = false;        // walls bound it, so the triangles they cut are partly in play: `shut` has them
  uint32_t cur = 0;
};

inline uint64_t nav_vkey(const float* p) {
  int64_t x = static_cast<int64_t>(floorf(p[0] * 20.0f + 0.5f)), y = static_cast<int64_t>(floorf(p[1] * 20.0f + 0.5f)),
          z = static_cast<int64_t>(floorf(p[2] * 20.0f + 0.5f));
  return (static_cast<uint64_t>(x) & 0x1fffff) | ((static_cast<uint64_t>(y) & 0x1fffff) << 21) |
         ((static_cast<uint64_t>(z) & 0x1fffff) << 42);
}

inline int nav_components(int n, const std::vector<int>& ofs, const std::vector<int>& nb, std::vector<int>& comp) {
  comp.assign(n, -1);
  int comps = 0;
  std::vector<int> st;
  for (int t = 0; t < n; ++t) {
    if (comp[t] >= 0) continue;
    int id = comps++;
    st.push_back(t);
    comp[t] = id;
    while (!st.empty()) {
      int u = st.back();
      st.pop_back();
      for (int j = ofs[u]; j < ofs[u + 1]; ++j)
        if (comp[nb[j]] < 0) { comp[nb[j]] = id; st.push_back(nb[j]); }
    }
  }
  return comps;
}

struct NavPair {
  int a, b;
  float mid[3], e0[3], e1[3];  // the shared edge: middle and ends
  uint8_t kind;
};

inline void nav_csr(NavGraph* g, const std::vector<NavPair>& pairs) {
  int n = g->tris;
  g->ofs.assign(n + 1, 0);
  for (auto& p : pairs) { g->ofs[p.a + 1]++; g->ofs[p.b + 1]++; }
  for (int t = 0; t < n; ++t) g->ofs[t + 1] += g->ofs[t];
  g->nb.resize(g->ofs[n]);
  g->kind.resize(g->ofs[n]);
  g->portal.resize(g->ofs[n] * 3);
  g->ends.resize(g->ofs[n] * 6);
  std::vector<int> fill(g->ofs.begin(), g->ofs.end() - 1);
  for (auto& p : pairs) {
    int ia = fill[p.a]++, ib = fill[p.b]++;
    g->nb[ia] = p.b;
    g->nb[ib] = p.a;
    g->kind[ia] = g->kind[ib] = p.kind;
    if (p.kind == 2) {  // a jump: aim at the far triangle
      memcpy(&g->portal[ia * 3], &g->c[p.b * 3], 12);
      memcpy(&g->portal[ib * 3], &g->c[p.a * 3], 12);
      for (int k = 0; k < 2; ++k) {
        memcpy(&g->ends[ia * 6 + k * 3], &g->c[p.b * 3], 12);
        memcpy(&g->ends[ib * 6 + k * 3], &g->c[p.a * 3], 12);
      }
    } else {
      memcpy(&g->portal[ia * 3], p.mid, 12);
      memcpy(&g->portal[ib * 3], p.mid, 12);
      for (int i : {ia, ib}) {
        memcpy(&g->ends[i * 6], p.e0, 12);
        memcpy(&g->ends[i * 6 + 3], p.e1, 12);
      }
    }
  }
}

inline void nav_set_hops(NavGraph* g, std::vector<NavHop> hops) {
  int n = g->tris;
  hops.erase(std::remove_if(hops.begin(), hops.end(), [&](const NavHop& h) { return h.a < 0 || h.b < 0 || h.a >= n || h.b >= n; }), hops.end());
  std::stable_sort(hops.begin(), hops.end(), [](const NavHop& x, const NavHop& y) { return x.a < y.a; });
  g->hops.swap(hops);
  g->hofs.assign(n + 1, 0);
  for (auto& h : g->hops) g->hofs[h.a + 1]++;
  for (int t = 0; t < n; ++t) g->hofs[t + 1] += g->hofs[t];
  std::vector<std::vector<int>> beside(n);
  for (int t = 0; t < n; ++t)
    for (int j = g->ofs[t]; j < g->ofs[t + 1]; ++j)
      if (g->kind[j] != 2) beside[t].push_back(g->nb[j]);
  for (auto& h : g->hops) beside[h.a].push_back(h.b), beside[h.b].push_back(h.a);
  std::vector<int> ofs(1, 0), nb;
  for (auto& v : beside) nb.insert(nb.end(), v.begin(), v.end()), ofs.push_back(static_cast<int>(nb.size()));
  nav_components(n, ofs, nb, g->hcomp);
}

// Fills border/bofs/bseg: every piece of a triangle's edge that no walk link or seam covers.
inline void nav_borders(NavGraph* g) {
  g->border.clear();
  std::vector<std::pair<float, float>> open, rest;
  for (int t = 0; t < g->tris; ++t)
    for (int e = 0; e < 3; ++e) {
      const float* a = &g->tv[t * 9 + e * 3];
      const float* b = &g->tv[t * 9 + ((e + 1) % 3) * 3];
      float L = sqrtf((b[0] - a[0]) * (b[0] - a[0]) + (b[1] - a[1]) * (b[1] - a[1]));
      if (L < 0.01f) continue;
      float ux = (b[0] - a[0]) / L, uy = (b[1] - a[1]) / L;
      open.assign(1, {0.0f, L});
      for (int j = g->ofs[t]; j < g->ofs[t + 1] && !open.empty(); ++j) {
        if (g->kind[j] == 2) continue;
        const float* c = &g->ends[j * 6];
        const float* d = c + 3;
        if (fabsf((c[1] - a[1]) * ux - (c[0] - a[0]) * uy) > 0.16f ||
            fabsf((d[1] - a[1]) * ux - (d[0] - a[0]) * uy) > 0.16f)
          continue;
        float p = (c[0] - a[0]) * ux + (c[1] - a[1]) * uy, q = (d[0] - a[0]) * ux + (d[1] - a[1]) * uy;
        float lo = std::min(p, q) - 0.02f, hi = std::max(p, q) + 0.02f;
        rest.clear();
        for (auto& o : open) {
          if (hi <= o.first || lo >= o.second) { rest.push_back(o); continue; }
          if (lo > o.first) rest.push_back({o.first, lo});
          if (hi < o.second) rest.push_back({hi, o.second});
        }
        open.swap(rest);
      }
      for (auto& o : open) {
        if (o.second - o.first < 0.05f) continue;
        for (float f : {o.first / L, o.second / L})
          for (int k = 0; k < 3; ++k) g->border.push_back(a[k] + (b[k] - a[k]) * f);
      }
    }
  int n = static_cast<int>(g->border.size() / 6);
  g->bofs.assign(g->gw * g->gh + 1, 0);
  std::vector<int> fill;
  for (int pass = 0; pass < 2; ++pass) {
    if (pass == 1) {
      for (size_t i = 1; i < g->bofs.size(); ++i) g->bofs[i] += g->bofs[i - 1];
      g->bseg.resize(g->bofs.back());
      fill.assign(g->bofs.begin(), g->bofs.end() - 1);
    }
    for (int s = 0; s < n; ++s) {
      const float* v = &g->border[s * 6];
      int cx0 = static_cast<int>((fminf(v[0], v[3]) - g->gx0) / g->cell);
      int cx1 = static_cast<int>((fmaxf(v[0], v[3]) - g->gx0) / g->cell);
      int cy0 = static_cast<int>((fminf(v[1], v[4]) - g->gy0) / g->cell);
      int cy1 = static_cast<int>((fmaxf(v[1], v[4]) - g->gy0) / g->cell);
      for (int cy = std::max(0, cy0); cy <= cy1 && cy < g->gh; ++cy)
        for (int cx = std::max(0, cx0); cx <= cx1 && cx < g->gw; ++cx) {
          int ci = cy * g->gw + cx;
          if (pass == 0) g->bofs[ci + 1]++;
          else g->bseg[fill[ci]++] = s;
        }
    }
  }
}

inline NavGraph* nav_build_graph(NavInput& in) {
  NavGraph* g = new NavGraph;
  g->tv.swap(in.tv);
  int n = static_cast<int>(g->tv.size() / 9);
  g->tris = n;
  g->roofs_from = in.roofs_from >= 0 ? in.roofs_from : n;
  g->c.resize(n * 3);
  float mn[2] = {1e9f, 1e9f}, mx[2] = {-1e9f, -1e9f};
  for (int t = 0; t < n; ++t) {
    const float* v = &g->tv[t * 9];
    for (int a = 0; a < 3; ++a) g->c[t * 3 + a] = (v[a] + v[3 + a] + v[6 + a]) / 3;
    for (int j = 0; j < 3; ++j) {
      mn[0] = fminf(mn[0], v[j * 3]); mx[0] = fmaxf(mx[0], v[j * 3]);
      mn[1] = fminf(mn[1], v[j * 3 + 1]); mx[1] = fmaxf(mx[1], v[j * 3 + 1]);
    }
  }
  std::vector<NavPair> pairs;
  // walk: shared edges
  std::vector<uint8_t> shared(static_cast<size_t>(n) * 3, 0);
  {
    std::unordered_map<uint64_t, int> first;  // edge key -> triangle * 3 + edge
    first.reserve(static_cast<size_t>(n) * 2);
    for (int t = 0; t < n; ++t)
      for (int e = 0; e < 3; ++e) {
        const float* v0 = &g->tv[t * 9 + e * 3];
        const float* v1 = &g->tv[t * 9 + ((e + 1) % 3) * 3];
        uint64_t k1 = nav_vkey(v0), k2 = nav_vkey(v1);
        if (k1 == k2) { shared[t * 3 + e] = 1; continue; }
        if (k1 > k2) std::swap(k1, k2);
        uint64_t key = k1 * 0x9E3779B97F4A7C15ull ^ (k2 + 0x7f4a7c15ull + (k1 << 6) + (k1 >> 2));
        auto it = first.find(key);
        if (it == first.end()) {
          first.emplace(key, t * 3 + e);
        } else if (it->second / 3 != t) {
          NavPair p = {it->second / 3, t, {(v0[0] + v1[0]) / 2, (v0[1] + v1[1]) / 2, (v0[2] + v1[2]) / 2},
                       {v0[0], v0[1], v0[2]}, {v1[0], v1[1], v1[2]}, 0};
          pairs.push_back(p);
          shared[it->second] = shared[t * 3 + e] = 1;
        }
      }
  }
  g->links = static_cast<int>(pairs.size());
  // seams: open edges lying along each other
  {
    const float C = 2.0f;
    std::unordered_map<uint64_t, std::vector<int>> cells;
    auto ckey = [](int x, int y) { return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) | static_cast<uint32_t>(y); };
    std::vector<int> open;
    for (int k = 0; k < n * 3; ++k)
      if (!shared[k]) open.push_back(k);
    for (size_t oi = 0; oi < open.size(); ++oi) {
      int t = open[oi] / 3, e = open[oi] % 3;
      const float* a = &g->tv[t * 9 + e * 3];
      const float* b = &g->tv[t * 9 + ((e + 1) % 3) * 3];
      float L = sqrtf((b[0] - a[0]) * (b[0] - a[0]) + (b[1] - a[1]) * (b[1] - a[1]));
      int steps = static_cast<int>(L / C) + 1;
      uint64_t last = ~0ull;
      for (int s = 0; s <= steps; ++s) {
        float x = a[0] + (b[0] - a[0]) * s / steps, y = a[1] + (b[1] - a[1]) * s / steps;
        uint64_t k = ckey(static_cast<int>(floorf(x / C)), static_cast<int>(floorf(y / C)));
        if (k == last) continue;
        last = k;
        auto& v = cells[k];
        if (v.empty() || v.back() != static_cast<int>(oi)) v.push_back(static_cast<int>(oi));
      }
    }
    std::unordered_map<uint64_t, char> done;
    for (auto& cell : cells) {
      auto& v = cell.second;
      for (size_t i = 0; i < v.size(); ++i)
        for (size_t j = i + 1; j < v.size(); ++j) {
          int e1 = open[v[i]], e2 = open[v[j]];
          int t1 = e1 / 3, t2 = e2 / 3;
          if (t1 == t2 || (t1 >= g->roofs_from) != (t2 >= g->roofs_from)) continue;  // onto our roofs only by hops
          uint64_t pk = (static_cast<uint64_t>(std::min(e1, e2)) << 32) | static_cast<uint32_t>(std::max(e1, e2));
          if (!done.emplace(pk, 1).second) continue;
          const float* a = &g->tv[t1 * 9 + (e1 % 3) * 3];
          const float* b = &g->tv[t1 * 9 + ((e1 % 3 + 1) % 3) * 3];
          const float* c = &g->tv[t2 * 9 + (e2 % 3) * 3];
          const float* d = &g->tv[t2 * 9 + ((e2 % 3 + 1) % 3) * 3];
          float dx = b[0] - a[0], dy = b[1] - a[1], L = sqrtf(dx * dx + dy * dy);
          if (L < 1e-3f) continue;
          float ux = dx / L, uy = dy / L;
          float t1p = (c[0] - a[0]) * ux + (c[1] - a[1]) * uy, s1 = -(c[0] - a[0]) * uy + (c[1] - a[1]) * ux;
          float t2p = (d[0] - a[0]) * ux + (d[1] - a[1]) * uy, s2 = -(d[0] - a[0]) * uy + (d[1] - a[1]) * ux;
          if (fabsf(s1) > 0.15f || fabsf(s2) > 0.15f || fabsf(t2p - t1p) < 1e-4f) continue;
          float lo = std::max(0.0f, std::min(t1p, t2p)), hi = std::min(L, std::max(t1p, t2p));
          if (hi - lo < 0.2f) continue;
          float tm = (lo + hi) / 2;
          float za = a[2] + (b[2] - a[2]) * tm / L;
          float zc = c[2] + (d[2] - c[2]) * (tm - t1p) / (t2p - t1p);
          if (fabsf(za - zc) > 0.6f) continue;
          float dzl = (b[2] - a[2]) / L;
          NavPair p = {t1, t2, {a[0] + ux * tm, a[1] + uy * tm, za},
                       {a[0] + ux * lo, a[1] + uy * lo, a[2] + dzl * lo},
                       {a[0] + ux * hi, a[1] + uy * hi, a[2] + dzl * hi}, 1};
          pairs.push_back(p);
          ++g->seams;
        }
    }
  }
  nav_csr(g, pairs);
  g->walk_comps = nav_components(n, g->ofs, g->nb, g->comp);
  // jumps: meta link elements in different walkable parts
  g->metalinks = static_cast<int>(in.links.size());
  {
    std::unordered_map<uint64_t, char> done;
    for (auto& L : in.links)
      for (size_t i = 0; i < L.size(); ++i)
        for (size_t j = i + 1; j < L.size(); ++j) {
          int a = L[i], b = L[j];
          if (a < 0 || b < 0 || a >= n || b >= n || g->comp[a] == g->comp[b]) continue;
          const float* pa = &g->c[a * 3];
          const float* pb = &g->c[b * 3];
          float dx = pb[0] - pa[0], dy = pb[1] - pa[1], dz = pb[2] - pa[2];
          if (dx * dx + dy * dy > 144.0f || fabsf(dz) > 12.0f) continue;
          uint64_t pk = (static_cast<uint64_t>(std::min(a, b)) << 32) | static_cast<uint32_t>(std::max(a, b));
          if (!done.emplace(pk, 1).second) continue;
          NavPair p = {a, b, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, 2};
          pairs.push_back(p);
          ++g->jumps;
        }
  }
  if (g->jumps) nav_csr(g, pairs);
  g->comps = nav_components(n, g->ofs, g->nb, g->comp);
  {
    std::vector<int> cnt(g->comps, 0);
    for (int t = 0; t < n; ++t) cnt[g->comp[t]]++;
    for (int k = 0; k < g->comps; ++k)
      if (g->main_comp < 0 || cnt[k] > cnt[g->main_comp]) g->main_comp = k;
  }
  // grid
  if (n) {
    g->gx0 = mn[0];
    g->gy0 = mn[1];
    g->cell = 4.0f;
    while ((mx[0] - mn[0]) / g->cell > 1024 || (mx[1] - mn[1]) / g->cell > 1024) g->cell *= 2;
    g->gw = static_cast<int>((mx[0] - mn[0]) / g->cell) + 1;
    g->gh = static_cast<int>((mx[1] - mn[1]) / g->cell) + 1;
    g->gofs.assign(g->gw * g->gh + 1, 0);
    std::vector<int> fill;
    for (int pass = 0; pass < 2; ++pass) {
      if (pass == 1) {
        for (size_t i = 1; i < g->gofs.size(); ++i) g->gofs[i] += g->gofs[i - 1];
        g->gtri.resize(g->gofs.back());
        fill.assign(g->gofs.begin(), g->gofs.end() - 1);
      }
      for (int t = 0; t < n; ++t) {
        const float* v = &g->tv[t * 9];
        float x0 = fminf(v[0], fminf(v[3], v[6])), x1 = fmaxf(v[0], fmaxf(v[3], v[6]));
        float y0 = fminf(v[1], fminf(v[4], v[7])), y1 = fmaxf(v[1], fmaxf(v[4], v[7]));
        int cx0 = static_cast<int>((x0 - g->gx0) / g->cell), cx1 = static_cast<int>((x1 - g->gx0) / g->cell);
        int cy0 = static_cast<int>((y0 - g->gy0) / g->cell), cy1 = static_cast<int>((y1 - g->gy0) / g->cell);
        for (int cy = cy0; cy <= cy1 && cy < g->gh; ++cy)
          for (int cx = cx0; cx <= cx1 && cx < g->gw; ++cx) {
            int ci = cy * g->gw + cx;
            if (pass == 0) g->gofs[ci + 1]++;
            else g->gtri[fill[ci]++] = t;
          }
      }
    }
    nav_borders(g);
  }
  return g;
}

// Triangle under (x, y) nearest in height (within maxdz); else, if near, the closest triangle centre within 3 m.
inline int nav_locate(const NavGraph* g, float x, float y, float z, float maxdz, bool near_ok) {
  if (!g || !g->tris) return -1;
  int cx = static_cast<int>(floorf((x - g->gx0) / g->cell)), cy = static_cast<int>(floorf((y - g->gy0) / g->cell));
  int best = -1;
  float bestdz = maxdz;
  for (int pass = 0; pass < 2 && best < 0; ++pass) {
    float bestd2 = 9.0f;
    int r = pass;
    for (int yy = cy - r; yy <= cy + r; ++yy)
      for (int xx = cx - r; xx <= cx + r; ++xx) {
        if (xx < 0 || yy < 0 || xx >= g->gw || yy >= g->gh) continue;
        int ci = yy * g->gw + xx;
        for (int j = g->gofs[ci]; j < g->gofs[ci + 1]; ++j) {
          int t = g->gtri[j];
          const float* a = &g->tv[t * 9];
          const float* b = a + 3;
          const float* c = a + 6;
          if (pass == 0) {
            float d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1]);
            if (fabsf(d) < 1e-6f) continue;
            float l0 = ((b[1] - c[1]) * (x - c[0]) + (c[0] - b[0]) * (y - c[1])) / d;
            float l1 = ((c[1] - a[1]) * (x - c[0]) + (a[0] - c[0]) * (y - c[1])) / d;
            float l2 = 1 - l0 - l1;
            if (l0 < -1e-3f || l1 < -1e-3f || l2 < -1e-3f) continue;
            float dz = fabsf(l0 * a[2] + l1 * b[2] + l2 * c[2] - z);
            if (dz < bestdz) { bestdz = dz; best = t; }
          } else if (near_ok) {
            const float* m = &g->c[t * 3];
            float dx = m[0] - x, dy = m[1] - y, dz = fabsf(m[2] - z);
            if (dz < maxdz && dx * dx + dy * dy < bestd2) { bestd2 = dx * dx + dy * dy; best = t; }
          }
        }
      }
  }
  return best;
}

// The triangle of part `comp` whose centre is nearest to (x, y, z) within `radius` metres sideways (height counts
// double, so a ledge right above doesn't beat the ground next to it). -1 if none.
inline int nav_nearest_in(const NavGraph* g, int comp, float x, float y, float z, float radius) {
  int r = static_cast<int>(radius / g->cell) + 1;
  int cx = static_cast<int>(floorf((x - g->gx0) / g->cell)), cy = static_cast<int>(floorf((y - g->gy0) / g->cell));
  int best = -1;
  float bd = 1e30f;
  for (int yy = cy - r; yy <= cy + r; ++yy)
    for (int xx = cx - r; xx <= cx + r; ++xx) {
      if (xx < 0 || yy < 0 || xx >= g->gw || yy >= g->gh) continue;
      int ci = yy * g->gw + xx;
      for (int j = g->gofs[ci]; j < g->gofs[ci + 1]; ++j) {
        int t = g->gtri[j];
        if (g->comp[t] != comp) continue;
        const float* m = &g->c[t * 3];
        float dx = m[0] - x, dy = m[1] - y, dz = m[2] - z;
        float h2 = dx * dx + dy * dy;
        if (h2 > radius * radius) continue;
        float d = h2 + 4 * dz * dz;
        if (d < bd) { bd = d; best = t; }
      }
    }
  return best;
}

// Distance from (x, y) to the nearest end of the walkable ground at about that height, up to `max` (which must not
// be larger than a grid cell). from: the nearest point of it.
inline float nav_clearance(const NavGraph* g, float x, float y, float z, float max, float* from = nullptr) {
  float best = max * max;
  int x0 = static_cast<int>(floorf((x - max - g->gx0) / g->cell)), x1 = static_cast<int>(floorf((x + max - g->gx0) / g->cell));
  int y0 = static_cast<int>(floorf((y - max - g->gy0) / g->cell)), y1 = static_cast<int>(floorf((y + max - g->gy0) / g->cell));
  for (int cy = std::max(0, y0); cy <= y1 && cy < g->gh; ++cy)
    for (int cx = std::max(0, x0); cx <= x1 && cx < g->gw; ++cx) {
      int ci = cy * g->gw + cx;
      for (int j = g->bofs[ci]; j < g->bofs[ci + 1]; ++j) {
        const float* v = &g->border[g->bseg[j] * 6];
        float dx = v[3] - v[0], dy = v[4] - v[1], l = dx * dx + dy * dy;
        float f = l > 0 ? ((x - v[0]) * dx + (y - v[1]) * dy) / l : 0;
        f = std::max(0.0f, std::min(1.0f, f));
        if (fabsf(v[2] + (v[5] - v[2]) * f - z) > 1.0f) continue;
        float px = v[0] + dx * f, py = v[1] + dy * f, d = (px - x) * (px - x) + (py - y) * (py - y);
        if (d >= best) continue;
        best = d;
        if (from) from[0] = px, from[1] = py;
      }
    }
  return sqrtf(best);
}

inline float nav_height_in(const NavGraph* g, int t, float x, float y) {
  const float* a = &g->tv[t * 9];
  const float* b = a + 3;
  const float* c = a + 6;
  float d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1]);
  if (fabsf(d) < 1e-6f) return g->c[t * 3 + 2];
  float l0 = ((b[1] - c[1]) * (x - c[0]) + (c[0] - b[0]) * (y - c[1])) / d;
  float l1 = ((c[1] - a[1]) * (x - c[0]) + (a[0] - c[0]) * (y - c[1])) / d;
  return l0 * a[2] + l1 * b[2] + (1 - l0 - l1) * c[2];
}

// Is there ground all along the straight line a -> b? Goes from triangle to triangle, so nothing thin is missed.
// room > 0: also keep that far from the end of the walkable ground (less near a and b if they are closer to it).
inline bool nav_walkable(const NavGraph* g, const float* a, const float* b, float room = 0) {
  float dx = b[0] - a[0], dy = b[1] - a[1], len = sqrtf(dx * dx + dy * dy);
  int t = nav_locate(g, a[0], a[1], a[2], 1.5f, false);
  if (t < 0) return false;
  if (len < 0.01f) return true;
  float ux = dx / len, uy = dy / len, at = 0, z = nav_height_in(g, t, a[0], a[1]), next = 0;
  float ra = room, rb = room;
  if (room > 0) {
    ra = std::min(room, nav_clearance(g, a[0], a[1], z, room)) - 0.02f;
    rb = std::min(room, nav_clearance(g, b[0], b[1], b[2], room)) - 0.02f;
  }
  for (int guard = 0; guard < 2000; ++guard) {
    // where the line leaves this triangle
    float out = 1e30f;
    const float* v = &g->tv[t * 9];
    float area = (v[3] - v[0]) * (v[7] - v[1]) - (v[4] - v[1]) * (v[6] - v[0]);
    for (int e = 0; e < 3; ++e) {
      const float* p = v + e * 3;
      const float* q = v + ((e + 1) % 3) * 3;
      float nx = q[1] - p[1], ny = p[0] - q[0];  // outward for a counterclockwise triangle
      if (area < 0) nx = -nx, ny = -ny;
      float den = nx * ux + ny * uy;
      if (den > 1e-7f) out = std::min(out, (nx * (p[0] - a[0]) + ny * (p[1] - a[1])) / den);
    }
    out = std::max(out, at);
    float to = std::min(out, len);
    if (room > 0)
      for (; next <= to; next += 0.2f) {
        float need = room - 0.02f;
        if (next < 2 * room) need = std::min(need, ra);
        if (len - next < 2 * room) need = std::min(need, rb);
        float x = a[0] + ux * next, y = a[1] + uy * next;
        if (need > 0 && nav_clearance(g, x, y, nav_height_in(g, t, x, y), room) < need) return false;
      }
    if (out >= len - 0.02f) return fabsf(nav_height_in(g, t, b[0], b[1]) - b[2]) < 1.5f;
    z = nav_height_in(g, t, a[0] + ux * out, a[1] + uy * out);
    int n = -1;
    for (float s : {0.01f, 0.03f, 0.08f, 0.17f}) {  // the longer ones cross the gap of a seam
      if (out + s >= len) return fabsf(z - b[2]) < 1.5f;
      n = nav_locate(g, a[0] + ux * (out + s), a[1] + uy * (out + s), z, 0.6f, false);
      if (n >= 0) { at = out + s; break; }
    }
    if (n < 0) return false;
    t = n;
  }
  return false;
}

// A place routes have to keep out of for now (a closed gate).
struct NavShut {
  float x, y, z, r;
  float wall[4] = {}, h = 0;  // the closed gate itself: its two ends and its height, when the map file told (h > 0)
};
// Whether the way from a to b goes through the closed gate.
inline bool nav_through(const NavShut& s, const float* a, const float* b) {
  float wx = s.wall[2] - s.wall[0], wy = s.wall[3] - s.wall[1], w = std::hypot(wx, wy);
  if (s.h <= 0 || w < 0.1f) return false;
  wx /= w, wy /= w;
  float da = (a[0] - s.wall[0]) * wy - (a[1] - s.wall[1]) * wx, db = (b[0] - s.wall[0]) * wy - (b[1] - s.wall[1]) * wx;
  if ((da > 0) == (db > 0)) return false;
  float f = da / (da - db), z = a[2] + (b[2] - a[2]) * f - s.z;
  float along = (a[0] + (b[0] - a[0]) * f - s.wall[0]) * wx + (a[1] + (b[1] - a[1]) * f - s.wall[1]) * wy;
  return along > -0.4f && along < w + 0.4f && z > -1.5f && z < s.h;
}
inline bool nav_shut(const std::vector<NavShut>* shut, const float* a, const float* b) {
  if (!shut) return false;
  for (auto& s : *shut) {
    if (s.h > 0) {
      if (nav_through(s, a, b)) return true;
      continue;
    }
    float dx = b[0] - a[0], dy = b[1] - a[1], l = dx * dx + dy * dy;
    float f = l > 0 ? ((s.x - a[0]) * dx + (s.y - a[1]) * dy) / l : 0;
    f = std::max(0.0f, std::min(1.0f, f));
    float x = a[0] + dx * f - s.x, y = a[1] + dy * f - s.y, z = a[2] + (b[2] - a[2]) * f - s.z;
    float ax = a[0] - s.x, ay = a[1] - s.y;
    // Leaving one is fine, going into it isn't.
    if (x * x + y * y < s.r * s.r && fabsf(z) < 2.5f && (f > 0 || ax * ax + ay * ay >= s.r * s.r)) return true;
  }
  return false;
}

// A closed gate stands between a and b, so nobody reaches through. Someone with their back to it is still in reach.
inline bool nav_gate_between(const std::vector<NavShut>& shut, const float* a, const float* b) {
  constexpr float kHalf = 1.5f;  // half a gate's width, on the generous side, when only its place is known
  float dx = b[0] - a[0], dy = b[1] - a[1], l = dx * dx + dy * dy;
  if (l < 1e-4f) return false;
  for (auto& s : shut) {
    if (s.h > 0) {
      if (nav_through(s, a, b)) return true;
      continue;
    }
    float f = ((s.x - a[0]) * dx + (s.y - a[1]) * dy) / l;
    if (f <= 0 || f >= 1) continue;
    if (std::hypot(a[0] + dx * f - s.x, a[1] + dy * f - s.y) < kHalf && fabsf(a[2] + (b[2] - a[2]) * f - s.z) < 2.5f) return true;
  }
  return false;
}

constexpr float kNavRoom = 0.5f;  // how far routes keep from walls where there is space (players: 0.4 m in 99 of 100)

// The shortest line from a to b through the shared edges `via` (nb entries, in order), appended to out without a.
// Edge ends at a wall are moved in, so corners are passed with some room.
inline void nav_pull(const NavGraph* g, const float* a, const float* b, const std::vector<int>& via, std::vector<float>& out) {
  struct Gate { float l[3], r[3]; };
  std::vector<Gate> gates;
  for (int j : via) {
    Gate k;
    int u = static_cast<int>(std::upper_bound(g->ofs.begin(), g->ofs.end(), j) - g->ofs.begin()) - 1;
    const float* c = &g->c[u * 3];
    float p[3], q[3];
    memcpy(p, &g->ends[j * 6], 12);
    memcpy(q, &g->ends[j * 6 + 3], 12);
    float w = sqrtf((q[0] - p[0]) * (q[0] - p[0]) + (q[1] - p[1]) * (q[1] - p[1]));
    if (w > 0.01f) {
      float in = std::min(kNavRoom, w * 0.45f) / w, d[3] = {q[0] - p[0], q[1] - p[1], q[2] - p[2]};
      bool wp = nav_clearance(g, p[0], p[1], p[2], 0.1f) < 0.05f, wq = nav_clearance(g, q[0], q[1], q[2], 0.1f) < 0.05f;
      for (int i = 0; i < 3; ++i) {
        if (wp) p[i] += d[i] * in;
        if (wq) q[i] -= d[i] * in;
      }
    }
    bool left = (p[0] - c[0]) * (q[1] - c[1]) - (p[1] - c[1]) * (q[0] - c[0]) < 0;  // p is on the left going out
    memcpy(k.l, left ? p : q, 12);
    memcpy(k.r, left ? q : p, 12);
    gates.push_back(k);
  }
  Gate end;
  memcpy(end.l, b, 12);
  memcpy(end.r, b, 12);
  gates.push_back(end);
  auto side = [](const float* o, const float* p, const float* q) {  // > 0: q is left of o -> p
    return (p[0] - o[0]) * (q[1] - o[1]) - (p[1] - o[1]) * (q[0] - o[0]);
  };
  auto same = [](const float* p, const float* q) { return fabsf(p[0] - q[0]) + fabsf(p[1] - q[1]) < 1e-3f; };
  float o[3], l[3], r[3];
  memcpy(o, a, 12);
  memcpy(l, gates[0].l, 12);
  memcpy(r, gates[0].r, 12);
  int n = static_cast<int>(gates.size()), li = 0, ri = 0, guard = 0;
  for (int i = 1; i < n && guard < 100000; ++i, ++guard) {
    const float *gl = gates[i].l, *gr = gates[i].r;
    int turn = -1;
    if (side(o, r, gr) >= 0) {
      if (same(o, r) || side(o, l, gr) < 0) memcpy(r, gr, 12), ri = i;
      else turn = li, memcpy(o, l, 12);
    }
    if (turn < 0 && side(o, l, gl) <= 0) {
      if (same(o, l) || side(o, r, gl) > 0) memcpy(l, gl, 12), li = i;
      else turn = ri, memcpy(o, r, 12);
    }
    if (turn >= 0) {
      out.insert(out.end(), o, o + 3);
      memcpy(l, o, 12);
      memcpy(r, o, 12);
      li = ri = turn;
      i = turn;
    }
  }
  out.insert(out.end(), b, b + 3);
}

// Smooths a walked stretch pts[from..] (xyz each; the first and last stay): corners get room to the walls, and
// points that aren't needed go.
inline void nav_smooth(const NavGraph* g, std::vector<float>& pts, const std::vector<NavShut>* shut) {
  size_t n = pts.size() / 3;
  for (size_t i = 1; i + 1 < n; ++i) {
    float w[3], from[2] = {0, 0};
    memcpy(w, &pts[i * 3], 12);
    for (int k = 0; k < 8; ++k) {
      float d = nav_clearance(g, w[0], w[1], w[2], kNavRoom, from);
      if (d >= kNavRoom - 0.01f) break;
      float x = w[0] - from[0], y = w[1] - from[1];
      if (d < 0.02f) {  // on the corner itself: away from the inside of the turn
        x = w[0] - (pts[i * 3 - 3] + pts[i * 3 + 3]) / 2, y = w[1] - (pts[i * 3 - 2] + pts[i * 3 + 4]) / 2;
      }
      float l = sqrtf(x * x + y * y);
      if (l < 1e-4f) break;
      w[0] += x / l * (kNavRoom - d), w[1] += y / l * (kNavRoom - d);
    }
    int t = nav_locate(g, w[0], w[1], w[2], 1.0f, false);
    if (t < 0) continue;
    w[2] = nav_height_in(g, t, w[0], w[1]);
    if (nav_clearance(g, w[0], w[1], w[2], kNavRoom) > nav_clearance(g, pts[i * 3], pts[i * 3 + 1], pts[i * 3 + 2], kNavRoom) &&
        nav_walkable(g, &pts[i * 3 - 3], w) && nav_walkable(g, w, &pts[i * 3 + 3]))
      memcpy(&pts[i * 3], w, 12);
  }
  auto clear = [&](const float* p, const float* q, float room) {
    return nav_walkable(g, p, q, room) && !nav_shut(shut, p, q);
  };
  for (int round = 0; round < 3; ++round) {
    n = pts.size() / 3;
    std::vector<float> out(pts.begin(), pts.begin() + 3);
    for (size_t i = 0; i + 1 < n;) {
      size_t best = i + 1;
      for (size_t k = std::min(n - 1, i + 12); k > i + 1; --k)
        if (clear(&pts[i * 3], &pts[k * 3], kNavRoom)) { best = k; break; }
      out.insert(out.end(), &pts[best * 3], &pts[best * 3] + 3);
      i = best;
    }
    // Sharp turns in tight places: skip the point if there is a way past it with less room.
    for (size_t i = 1; i + 1 < out.size() / 3;) {
      const float *p = &out[i * 3 - 3], *w = p + 3, *q = p + 6;
      float ax = w[0] - p[0], ay = w[1] - p[1], bx = q[0] - w[0], by = q[1] - w[1];
      float dot = ax * bx + ay * by, l = sqrtf((ax * ax + ay * ay) * (bx * bx + by * by));
      float room = l < 1e-4f || dot < 0 ? 0.1f : dot < 0.7f * l ? 0.3f : 0;
      if (room > 0 && clear(p, q, room)) {
        out.erase(out.begin() + i * 3, out.begin() + i * 3 + 3);
        if (i > 1) --i;
      } else {
        ++i;
      }
    }
    // A corner with nothing in it comes from the search, not from the map: cut it.
    pts.assign(out.begin(), out.begin() + 3);
    bool cut = false;
    for (size_t i = 1; i + 1 < out.size() / 3; ++i) {
      const float *w = &out[i * 3], *q = w + 3;
      float p[3], a[3], b[3];
      memcpy(p, &pts[pts.size() - 3], 12);
      bool done = false;
      if (round < 2 && nav_clearance(g, w[0], w[1], w[2], kNavRoom + 0.2f) > kNavRoom + 0.1f)
        for (float f : {0.9f, 0.7f, 0.5f, 0.3f}) {
          for (int k = 0; k < 3; ++k) a[k] = w[k] + (p[k] - w[k]) * f, b[k] = w[k] + (q[k] - w[k]) * f;
          for (float* c : {a, b}) {
            int t = nav_locate(g, c[0], c[1], c[2], 1.5f, false);
            if (t >= 0) c[2] = nav_height_in(g, t, c[0], c[1]);
          }
          if (!clear(a, b, kNavRoom) || !clear(p, a, 0) || !clear(b, q, 0)) continue;
          pts.insert(pts.end(), a, a + 3);
          pts.insert(pts.end(), b, b + 3);
          done = cut = true;
          break;
        }
      if (!done) pts.insert(pts.end(), w, w + 3);
    }
    if (out.size() > 3) pts.insert(pts.end(), out.end() - 3, out.end());
    if (!cut) break;
  }
}

// Hand over hand along an edge: steps of up to 0.75 m, settling before, and one more step to end it.
constexpr float kSideStep = 0.533f, kSideSettle = 0.42f, kSideEnd = 0.24f;
inline int nav_side_steps(float metres) { return std::max(1, int(std::ceil(metres / 0.75f - 0.01f))); }
inline float nav_side_time(float metres) { return kSideSettle + kSideStep * float(nav_side_steps(metres) + 1) + kSideEnd; }

// A jump off an edge, as recorded: a little up, then free fall. Metres below the edge after t seconds, and the seconds
// it takes to fall that far. Falls of up to 15.5 m hurt nobody.
constexpr float kFallMost = 15.0f, kFallHard = 6.0f;  // after more than kFallHard one stands for a moment
inline float nav_fallen(float t) { return t <= 0 ? 0 : 1.45f * t + 4.85f * t * t - 0.38f * std::min(1.0f, t / 0.12f); }
inline float nav_fall_time(float h) { return h <= 0 ? 0 : (std::sqrt(1.45f * 1.45f + 4 * 4.85f * (h + 0.38f)) - 1.45f) / (2 * 4.85f); }

// A hop as metres of running that take as long.
inline float nav_hop_metres(const NavHop& p) {
  float across = std::hypot(p.to[0] - p.from[0], p.to[1] - p.from[1]), high = std::fabs(p.to[2] - p.from[2]);
  if (p.kind == NavHop::Climb && !p.grabs.empty()) {
    float s = 2.2f;  // seconds for the run up, the first catch and the pull over the top
    for (size_t i = 1; i < p.grabs.size(); i++) {
      auto &q = p.grabs[i], &o = p.grabs[i - 1];
      s += q.move == NavGrab::Leap ? 1.08f : q.move == NavGrab::Side ? nav_side_time(std::hypot(q.at[0] - o.at[0], q.at[1] - o.at[1])) : 0.67f;
    }
    return across + s * 4.5f;
  }
  if (p.kind == NavHop::Down && !p.grabs.empty())
    return across + (1.5f + 1.07f * float(p.grabs.size() - 1) + std::sqrt(std::max(0.0f, p.grabs.back().at[2] - 1.1f - p.to[2]) / 9)) * 4.5f;
  if ((p.kind == NavHop::Turn || p.kind == NavHop::Far) && p.grabs.size() > 1) return (p.kind == NavHop::Turn ? 4.6f : 4.0f) * 4.5f + high;
  if (p.kind == NavHop::Lift) return across + 2.6f * 4.5f;
  if (p.kind == NavHop::Rope) return (1.0f + across / 3.9f) * 4.5f;
  if (p.kind == NavHop::Pole) return (2.1f + std::max(0.0f, high) / 8) * 4.5f;
  if (p.kind == NavHop::Leap) return (3.2f + std::sqrt(std::max(0.0f, high) / 6)) * 4.5f;  // over the beam, the fall, the hay and out of it
  if (p.kind == NavHop::Drop && high > 1.3f) return std::max(across, (nav_fall_time(high) + (high > kFallHard ? 0.65f : 0.2f)) * 4.5f);
  return across + (p.kind == NavHop::Run || p.kind == NavHop::Climb ? 3.0f + 3 * high : p.kind == NavHop::Step ? 1.0f + high : 1.0f + high / 2);
}

// A* from (s) to (e). out = waypoints xyz, ending at e; jump (if given) = one flag per waypoint, 1 where the bot
// has to freerun to reach it (a meta link, or the last step when the goal is on a part we can't walk to).
// When the goal's part can't be reached at all, the route ends at the nearest reachable point within 12 m of it
// and then goes straight at the goal (flagged). Returns false when the start is off the mesh or the goal is too
// far from anything reachable. walk_only leaves freerun jumps out of the search; no route goes through a `shut` place.
// hops > 0: also over the graph's hops, each counted as that many times its own time. hop (if given) = for each
// waypoint the hop that leads to it, else -1.
inline bool nav_route(const NavGraph* g, NavAStar& w, const float* s, const float* e, std::vector<float>& out,
                      int* expanded = nullptr, std::vector<uint8_t>* jump = nullptr, bool walk_only = false,
                      const std::vector<NavShut>* shut = nullptr, float hops = 0, std::vector<int>* hop = nullptr) {
  out.clear();
  if (jump) jump->clear();
  if (hop) hop->clear();
  if (g->hofs.empty()) hops = 0;
  int a = nav_locate(g, s[0], s[1], s[2], 2.5f, true), z = nav_locate(g, e[0], e[1], e[2], 2.5f, true);
  if (a < 0) return false;
  bool off = z < 0 || (hops > 0 && walk_only ? g->hcomp[a] != g->hcomp[z] : g->comp[a] != g->comp[z]);  // goal not reachable on foot or by known jumps
  if (off && hops > 0) return false;
  if (off) {
    z = nav_nearest_in(g, g->comp[a], e[0], e[1], e[2], 12.0f);
    if (z < 0) return false;
  }
  if (a == z) {
    if (nav_shut(shut, s, e)) return false;
    out.assign(e, e + 3);
    if (jump) jump->push_back(off ? 1 : 0);
    if (hop) hop->push_back(-1);
    return true;
  }
  int n = g->tris;
  if (static_cast<int>(w.gs.size()) < n) {
    w.gs.resize(n); w.at.resize(n * 3); w.came.resize(n); w.came_j.resize(n); w.stamp.assign(n, 0); w.cur = 0;
  }
  if (++w.cur == 0) { std::fill(w.stamp.begin(), w.stamp.end(), 0); w.cur = 1; }
  uint32_t cur = w.cur;
  const float* ez = off ? &g->c[z * 3] : e;
  auto h = [&](int t) {
    const float* p = &w.at[t * 3];
    return sqrtf((p[0] - ez[0]) * (p[0] - ez[0]) + (p[1] - ez[1]) * (p[1] - ez[1]) + (p[2] - ez[2]) * (p[2] - ez[2]));
  };
  // Out of the part in play no way leads, only back in.
  const bool limited = static_cast<int>(w.off.size()) == n;
  // A goal on a triangle that the border cuts is fine: the last step is checked against the walls themselves.
  auto closed = [&](int from, int to) { return limited && w.off[to] && !w.off[from] && !(to == z && w.walls && shut); };
  typedef std::pair<float, int> QE;
  std::priority_queue<QE, std::vector<QE>, std::greater<QE>> q;
  w.stamp[a] = cur; w.gs[a] = 0; w.came[a] = -1; w.came_j[a] = -1;
  memcpy(&w.at[a * 3], s, 12);
  q.push({h(a), a});
  int exp = 0;
  bool found = false;
  while (!q.empty() && exp < 80000) {
    QE top = q.top();
    q.pop();
    int u = top.second;
    if (top.first > w.gs[u] + h(u) + 1e-3f) continue;  // stale entry
    ++exp;
    if (u == z) { found = true; break; }
    float pu[3];
    memcpy(pu, &w.at[u * 3], 12);
    auto dist = [](const float* p, const float* q) {
      return sqrtf((p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]) + (p[2] - q[2]) * (p[2] - q[2]));
    };
    for (int j = g->ofs[u]; j < g->ofs[u + 1]; ++j) {
      if (walk_only && g->kind[j] == 2) continue;
      int v = g->nb[j];
      if (closed(u, v)) continue;
      float pv[3], step;
      if (g->kind[j] == 2) {  // freerun moves are slower and riskier than walking
        memcpy(pv, &g->c[v * 3], 12);
        step = dist(pu, &g->c[u * 3]) + dist(&g->c[u * 3], pv) * 1.5f + 2.0f;
      } else {
        // Where the straight line to the goal crosses the edge, or the nearer end of it.
        const float* p = &g->ends[j * 6];
        const float* q = p + 3;
        float ex = q[0] - p[0], ey = q[1] - p[1], gx = ez[0] - pu[0], gy = ez[1] - pu[1];
        float den = ex * gy - ey * gx, l = ex * ex + ey * ey, f;
        if (fabsf(den) > 1e-6f) f = ((pu[0] - p[0]) * gy - (pu[1] - p[1]) * gx) / den;
        else f = l > 0 ? ((pu[0] - p[0]) * ex + (pu[1] - p[1]) * ey) / l : 0;
        f = std::max(0.0f, std::min(1.0f, f));
        for (int k = 0; k < 3; ++k) pv[k] = p[k] + (q[k] - p[k]) * f;
        step = dist(pu, pv);
        if (nav_shut(shut, pu, pv)) {  // elsewhere across that edge, then
          float least = 1e9f;
          for (float e : {0.05f, 0.35f, 0.65f, 0.95f}) {
            float o[3];
            for (int k = 0; k < 3; ++k) o[k] = p[k] + (q[k] - p[k]) * e;
            float l = dist(pu, o) + dist(o, ez);
            if (l >= least || nav_shut(shut, pu, o)) continue;
            least = l;
            memcpy(pv, o, 12);
          }
          if (least >= 1e9f) continue;
          step = dist(pu, pv);
        }
      }
      float ng = w.gs[u] + step;
      if (w.stamp[v] == cur && ng >= w.gs[v]) continue;
      w.stamp[v] = cur; w.gs[v] = ng; w.came[v] = u; w.came_j[v] = j;
      memcpy(&w.at[v * 3], pv, 12);
      q.push({ng + h(v), v});
    }
    for (int j = hops > 0 ? g->hofs[u] : 0; hops > 0 && j < g->hofs[u + 1]; ++j) {
      const NavHop& p = g->hops[j];
      if (closed(u, p.b)) continue;
      float ng = w.gs[u] + dist(pu, p.from) + hops * nav_hop_metres(p);
      if ((w.stamp[p.b] == cur && ng >= w.gs[p.b]) || nav_shut(shut, pu, p.from) || nav_shut(shut, p.from, p.to)) continue;
      w.stamp[p.b] = cur; w.gs[p.b] = ng; w.came[p.b] = u; w.came_j[p.b] = -2 - j;
      memcpy(&w.at[p.b * 3], p.to, 12);
      q.push({ng + h(p.b), p.b});
    }
  }
  if (expanded) *expanded = exp;
  if (!found) return false;
  std::vector<int> chain, into;  // nb entries used, from the start, and the triangles they lead to
  for (int t = z; w.came[t] >= 0; t = w.came[t]) chain.push_back(w.came_j[t]), into.push_back(t);
  std::reverse(chain.begin(), chain.end());
  std::reverse(into.begin(), into.end());
  // Each stretch on foot is pulled straight; freerun steps lie between them.
  std::vector<float> leg(s, s + 3);
  std::vector<int> via;
  std::vector<float> crossed;  // where the search went over those edges
  auto walk_to = [&](const float* p) {
    float from[3] = {leg[0], leg[1], leg[2]};
    nav_pull(g, from, p, via, leg);
    bool barred = false;
    for (size_t i = 3; i < leg.size() && !barred; i += 3) barred = nav_shut(shut, &leg[i - 3], &leg[i]);
    if (barred) {  // pulled straight it leads through a shut place, which the search went round
      leg.assign(from, from + 3);
      leg.insert(leg.end(), crossed.begin(), crossed.end());
      leg.insert(leg.end(), p, p + 3);
    }
    crossed.clear();
    nav_smooth(g, leg, shut);
    via.clear();
    out.insert(out.end(), leg.begin() + 3, leg.end());
    if (jump) jump->resize(out.size() / 3, 0);
    leg.assign(p, p + 3);
  };
  for (size_t i = 0; i < chain.size(); ++i) {
    int j = chain[i];
    if (j <= -2) {
      const NavHop& p = g->hops[-2 - j];
      walk_to(p.from);
      if (hop) hop->resize(out.size() / 3, -1), hop->push_back(-2 - j);
      out.insert(out.end(), p.to, p.to + 3);
      if (jump) jump->push_back(0);
      leg.assign(p.to, p.to + 3);
      continue;
    }
    if (g->kind[j] != 2) {
      via.push_back(j);
      crossed.insert(crossed.end(), &w.at[into[i] * 3], &w.at[into[i] * 3] + 3);
      continue;
    }
    int u = static_cast<int>(std::upper_bound(g->ofs.begin(), g->ofs.end(), j) - g->ofs.begin()) - 1;
    walk_to(&g->c[u * 3]);  // stand on the near side first, then freerun across
    out.insert(out.end(), &g->portal[j * 3], &g->portal[j * 3] + 3);
    if (jump) jump->push_back(1);
    leg.assign(&g->portal[j * 3], &g->portal[j * 3] + 3);
  }
  walk_to(off ? &g->c[z * 3] : e);
  if (hop) hop->resize(out.size() / 3, -1);
  if (off) {
    out.insert(out.end(), e, e + 3);
    if (hop) hop->push_back(-1);
    if (jump) jump->push_back(1);
  }
  if (shut)
    for (size_t i = 0; i < out.size(); i += 3)
      if (nav_shut(shut, i ? &out[i - 3] : s, &out[i])) return false;
  return true;
}
