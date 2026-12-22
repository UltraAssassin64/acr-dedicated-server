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

struct NavInput {
  std::vector<float> tv;                // 9 floats per triangle: its 3 vertices
  std::vector<std::vector<int>> links;  // meta links: triangle indices (into tv) of their elements
};

struct NavGraph {
  std::vector<float> tv;      // 9 floats per triangle: its 3 vertices
  std::vector<float> c;       // 3 per triangle: centre
  std::vector<int> ofs, nb;   // neighbours of t: nb[ofs[t] .. ofs[t + 1])
  std::vector<float> portal;  // 3 per nb entry: middle of the shared edge (a jump: the far triangle's centre)
  std::vector<uint8_t> kind;  // per nb entry: 0 walk, 1 seam, 2 jump
  std::vector<int> comp;      // connected part of each triangle (all link kinds)
  float gx0 = 0, gy0 = 0, cell = 4.0f;
  int gw = 0, gh = 0;
  std::vector<int> gofs, gtri;  // grid cell -> triangles touching it
  int tris = 0, links = 0, seams = 0, jumps = 0, managers = 0, comps = 0, walk_comps = 0, metalinks = 0;
  int main_comp = -1;  // the part with the most triangles (the map's streets and roofs joined by jumps)
  uint32_t build_ms = 0;
};

struct NavAStar {  // search buffers (one per thread that plans)
  std::vector<float> gs;
  std::vector<int> came, came_j;
  std::vector<uint32_t> stamp;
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
  float mid[3];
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
  std::vector<int> fill(g->ofs.begin(), g->ofs.end() - 1);
  for (auto& p : pairs) {
    int ia = fill[p.a]++, ib = fill[p.b]++;
    g->nb[ia] = p.b;
    g->nb[ib] = p.a;
    g->kind[ia] = g->kind[ib] = p.kind;
    if (p.kind == 2) {  // a jump: aim at the far triangle
      memcpy(&g->portal[ia * 3], &g->c[p.b * 3], 12);
      memcpy(&g->portal[ib * 3], &g->c[p.a * 3], 12);
    } else {
      memcpy(&g->portal[ia * 3], p.mid, 12);
      memcpy(&g->portal[ib * 3], p.mid, 12);
    }
  }
}

inline NavGraph* nav_build_graph(NavInput& in) {
  NavGraph* g = new NavGraph;
  g->tv.swap(in.tv);
  int n = static_cast<int>(g->tv.size() / 9);
  g->tris = n;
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
          NavPair p = {it->second / 3, t, {(v0[0] + v1[0]) / 2, (v0[1] + v1[1]) / 2, (v0[2] + v1[2]) / 2}, 0};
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
          if (t1 == t2) continue;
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
          NavPair p = {t1, t2, {a[0] + ux * tm, a[1] + uy * tm, za}, 1};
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
          NavPair p = {a, b, {0, 0, 0}, 2};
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

// Is the straight line a -> b on the mesh with room for a body? Sampled every 0.4 m; each sample and the points
// 0.3 m to either side must be over a triangle near the line's height (so routes don't cut wall corners).
inline bool nav_walkable(const NavGraph* g, const float* a, const float* b) {
  float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
  float len = sqrtf(dx * dx + dy * dy);
  if (len < 0.01f) return true;
  float px = -dy / len * 0.3f, py = dx / len * 0.3f;
  int steps = static_cast<int>(len / 0.4f) + 1;
  for (int s = 1; s < steps; ++s) {
    float f = static_cast<float>(s) / steps;
    float x = a[0] + dx * f, y = a[1] + dy * f, z = a[2] + dz * f;
    if (nav_locate(g, x, y, z, 1.2f, false) < 0 || nav_locate(g, x + px, y + py, z, 1.2f, false) < 0 ||
        nav_locate(g, x - px, y - py, z, 1.2f, false) < 0)
      return false;
  }
  return true;
}

// A* from (s) to (e). out = waypoints xyz, ending at e; jump (if given) = one flag per waypoint, 1 where the bot
// has to freerun to reach it (a meta link, or the last step when the goal is on a part we can't walk to).
// When the goal's part can't be reached at all, the route ends at the nearest reachable point within 12 m of it
// and then goes straight at the goal (flagged). Returns false when the start is off the mesh or the goal is too
// far from anything reachable. walk_only leaves freerun jumps out of the search.
inline bool nav_route(const NavGraph* g, NavAStar& w, const float* s, const float* e, std::vector<float>& out,
                      int* expanded = nullptr, std::vector<uint8_t>* jump = nullptr, bool walk_only = false) {
  out.clear();
  if (jump) jump->clear();
  int a = nav_locate(g, s[0], s[1], s[2], 2.5f, true), z = nav_locate(g, e[0], e[1], e[2], 2.5f, true);
  if (a < 0) return false;
  bool off = z < 0 || g->comp[a] != g->comp[z];  // goal not reachable on foot or by known jumps
  if (off) {
    z = nav_nearest_in(g, g->comp[a], e[0], e[1], e[2], 12.0f);
    if (z < 0) return false;
  }
  if (a == z) {
    out.assign(e, e + 3);
    if (jump) jump->push_back(off ? 1 : 0);
    return true;
  }
  int n = g->tris;
  if (static_cast<int>(w.gs.size()) < n) {
    w.gs.resize(n); w.came.resize(n); w.came_j.resize(n); w.stamp.assign(n, 0); w.cur = 0;
  }
  if (++w.cur == 0) { std::fill(w.stamp.begin(), w.stamp.end(), 0); w.cur = 1; }
  uint32_t cur = w.cur;
  const float* ez = off ? &g->c[z * 3] : e;
  auto h = [&](int t) {
    const float* p = &g->c[t * 3];
    return sqrtf((p[0] - ez[0]) * (p[0] - ez[0]) + (p[1] - ez[1]) * (p[1] - ez[1]) + (p[2] - ez[2]) * (p[2] - ez[2]));
  };
  typedef std::pair<float, int> QE;
  std::priority_queue<QE, std::vector<QE>, std::greater<QE>> q;
  w.stamp[a] = cur; w.gs[a] = 0; w.came[a] = -1; w.came_j[a] = -1;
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
    const float* pu = &g->c[u * 3];
    for (int j = g->ofs[u]; j < g->ofs[u + 1]; ++j) {
      if (walk_only && g->kind[j] == 2) continue;
      int v = g->nb[j];
      const float* pv = &g->c[v * 3];
      float step = sqrtf((pv[0] - pu[0]) * (pv[0] - pu[0]) + (pv[1] - pu[1]) * (pv[1] - pu[1]) +
                         (pv[2] - pu[2]) * (pv[2] - pu[2]));
      if (g->kind[j] == 2) step = step * 1.5f + 2.0f;  // freerun moves are slower and riskier than walking
      float ng = w.gs[u] + step;
      if (w.stamp[v] == cur && ng >= w.gs[v]) continue;
      w.stamp[v] = cur; w.gs[v] = ng; w.came[v] = u; w.came_j[v] = j;
      q.push({ng + h(v), v});
    }
  }
  if (expanded) *expanded = exp;
  if (!found) return false;
  std::vector<int> chain;  // nb entries used, from the start
  for (int t = z; w.came[t] >= 0; t = w.came[t]) chain.push_back(w.came_j[t]);
  std::reverse(chain.begin(), chain.end());
  std::vector<float> pts(s, s + 3);  // start, portals, end
  std::vector<uint8_t> fl(1, 0);
  for (int j : chain) {
    if (g->kind[j] == 2) {  // stand on the near side first, then freerun across
      int u = static_cast<int>(std::upper_bound(g->ofs.begin(), g->ofs.end(), j) - g->ofs.begin()) - 1;
      pts.insert(pts.end(), &g->c[u * 3], &g->c[u * 3] + 3);
      fl.push_back(0);
      pts.insert(pts.end(), &g->portal[j * 3], &g->portal[j * 3] + 3);
      fl.push_back(1);
    } else {
      pts.insert(pts.end(), &g->portal[j * 3], &g->portal[j * 3] + 3);
      fl.push_back(0);
    }
  }
  if (off) {
    pts.insert(pts.end(), &g->c[z * 3], &g->c[z * 3] + 3);
    fl.push_back(0);
  }
  pts.insert(pts.end(), e, e + 3);
  fl.push_back(off ? 1 : 0);
  // shorten: from each kept point jump to the farthest point still reachable in a straight line (max 24 ahead),
  // never past a freerun step or the point before it
  size_t np = pts.size() / 3, i = 0;
  while (i + 1 < np) {
    size_t lim = std::min(np - 1, i + 24);
    for (size_t k = i + 1; k <= lim; ++k)
      if (fl[k] || (k + 1 < np && fl[k + 1])) { lim = k; break; }
    size_t best = i + 1;
    for (size_t k = lim; k > i + 1; --k)
      if (nav_walkable(g, &pts[i * 3], &pts[k * 3])) { best = k; break; }
    out.insert(out.end(), &pts[best * 3], &pts[best * 3] + 3);
    if (jump) jump->push_back(fl[best]);
    i = best;
  }
  return true;
}
