#include "EnhancedRounded.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>

#include "common/log/log.h"
#include "common/util/FileUtil.h"
#include "common/util/gltf_util.h"
#include "common/util/json_util.h"

#include "game/runtime.h"

#include "third-party/json.hpp"
#include "third-party/stb_image/stb_image.h"

namespace {
using Vec3 = math::Vector3f;

constexpr float kWeld = 16.f;          // game units (4 mm): corners this close are one
constexpr u32 kMaxColors = 8192;       // the time of day textures' width (TIME_OF_DAY_COLOR_COUNT)
constexpr int kMaxN = 6;

struct Rule {
  float cos_crease = 0.42f;
  int n = 4;
};
using Rules = std::unordered_map<std::string, Rule>;
struct Config {
  Rules protos, wind, tfrag;
  std::unordered_map<std::string, std::string> leaves;  // texture -> model
  std::unordered_map<std::string, std::string> models;  // TIE proto -> model, in the proto's own space
  std::unordered_map<std::string, std::vector<std::array<float, 4>>> models_at;  // (see model_ground)
  std::set<std::string> settle;  // models whose loose parts each stand on the ground under them
  std::set<std::string> drift, drift_on;  // models the sand lies heaped against, and the ground's textures it does on
  // texture -> our pictures in its place: the first everywhere, the others on a few of its tiles
  struct Pictures {
    std::vector<std::string> files;
    float world = 0;  // meters: laid flat over the ground, one repeat in so many (0: as the game's)
  };
  std::unordered_map<std::string, Pictures> textures;
};

Config load_config() {
  Config c;
  const auto path = file_util::get_jak_project_dir() / "custom_assets" /
                    game_version_names[g_game_version] / "rounded.json";
  if (!fs::exists(path)) {
    return c;
  }
  try {
    const auto j = parse_commented_json(file_util::read_text_file(path), path.string());
    auto read = [&](const char* key, Rules& out) {
      if (!j.contains(key)) {
        return;
      }
      for (const auto& [name, v] : j.at(key).items()) {
        out[name] = {std::cos(v.at(0).get<float>() * 3.14159265f / 180.f),
                     std::clamp(v.at(1).get<int>(), 1, kMaxN)};
      }
    };
    read("protos", c.protos);
    read("wind", c.wind);
    read("tfrag", c.tfrag);
    if (j.contains("leaves") && !(std::getenv("JAK_ENHANCED_LEAVES") && std::getenv("JAK_ENHANCED_LEAVES")[0] == '0')) {
      for (const auto& [name, v] : j.at("leaves").items()) {
        c.leaves[name] = v.get<std::string>();
      }
    }
    if (j.contains("models") &&
        !(std::getenv("JAK_ENHANCED_MODELS") && std::getenv("JAK_ENHANCED_MODELS")[0] == '0')) {
      for (const auto& [name, v] : j.at("models").items()) {
        c.models[name] = v.is_array() ? v.at(0).get<std::string>() : v.get<std::string>();
        for (size_t i = 1; v.is_array() && i < v.size(); i++) {
          c.models_at[name].push_back(v.at(i).get<std::array<float, 4>>());
        }
      }
    }
    if (j.contains("drifts")) {
      for (const auto& name : j.at("drifts").at("models")) {
        c.drift.insert(name.get<std::string>());
      }
      for (const auto& name : j.at("drifts").at("ground")) {
        c.drift_on.insert(name.get<std::string>());
      }
    }
    if (j.contains("settle")) {
      for (const auto& name : j.at("settle")) {
        c.settle.insert(name.get<std::string>());
      }
    }
    if (j.contains("textures") &&
        !(std::getenv("JAK_ENHANCED_TILES") && std::getenv("JAK_ENHANCED_TILES")[0] == '0')) {
      for (const auto& [name, v] : j.at("textures").items()) {
        for (const auto& e : v) {
          if (e.is_number()) {
            c.textures[name].world = e.get<float>();
          } else {
            c.textures[name].files.push_back(e.get<std::string>());
          }
        }
      }
    }
  } catch (const std::exception& e) {
    lg::warn("[enhanced] rounded: bad {}: {}", path.string(), e.what());
  }
  return c;
}

const Rule* find(const Rules& rules, std::string name) {
  if (name.size() > 3 && name.compare(name.size() - 3, 3, ".mb") == 0) {
    name.resize(name.size() - 3);
  }
  auto it = rules.find(name);
  return it == rules.end() ? nullptr : &it->second;
}

Vec3 unit(const Vec3& v) {
  const float l = v.length();
  return l > 1e-6f ? v / l : Vec3(0, 0, 0);
}

using Tri = std::array<u32, 3>;

// a strip stream's triangles
template <typename F>
void each_tri(const u32* idx, size_t count, bool strips, F&& fn) {
  if (!strips) {
    for (size_t i = 0; i + 2 < count; i += 3) {
      fn(Tri{idx[i], idx[i + 1], idx[i + 2]});
    }
    return;
  }
  size_t start = 0;
  for (size_t i = 0; i < count; i++) {
    if (idx[i] == UINT32_MAX) {
      start = i + 1;
    } else if (i >= start + 2) {
      Tri t{idx[i - 2], idx[i - 1], idx[i]};
      if ((i - start) & 1) {
        std::swap(t[0], t[1]);
      }
      if (t[0] != t[1] && t[1] != t[2] && t[0] != t[2]) {
        fn(t);
      }
    }
  }
}

// the blended time of day colors, added to a tree's palette. They're many more than it has room for:
// gathered first, then the likest ones share one (settle)
struct Blend {
  tfrag3::PackedTimeOfDay& tod;
  struct Want {
    u32 vert;
    std::array<u8, 32> rgba;  // 8 palettes x rgba
  };
  std::vector<Want> wants;
  int spread = 0;  // the most two colors sharing one differ (of 255)

  // vert's color: between three's. The nearest corner's for now
  u16 get(u32 vert, const std::array<u32, 3>& c, const std::array<float, 3>& w) {
    const int big = w[0] >= w[1] && w[0] >= w[2] ? 0 : (w[1] >= w[2] ? 1 : 2);
    if ((c[0] == c[1] && c[1] == c[2]) || c[0] >= tod.color_count || c[1] >= tod.color_count ||
        c[2] >= tod.color_count) {
      return (u16)c[big];
    }
    Want want;
    want.vert = vert;
    int off = 0;
    for (int k = 0; k < 32; k++) {
      float v = 0;
      for (int i = 0; i < 3; i++) {
        v += w[i] * tod.read(c[i], k / 4, k % 4);
      }
      want.rgba[k] = (u8)std::clamp(std::lround(v), 0l, 255l);
      off = std::max(off, std::abs((int)want.rgba[k] - (int)tod.read(c[big], k / 4, k % 4)));
    }
    if (off > 3) {
      wants.push_back(want);
    }
    return (u16)c[big];
  }

  void settle(std::vector<tfrag3::PreloadedVertex>& verts) {
    const size_t room = tod.color_count < kMaxColors ? kMaxColors - tod.color_count : 0;
    if (wants.empty() || !room) {
      return;
    }
    // the box of colors with the widest spread in any channel is cut in two there, over and over
    struct Box {
      u32 from, to;
      int wide = 0, channel = 0, cut = 0;
      bool operator<(const Box& o) const { return wide < o.wide; }
    };
    auto measure = [&](Box& box) {
      std::array<u8, 32> lo, hi;
      lo.fill(255);
      hi.fill(0);
      for (u32 i = box.from; i < box.to; i++) {
        for (int k = 0; k < 32; k++) {
          lo[k] = std::min(lo[k], wants[i].rgba[k]);
          hi[k] = std::max(hi[k], wants[i].rgba[k]);
        }
      }
      for (int k = 0; k < 32; k++) {
        if (hi[k] - lo[k] > box.wide) {
          box.wide = hi[k] - lo[k];
          box.channel = k;
          box.cut = (lo[k] + hi[k] + 1) / 2;
        }
      }
    };
    std::vector<Box> boxes{{0, (u32)wants.size()}};
    measure(boxes[0]);
    while (boxes.size() < room && boxes.front().wide > 4) {
      std::pop_heap(boxes.begin(), boxes.end());
      const Box box = boxes.back();
      boxes.pop_back();
      const auto mid =
          std::partition(wants.begin() + box.from, wants.begin() + box.to,
                         [&](const Want& w) { return w.rgba[box.channel] < box.cut; });
      const u32 at = (u32)(mid - wants.begin());
      for (Box half : {Box{box.from, at}, Box{at, box.to}}) {
        measure(half);
        boxes.push_back(half);
        std::push_heap(boxes.begin(), boxes.end());
      }
    }
    spread = boxes.front().wide;
    for (const auto& box : boxes) {
      std::array<u64, 32> sum{};
      const u32 at = tod.color_count++;
      const size_t need = ((size_t)at / 4 + 1) * 4 * 4 * 8;
      if (tod.data.size() < need) {
        tod.data.resize(need, 0);
      }
      for (u32 i = box.from; i < box.to; i++) {
        for (int k = 0; k < 32; k++) {
          sum[k] += wants[i].rgba[k];
        }
        verts[wants[i].vert].color_index = (u16)at;
      }
      for (int k = 0; k < 32; k++) {
        tod.read(at, k / 4, k % 4) = (u8)(sum[k] / (box.to - box.from));
      }
    }
  }
};

// a vertex between three, all but its place
struct TieMix {
  std::vector<tfrag3::PreloadedVertex>& verts;
  Blend& blend;
  bool own_normal;  // the game's normals, interpolated (its reflections use them)

  Vec3 pos(u32 v) const { return Vec3(verts[v].x, verts[v].y, verts[v].z); }
  static Vec3 normal_of(u32 n) {
    auto c = [&](int s) { return (float)((s32)(n << (22 - s)) >> 22) / 511.f; };
    return Vec3(c(0), c(10), c(20));
  }
  static u32 pack(const Vec3& n, u32 spare) {
    auto c = [](float f) { return (u32)(std::lround(std::clamp(f, -1.f, 1.f) * 511.f) & 0x3ff); };
    return c(n.x()) | (c(n.y()) << 10) | (c(n.z()) << 20) | (spare & 0xc0000000u);
  }
  u32 add(const Tri& t, const std::array<float, 3>& w, const Vec3& p, Vec3 n) {
    const auto &a = verts[t[0]], &b = verts[t[1]], &c = verts[t[2]];
    const tfrag3::PreloadedVertex* v[3] = {&a, &b, &c};
    const int big = w[0] >= w[1] && w[0] >= w[2] ? 0 : (w[1] >= w[2] ? 1 : 2);
    auto o = *v[big];
    o.x = p.x();
    o.y = p.y();
    o.z = p.z();
    o.s = w[0] * a.s + w[1] * b.s + w[2] * c.s;
    o.t = w[0] * a.t + w[1] * b.t + w[2] * c.t;
    const Vec3 game = normal_of(a.nor) * w[0] + normal_of(b.nor) * w[1] + normal_of(c.nor) * w[2];
    if (own_normal && game.length() > 0.1f) {
      n = unit(game);
    } else if (n.dot(game) < 0) {
      n = n * -1.f;
    }
    o.nor = pack(n, o.nor);
    o.color_index = blend.get(verts.size(), {a.color_index, b.color_index, c.color_index}, w);
    // (the sway: a leaf's height and reach, a trunk's height; EnhancedTieWind.h)
    const int leaves = (a.enh_sway >> 15) + (b.enh_sway >> 15) + (c.enh_sway >> 15);
    auto mix = [&](int shift, int mask) {
      float s = 0;
      for (int i = 0; i < 3; i++) {
        s += w[i] * ((v[i]->enh_sway >> shift) & mask);
      }
      return (u16)(std::min<long>(std::lround(s), mask) << shift);
    };
    if (leaves == 3) {
      o.enh_sway = 0x8000 | mix(8, 0x7f) | mix(0, 0xff);
    } else if (leaves == 0) {
      o.enh_sway = mix(0, 0x7fff);
    }
    verts.push_back(o);
    return verts.size() - 1;
  }
};

struct ShrubMix {
  std::vector<tfrag3::ShrubGpuVertex>& verts;

  Vec3 pos(u32 v) const { return Vec3(verts[v].x, verts[v].y, verts[v].z); }
  u32 add(const Tri& t, const std::array<float, 3>& w, const Vec3& p, const Vec3&) {
    const auto &a = verts[t[0]], &b = verts[t[1]], &c = verts[t[2]];
    auto o = w[0] >= w[1] && w[0] >= w[2] ? a : (w[1] >= w[2] ? b : c);
    o.x = p.x();
    o.y = p.y();
    o.z = p.z();
    o.s = w[0] * a.s + w[1] * b.s + w[2] * c.s;
    o.t = w[0] * a.t + w[1] * b.t + w[2] * c.t;
    for (int k = 0; k < 3; k++) {
      o.rgba_base[k] = (u8)std::lround(w[0] * a.rgba_base[k] + w[1] * b.rgba_base[k] + w[2] * c.rgba_base[k]);
    }
    verts.push_back(o);
    return verts.size() - 1;
  }
};

/*!
 * The curved surface over a set of triangles (all the copies of a piece in a tree, all its
 * textures): the corners welded by place, which edges are hard, and a curve for every edge, shared
 * by the triangles either side, so nothing opens up.
 */
struct Surface {
  Rule rule;
  std::vector<Tri> tris;                   // the mesh's own vertices
  std::map<Tri, int> tri_of;               // (sorted) -> tris
  std::vector<Vec3> at;                    // the welded corners
  std::vector<std::array<int, 3>> corner;  // per triangle
  std::vector<std::array<Vec3, 3>> normal;  // per triangle's corner
  struct Edge {
    int a, b;  // welded, a < b
    std::vector<std::pair<int, int>> faces;  // triangle, its side (corner k to k + 1)
    bool hard = true;
    Vec3 ca, cb;  // the curve's inner points
  };
  std::vector<Edge> edges;
  std::vector<std::array<int, 3>> side;  // per triangle: its edges
  std::vector<std::vector<u32>> grid;    // per triangle: its new vertices, made when first drawn

  static Tri sorted(Tri t) {
    std::sort(t.begin(), t.end());
    return t;
  }

  void add(const Tri& t) {
    if (tri_of.emplace(sorted(t), (int)tris.size()).second) {
      tris.push_back(t);
    }
  }

  template <typename Mix>
  void build(const Mix& mix) {
    std::map<std::array<s64, 3>, int> weld;
    auto welded = [&](u32 v) {
      const Vec3 p = mix.pos(v);
      std::array<s64, 3> k{(s64)std::floor(p.x() / kWeld), (s64)std::floor(p.y() / kWeld),
                           (s64)std::floor(p.z() / kWeld)};
      for (int d = 0; d < 27; d++) {
        auto it = weld.find({k[0] + d % 3 - 1, k[1] + d / 3 % 3 - 1, k[2] + d / 9 - 1});
        if (it != weld.end() && (at[it->second] - p).length() < kWeld) {
          return it->second;
        }
      }
      weld.emplace(k, (int)at.size());
      at.push_back(p);
      return (int)at.size() - 1;
    };
    std::vector<Vec3> face(tris.size());
    std::map<std::pair<int, int>, int> edge_of;
    std::map<std::array<int, 3>, int> same;  // (drawn from both sides: the same face twice)
    side.assign(tris.size(), {-1, -1, -1});
    normal.resize(tris.size());
    grid.resize(tris.size());
    for (size_t f = 0; f < tris.size(); f++) {
      corner.push_back({welded(tris[f][0]), welded(tris[f][1]), welded(tris[f][2])});
      const auto& c = corner[f];
      face[f] = unit((at[c[1]] - at[c[0]]).cross(at[c[2]] - at[c[0]]));
      auto sc = c;
      std::sort(sc.begin(), sc.end());
      const bool first = same.emplace(sc, (int)f).second && face[f].length() > 0.5f;
      for (int k = 0; k < 3; k++) {
        int a = c[k], b = c[(k + 1) % 3];
        if (a == b) {
          continue;
        }
        auto it = edge_of.emplace(std::minmax(a, b), (int)edges.size());
        if (it.second) {
          edges.push_back({std::min(a, b), std::max(a, b), {}, true, {}, {}});
        }
        side[f][k] = it.first->second;
        if (first) {
          edges[it.first->second].faces.push_back({(int)f, k});
        }
      }
    }
    // the faces of a sheet all turned the same way (the strips' own turns are anyone's guess)
    std::vector<char> seen(tris.size(), 0), flip(tris.size(), 0);
    std::vector<int> stack;
    for (size_t s = 0; s < tris.size(); s++) {
      if (seen[s]) {
        continue;
      }
      seen[s] = 1;
      stack.push_back((int)s);
      while (!stack.empty()) {
        const int f = stack.back();
        stack.pop_back();
        for (int k = 0; k < 3; k++) {
          if (side[f][k] < 0) {
            continue;
          }
          const auto& e = edges[side[f][k]];
          if (e.faces.size() != 2) {
            continue;
          }
          const auto& [g, gk] = e.faces[0].first == f ? e.faces[1] : e.faces[0];
          if (seen[g]) {
            continue;
          }
          seen[g] = 1;
          // (consistent when the shared edge is walked in opposite directions)
          const bool opposite = corner[f][k] != corner[g][gk];
          flip[g] = opposite ? flip[f] : !flip[f];
          stack.push_back(g);
        }
      }
    }
    for (size_t f = 0; f < tris.size(); f++) {
      if (flip[f]) {
        face[f] = face[f] * -1.f;
      }
    }
    // the soft edges join their faces' corners: a corner's normal is its smooth side's
    std::vector<int> up(tris.size() * 3);
    for (size_t i = 0; i < up.size(); i++) {
      up[i] = (int)i;
    }
    auto root = [&](int i) {
      while (up[i] != i) {
        i = up[i] = up[up[i]];
      }
      return i;
    };
    auto corner_at = [&](int f, int v) {
      return f * 3 + (corner[f][0] == v ? 0 : corner[f][1] == v ? 1 : 2);
    };
    std::vector<std::vector<int>> hard_at(at.size());  // a corner's hard edges
    for (size_t i = 0; i < edges.size(); i++) {
      auto& e = edges[i];
      if (e.faces.size() == 2) {
        const int f = e.faces[0].first, g = e.faces[1].first;
        e.hard = face[f].dot(face[g]) < rule.cos_crease;
        if (!e.hard) {
          up[root(corner_at(f, e.a))] = root(corner_at(g, e.a));
          up[root(corner_at(f, e.b))] = root(corner_at(g, e.b));
        }
      }
      if (e.hard) {
        hard_at[e.a].push_back((int)i);
        hard_at[e.b].push_back((int)i);
      }
    }
    std::vector<Vec3> sum(up.size(), Vec3(0, 0, 0));
    for (size_t f = 0; f < tris.size(); f++) {
      for (int k = 0; k < 3; k++) {
        const Vec3 a = unit(at[corner[f][(k + 1) % 3]] - at[corner[f][k]]);
        const Vec3 b = unit(at[corner[f][(k + 2) % 3]] - at[corner[f][k]]);
        const float angle = std::acos(std::clamp(a.dot(b), -1.f, 1.f));
        sum[root((int)f * 3 + k)] += face[f] * angle;
      }
    }
    for (size_t f = 0; f < tris.size(); f++) {
      for (int k = 0; k < 3; k++) {
        const Vec3 n = unit(sum[root((int)f * 3 + k)]);
        normal[f][k] = n.length() > 0.5f ? n : face[f];
      }
    }
    // the curves
    for (size_t i = 0; i < edges.size(); i++) {
      auto& e = edges[i];
      const Vec3 a = at[e.a], b = at[e.b], d = (b - a) / 3.f;
      auto end = [&](int v, const Vec3& out) {
        if (!e.hard) {
          const int c = corner_at(e.faces[0].first, v);
          const Vec3& n = normal[c / 3][c % 3];
          return out - n * out.dot(n);
        }
        // a hard edge goes on into the next one if there's just one and it doesn't turn a corner
        if (hard_at[v].size() != 2) {
          return out;
        }
        const auto& o = edges[hard_at[v][0] == (int)i ? hard_at[v][1] : hard_at[v][0]];
        const Vec3 in = at[v] - at[o.a == v ? o.b : o.a];
        const Vec3 to = unit(out), from = unit(in);
        if (to.dot(from) < 0.25f) {
          return out;
        }
        return unit(to + from) * out.length();
      };
      e.ca = a + end(e.a, d);
      e.cb = b + end(e.b, d * -1.f);
    }
  }

  // the new vertices of a triangle: rows of a grid, row r (0..n) r + 1 long, from corner 0
  template <typename Mix>
  const std::vector<u32>& vertices(int f, Mix& mix) {
    auto& g = grid[f];
    if (!g.empty()) {
      return g;
    }
    const int n = rule.n;
    const auto& c = corner[f];
    Vec3 p[3] = {at[c[0]], at[c[1]], at[c[2]]};
    // cp[k][0..1]: the inner points of side k, from corner k on
    Vec3 cp[3][2];
    for (int k = 0; k < 3; k++) {
      const int s = side[f][k];
      const Vec3 a = p[k], b = p[(k + 1) % 3];
      if (s < 0) {
        cp[k][0] = a + (b - a) / 3.f;
        cp[k][1] = a + (b - a) * (2.f / 3.f);
      } else if (edges[s].a == c[k]) {
        cp[k][0] = edges[s].ca;
        cp[k][1] = edges[s].cb;
      } else {
        cp[k][0] = edges[s].cb;
        cp[k][1] = edges[s].ca;
      }
    }
    const Vec3 e = (cp[0][0] + cp[0][1] + cp[1][0] + cp[1][1] + cp[2][0] + cp[2][1]) / 6.f;
    const Vec3 mid = e + (e - (p[0] + p[1] + p[2]) / 3.f) * 0.5f;
    for (int r = 0; r <= n; r++) {
      for (int k = 0; k <= r; k++) {
        const float u = (float)(n - r) / n, w = (float)k / n, v = (float)(r - k) / n;
        if (r == 0 || (r == n && (k == 0 || k == n))) {
          g.push_back(tris[f][r == 0 ? 0 : k == 0 ? 1 : 2]);  // (the game's own vertices)
          continue;
        }
        const Vec3 q = p[0] * (u * u * u) + p[1] * (v * v * v) + p[2] * (w * w * w) +
                       cp[0][0] * (3 * u * u * v) + cp[0][1] * (3 * u * v * v) +
                       cp[1][0] * (3 * v * v * w) + cp[1][1] * (3 * v * w * w) +
                       cp[2][0] * (3 * w * w * u) + cp[2][1] * (3 * w * u * u) + mid * (6 * u * v * w);
        const Vec3 nr = unit(normal[f][0] * u + normal[f][1] * v + normal[f][2] * w);
        g.push_back(mix.add(tris[f], {u, v, w}, q, nr));
      }
    }
    return g;
  }

  // a stream's triangles as the new ones' strips (or plain triangles)
  template <typename Mix>
  u32 emit(const u32* idx, size_t count, bool strips, Mix& mix, std::vector<u32>& out) {
    u32 made = 0;
    each_tri(idx, count, strips, [&](const Tri& t) {
      const auto it = tri_of.find(sorted(t));
      if (it == tri_of.end()) {
        return;
      }
      const auto& g = vertices(it->second, mix);
      const int n = rule.n;
      auto id = [&](int r, int k) { return g[r * (r + 1) / 2 + k]; };
      for (int r = 0; r < n; r++) {
        if (strips) {
          for (int k = 0; k <= r; k++) {
            out.push_back(id(r + 1, k));
            out.push_back(id(r, k));
          }
          out.push_back(id(r + 1, r + 1));
          out.push_back(UINT32_MAX);
        } else {
          for (int k = 0; k <= r; k++) {
            out.insert(out.end(), {id(r, k), id(r + 1, k), id(r + 1, k + 1)});
            if (k < r) {
              out.insert(out.end(), {id(r, k), id(r + 1, k + 1), id(r, k + 1)});
            }
          }
        }
        made += 2 * r + 1;
      }
    });
    return made;
  }
};

// A leaf's model, laid flat in leaf space: s across (-1..1), h off the blade (in leaf lengths),
// t along (0 its stem's foot, 1 the tip). Each mesh of the glb is a variant.
struct LeafModel {
  struct Vertex {
    float s, h, t;
    Vec3 n;
    float u, v;
  };
  std::vector<std::vector<Vertex>> verts;
  std::vector<std::vector<u32>> indices;
  tfrag3::Texture tex;
};

bool load_leaf(const std::string& file, LeafModel& out) {
  const auto path = file_util::get_jak_project_dir() / "custom_assets" /
                    game_version_names[g_game_version] / "scenery" / file;
  tinygltf::TinyGLTF loader;
  tinygltf::Model model;
  std::string err, warn;
  if (!loader.LoadBinaryFromFile(&model, &err, &warn, path.string())) {
    lg::warn("[enhanced] leaves: can't read {}: {}", path.string(), err);
    return false;
  }
  for (const auto& n : gltf_util::flatten_nodes_from_all_scenes(model)) {
    const auto& node = model.nodes[n.node_idx];
    if (node.mesh < 0) {
      continue;
    }
    for (const auto& prim : model.meshes[node.mesh].primitives) {
      if (prim.mode != TINYGLTF_MODE_TRIANGLES || prim.indices < 0) {
        continue;
      }
      auto ex = gltf_util::gltf_vertices(model, prim.attributes, n.w_T_node, false, true, "");
      auto& vs = out.verts.emplace_back();
      for (size_t i = 0; i < ex.vtx.size(); i++) {
        const auto& v = ex.vtx[i];
        vs.push_back({v.x / 4096.f, v.y / 4096.f, v.z / 4096.f,
                      i < ex.normals.size() ? ex.normals[i] : Vec3(0, 1, 0), v.s, v.t});
      }
      auto inds = gltf_util::gltf_index_buffer(model, prim.indices, 0);
      out.indices.emplace_back(inds.begin(), inds.end());
      const int ti = prim.material < 0 ? -1
                                       : model.materials[prim.material].pbrMetallicRoughness.baseColorTexture.index;
      if (out.tex.data.empty() && ti >= 0 && model.textures[ti].source >= 0) {
        const auto& img = model.images[model.textures[ti].source];
        if (img.bits == 8 && img.component >= 3 && !img.image.empty()) {
          out.tex.w = img.width;
          out.tex.h = img.height;
          out.tex.data.resize((size_t)img.width * img.height);
          for (size_t p = 0; p < out.tex.data.size(); p++) {
            const u8* c = &img.image[p * img.component];
            out.tex.data[p] = c[0] | (c[1] << 8) | (c[2] << 16) | 0xff000000u;
          }
        }
      }
    }
  }
  return !out.verts.empty() && !out.tex.data.empty();
}

// One of the game's leaves: a strip of card either side of its rib, a grid of vertices (rows along
// it, columns from one rim over the rib to the other). A smooth surface through them.
struct LeafCard {
  int rows = 0, side = 0;                // side: columns from the rib to a rim
  int crown = 0;                         // which end is the crown's: 1 the first row, -1 the last (0 unknown)
  std::vector<u32> vert;                 // rows x (2 side + 1)
  std::vector<Vec3> pos;

  const Vec3& at(int r, int c) const { return pos[r * (2 * side + 1) + c]; }
  // (a half is a parabola from the rib through its middle to its rim: the rib stays a fold)
  Vec3 across(int r, float s) const {
    const int d = s < 0 ? -1 : 1;
    const float x = std::abs(s) * side;
    const int i = std::clamp((int)x, 0, side - 1);
    if (side < 2) {
      return at(r, side) + (at(r, side + d) - at(r, side)) * x;
    }
    const int m = std::clamp(i, 1, side - 1);
    const Vec3 a = at(r, side + d * (m - 1)), b = at(r, side + d * m), c = at(r, side + d * (m + 1));
    const float k = x - m;
    return b + (c - a) * (0.5f * k) + (a + c - b * 2.f) * (0.5f * k * k);
  }
  Vec3 eval(float s, float t) const {
    const float y = t * (rows - 1);
    if (y < 0) {  // (the stem's foot, inside the crown)
      const Vec3 a = across(0, s);
      return a + (across(1, s) - a) * y;
    }
    const int i = std::clamp((int)y, 0, rows - 2);
    const float f = y - i;
    const Vec3 b = across(i, s), c = across(i + 1, s);
    const Vec3 a = i > 0 ? across(i - 1, s) : b * 2.f - c;
    const Vec3 d = i + 2 < rows ? across(i + 2, s) : c * 2.f - b;
    return b + (c - a) * (0.5f * f) + (a * 2.f - b * 5.f + c * 4.f - d) * (0.5f * f * f) +
           (b * 3.f - a - c * 3.f + d) * (0.5f * f * f * f);
  }
};

/*!
 * The cards among a surface's triangles (joined through their welded corners), and the model bent over
 * each: which card a triangle is of, each card's new triangles. False: some of them aren't leaves.
 */
bool bend_leaves(Surface& s,
                 std::vector<tfrag3::PreloadedVertex>& verts,
                 Blend& blend,
                 const LeafModel& model,
                 bool strips,
                 const std::string& tex_name,
                 std::vector<int>& card_of,
                 std::vector<std::vector<u32>>& leaf_indices) {
  TieMix mix{verts, blend, false};
  s.build(mix);
  std::vector<int> up(s.at.size());
  for (size_t i = 0; i < up.size(); i++) {
    up[i] = (int)i;
  }
  auto root = [&](std::vector<int>& u, int i) {
    while (u[i] != i) {
      i = u[i] = u[u[i]];
    }
    return i;
  };
  std::vector<int> any_vert(s.at.size(), -1);
  for (size_t f = 0; f < s.tris.size(); f++) {
    for (int k = 0; k < 3; k++) {
      any_vert[s.corner[f][k]] = (int)s.tris[f][k];
      up[root(up, s.corner[f][k])] = root(up, s.corner[f][0]);
    }
  }
  std::map<int, std::vector<int>> tris_of;  // card's root -> triangles
  for (size_t f = 0; f < s.tris.size(); f++) {
    tris_of[root(up, s.corner[f][0])].push_back((int)f);
  }

  auto key = [](float x) { return (int)std::lround(x * 64.f); };
  // two leaves can be one strip, joined over the crown: the row at one end has half the others'
  // vertices. Split there, that row to both (its key: where the leaf starts)
  std::vector<std::pair<std::vector<int>, int>> parts;
  for (const auto& [r, fs] : tris_of) {
    std::map<int, std::set<int>> row;
    for (int f : fs) {
      for (int p : s.corner[f]) {
        row[key(verts[any_vert[p]].t)].insert(p);
      }
    }
    int shared = INT_MIN;
    if (row.size() > 2) {
      const auto a = row.begin(), z = std::prev(row.end());
      if (a->second.size() * 2 == z->second.size()) {
        shared = a->first;
      } else if (z->second.size() * 2 == a->second.size()) {
        shared = z->first;
      }
    }
    if (shared == INT_MIN) {
      parts.push_back({fs, shared});
      continue;
    }
    std::vector<int> leaf(s.at.size());
    for (size_t i = 0; i < leaf.size(); i++) {
      leaf[i] = (int)i;
    }
    auto joined = [&](int p) { return key(verts[any_vert[p]].t) == shared; };
    for (int f : fs) {
      for (int k = 0; k < 3; k++) {
        const int a = s.corner[f][k], c = s.corner[f][(k + 1) % 3];
        if (!joined(a) && !joined(c)) {
          leaf[root(leaf, a)] = root(leaf, c);
        }
      }
    }
    std::map<int, std::vector<int>> split;
    for (int f : fs) {
      for (int p : s.corner[f]) {
        if (!joined(p)) {
          split[root(leaf, p)].push_back(f);
          break;
        }
      }
    }
    for (auto& [l, tris] : split) {
      parts.push_back({std::move(tris), shared});
    }
  }

  std::vector<LeafCard> cards;
  card_of.assign(s.tris.size(), -1);
  double fall = 0;  // how much higher the cards' first rows are than their last
  for (const auto& [fs, crown] : parts) {
    std::set<int> pts;
    for (int f : fs) {
      pts.insert(s.corner[f].begin(), s.corner[f].end());
      card_of[f] = (int)cards.size();
    }
    // its rows and columns, by the texture's coordinates (the rib at the picture's left edge)
    std::set<int> us, vs;
    for (int p : pts) {
      us.insert(key(verts[any_vert[p]].s));
      vs.insert(key(verts[any_vert[p]].t));
    }
    const int rib_u = *us.begin();
    std::vector<int> half(s.at.size(), -1);
    for (int p : pts) {
      half[p] = p;
    }
    auto is_rib = [&](int p) { return key(verts[any_vert[p]].s) == rib_u; };
    for (int f : fs) {
      for (int k = 0; k < 3; k++) {
        const int a = s.corner[f][k], b = s.corner[f][(k + 1) % 3];
        if (!is_rib(a) && !is_rib(b)) {
          half[root(half, a)] = root(half, b);
        }
      }
    }
    LeafCard card;
    card.rows = (int)vs.size();
    card.side = (int)us.size() - 1;
    const int cols = 2 * card.side + 1;
    std::vector<int> grid(card.rows * cols, -1);
    std::map<int, int> sides;
    bool ok = card.rows >= 2 && card.side >= 1 && (int)pts.size() == card.rows * cols;
    for (int p : pts) {
      const auto& v = verts[any_vert[p]];
      const int row = (int)std::distance(vs.begin(), vs.find(key(v.t)));
      int col = (int)std::distance(us.begin(), us.find(key(v.s)));
      if (col > 0) {
        const int which = sides.emplace(root(half, p), (int)sides.size()).first->second;
        ok = ok && which < 2;
        col = which == 0 ? -col : col;
      }
      const int g = row * cols + card.side + col;
      ok = ok && g >= 0 && g < (int)grid.size() && grid[g] < 0;
      if (!ok) {
        break;
      }
      grid[g] = p;
    }
    if (!ok) {
      lg::warn("[enhanced] leaves {}: a card of {} points in {} rows and {} columns isn't a leaf: left as they are",
               tex_name, pts.size(), vs.size(), us.size());
      return false;
    }
    for (int p : grid) {
      card.vert.push_back((u32)any_vert[p]);
      card.pos.push_back(s.at[p]);
    }
    card.crown = crown == INT_MIN ? 0 : crown == *vs.begin() ? 1 : -1;
    fall += card.at(0, card.side).y() - card.at(card.rows - 1, card.side).y();
    cards.push_back(std::move(card));
  }

  // the models over them
  for (size_t ci = 0; ci < cards.size(); ci++) {
    auto& card = cards[ci];
    const int cols = 2 * card.side + 1;
    if (card.crown ? card.crown < 0 : fall < 0) {  // (from the crown down to the tip)
      for (int r = 0; r < card.rows / 2; r++) {
        for (int c = 0; c < cols; c++) {
          std::swap(card.vert[r * cols + c], card.vert[(card.rows - 1 - r) * cols + c]);
          std::swap(card.pos[r * cols + c], card.pos[(card.rows - 1 - r) * cols + c]);
        }
      }
    }
    float length = 0;
    for (int r = 1; r < card.rows; r++) {
      length += (card.at(r, card.side) - card.at(r - 1, card.side)).length();
    }
    const Vec3 inside = card.at(0, card.side) - Vec3(0, length * 0.5f, 0);
    const auto& mv = model.verts[ci % model.verts.size()];
    const float turn = (ci / model.verts.size()) & 1 ? -1.f : 1.f;
    const u32 base = verts.size();
    for (const auto& v : mv) {
      const float vs = v.s * turn;
      const float t = (v.t - 0.1f) / 0.9f;  // (its bare stem goes into the crown)
      const float e = 0.02f, side = vs < 0 ? -1.f : 1.f;
      const Vec3 p = card.eval(vs, t);
      const Vec3 ds = (card.eval(vs + e * side, t) - p) * (side / e);
      const Vec3 dt = (card.eval(vs, t + e) - card.eval(vs, t - e)) / (2 * e);
      Vec3 up_n = unit(ds.cross(dt));
      if (up_n.dot(p - inside) < 0) {
        up_n = up_n * -1.f;
      }
      const Vec3 at = p + up_n * (v.h * length);
      const Vec3 n = unit(unit(ds) * (v.n.x() * turn / std::max(ds.length(), 1.f)) +
                          unit(dt) * (v.n.z() / std::max(dt.length(), 1.f)) + up_n * (v.n.y() / length));
      // its light and sway: between the card's three vertices around it
      const float x = std::clamp((vs + 1.f) * card.side, 0.f, cols - 1.001f);
      const float y = std::clamp(t * (card.rows - 1), 0.f, card.rows - 1.001f);
      const int c = (int)x, r = (int)y;
      const float a = x - c, b = y - r;
      auto id = [&](int rr, int cc) { return card.vert[rr * cols + cc]; };
      const Tri tri = a + b < 1.f ? Tri{id(r, c), id(r, c + 1), id(r + 1, c)}
                                  : Tri{id(r + 1, c + 1), id(r + 1, c), id(r, c + 1)};
      const std::array<float, 3> w = a + b < 1.f ? std::array<float, 3>{1.f - a - b, a, b}
                                                 : std::array<float, 3>{a + b - 1.f, 1.f - a, 1.f - b};
      const u32 made = mix.add(tri, w, at, n);
      verts[made].s = v.u;
      verts[made].t = v.v;
      verts[made].nor = TieMix::pack(n, 0);  // (its underside faces down)
    }
    auto& li = leaf_indices.emplace_back();
    const auto& mi = model.indices[ci % model.indices.size()];
    for (size_t i = 0; i + 2 < mi.size(); i += 3) {
      li.insert(li.end(), {base + mi[i], base + mi[i + 1], base + mi[i + 2]});
      if (strips) {
        li.push_back(UINT32_MAX);
      }
    }
  }
  return true;
}

/*!
 * A texture's leaf cards, still ones and the wind's, drawn as modeled leaves. The leaf keeps its place,
 * its sway and its baked light. All of the texture's cards or none, for each of the two.
 */
void model_leaves(tfrag3::Level& level,
                  tfrag3::TieTree& tree,
                  Blend& blend,
                  const std::string& tex_name,
                  const std::string& file,
                  const std::vector<bool>& modeled) {
  auto& verts = tree.unpacked.vertices;
  auto& indices = tree.unpacked.indices;
  auto ours = [&](s32 id) {
    return id >= 0 && (size_t)id < level.textures.size() && level.textures[id].debug_name == tex_name;
  };
  // (a proto with a model of its own: model_pieces')
  auto skip = [&](const auto& vis) {
    return vis.tie_proto_idx < modeled.size() && modeled[vis.tie_proto_idx];
  };
  s32 old_id = -1;
  Surface wind, still;
  for (const auto& draw : tree.instanced_wind_draws) {
    if (ours(draw.tree_tex_id)) {
      old_id = draw.tree_tex_id;
      each_tri(draw.vertex_index_stream.data(), draw.vertex_index_stream.size(), tree.use_strips,
               [&](const Tri& t) { wind.add(t); });
    }
  }
  for (const auto& draw : tree.static_draws) {
    if (ours(draw.tree_tex_id)) {
      old_id = draw.tree_tex_id;
      size_t at = draw.unpacked.idx_of_first_idx_in_full_buffer;
      for (const auto& vis : draw.vis_groups) {
        if (!skip(vis)) {
          each_tri(&indices[at], vis.num_inds, tree.use_strips, [&](const Tri& t) { still.add(t); });
        }
        at += vis.num_inds;
      }
    }
  }
  LeafModel model;
  if (old_id < 0 || !load_leaf(file, model)) {
    return;
  }
  const size_t before = verts.size();
  std::vector<int> wind_card, still_card;
  std::vector<std::vector<u32>> wind_leaves, still_leaves;
  const bool wind_ok = !wind.tris.empty() && bend_leaves(wind, verts, blend, model, tree.use_strips,
                                                         tex_name, wind_card, wind_leaves);
  const bool still_ok = !still.tris.empty() && bend_leaves(still, verts, blend, model, tree.use_strips,
                                                           tex_name, still_card, still_leaves);
  if (!wind_ok && !still_ok) {
    return;
  }

  // the model's colors brought most of the way to the game's
  {
    auto average = [](const tfrag3::Texture& t) {
      double sum[3] = {0, 0, 0}, n = 1e-6;
      for (u32 px : t.data) {
        if ((px >> 24) > 60) {
          for (int c = 0; c < 3; c++) {
            sum[c] += (px >> (8 * c)) & 0xff;
          }
          n++;
        }
      }
      return Vec3(sum[0] / n, sum[1] / n, sum[2] / n);
    };
    const auto& old = level.textures[old_id];
    const Vec3 have = average(model.tex), want = average(old);
    float gain[3];
    for (int c = 0; c < 3; c++) {
      gain[c] = std::clamp(1.f + 0.8f * (want[c] / std::max(have[c], 1.f) - 1.f), 0.6f, 1.8f);
    }
    for (u32& px : model.tex.data) {
      u32 o = px & 0xff000000u;
      for (int c = 0; c < 3; c++) {
        o |= (u32)std::min(255.f, ((px >> (8 * c)) & 0xff) * gain[c]) << (8 * c);
      }
      px = o;
    }
    model.tex.debug_name = tex_name + "-model";
    model.tex.debug_tpage_name = old.debug_tpage_name;
  }
  const s32 tex_id = (s32)level.textures.size();
  level.textures.push_back(std::move(model.tex));

  const int per_tri = tree.use_strips ? 4 : 3;
  size_t copies = 0;
  for (auto& draw : tree.instanced_wind_draws) {
    if (!wind_ok || !ours(draw.tree_tex_id)) {
      continue;
    }
    std::vector<u32> out;
    size_t at = 0;
    draw.num_triangles = 0;
    for (auto& g : draw.instance_groups) {
      const size_t start = out.size();
      std::set<int> done;
      each_tri(&draw.vertex_index_stream[at], g.num, tree.use_strips, [&](const Tri& t) {
        const auto it = wind.tri_of.find(Surface::sorted(t));
        if (it != wind.tri_of.end() && done.insert(wind_card[it->second]).second) {
          const auto& li = wind_leaves[wind_card[it->second]];
          out.insert(out.end(), li.begin(), li.end());
          draw.num_triangles += li.size() / per_tri;
        }
      });
      copies += done.size();
      at += g.num;
      g.num = out.size() - start;
    }
    draw.vertex_index_stream = std::move(out);
    draw.tree_tex_id = tex_id;
  }
  if (still_ok) {
    // (each card once, with the first of its triangles met: they share a tree's visibility)
    std::vector<u32> out;
    out.reserve(indices.size());
    std::set<int> done;
    for (auto& draw : tree.static_draws) {
      const bool leaf = ours(draw.tree_tex_id);
      size_t at = draw.unpacked.idx_of_first_idx_in_full_buffer;
      draw.unpacked.idx_of_first_idx_in_full_buffer = out.size();
      for (auto& vis : draw.vis_groups) {
        const u32 was = vis.num_inds;
        const size_t start = out.size();
        if (leaf && !skip(vis)) {
          each_tri(&indices[at], was, tree.use_strips, [&](const Tri& t) {
            const int card = still_card[still.tri_of.at(Surface::sorted(t))];
            if (done.insert(card).second) {
              out.insert(out.end(), still_leaves[card].begin(), still_leaves[card].end());
            }
          });
          vis.num_inds = out.size() - start;
          draw.num_triangles += vis.num_inds / per_tri - std::min(vis.num_tris, vis.num_inds / per_tri);
          vis.num_tris = vis.num_inds / per_tri;
        } else {
          out.insert(out.end(), indices.begin() + at, indices.begin() + at + was);
        }
        at += was;
      }
      if (leaf) {
        draw.tree_tex_id = tex_id;
      }
    }
    indices = std::move(out);
  }
  lg::info("[enhanced] leaves {}: {} leaves in the wind ({} modeled), {} still, {} new vertices", tex_name,
           copies, wind_leaves.size(), still_leaves.size(), verts.size() - before);
}

bool load_picture(const std::string& file, tfrag3::Texture& tex);

// A model that stands in for a TIE proto: made in the proto's own space (meters, y up), a part for each
// material. A material named as one of the level's textures is drawn with that one.
struct PieceModel {
  struct Part {
    std::string tex;
    std::vector<Vec3> pos, nrm;  // (pos in game units)
    std::vector<std::array<float, 2>> uv;
    std::vector<u32> indices;
  };
  std::vector<Part> parts;
};

bool load_piece(const std::string& file, PieceModel& out) {
  const auto path = file_util::get_jak_project_dir() / "custom_assets" /
                    game_version_names[g_game_version] / "scenery" / file;
  tinygltf::TinyGLTF loader;
  tinygltf::Model model;
  std::string err, warn;
  if (!loader.LoadBinaryFromFile(&model, &err, &warn, path.string())) {
    lg::warn("[enhanced] models: can't read {}: {}", path.string(), err);
    return false;
  }
  for (const auto& n : gltf_util::flatten_nodes_from_all_scenes(model)) {
    const auto& node = model.nodes[n.node_idx];
    if (node.mesh < 0) {
      continue;
    }
    for (const auto& prim : model.meshes[node.mesh].primitives) {
      if (prim.mode != TINYGLTF_MODE_TRIANGLES || prim.indices < 0 || prim.material < 0) {
        continue;
      }
      auto ex = gltf_util::gltf_vertices(model, prim.attributes, n.w_T_node, false, true, "");
      auto& part = out.parts.emplace_back();
      part.tex = model.materials[prim.material].name;
      for (size_t i = 0; i < ex.vtx.size(); i++) {
        const auto& v = ex.vtx[i];
        part.pos.push_back(Vec3(v.x, v.y, v.z));
        part.nrm.push_back(i < ex.normals.size() ? ex.normals[i] : Vec3(0, 1, 0));
        part.uv.push_back({v.s, v.t});
      }
      auto inds = gltf_util::gltf_index_buffer(model, prim.indices, 0);
      part.indices.assign(inds.begin(), inds.end());
    }
  }
  return !out.parts.empty();
}

// how high the level's ground is: its tfrag triangles that aren't walls, on a grid
class Heights {
 public:
  struct Floor {
    Vec3 a, b, c;
    Tri t;
    u32 tree, draw, group;
  };
  struct Hit {
    const Floor* floor = nullptr;
    std::array<float, 3> w{};
    float y = 0;
  };
  explicit Heights(const tfrag3::Level& level) {
    for (u32 k = 0; k < level.tfrag_trees[0].size(); k++) {
      const auto& tree = level.tfrag_trees[0][k];
      const auto& v = tree.unpacked.vertices;
      auto pos = [&](u32 i) { return Vec3(v[i].x, v[i].y, v[i].z); };
      for (u32 d = 0; d < tree.draws.size(); d++) {
        size_t at = tree.draws[d].unpacked.idx_of_first_idx_in_full_buffer;
        for (u32 g = 0; g < tree.draws[d].vis_groups.size(); g++) {
          const u32 n = tree.draws[d].vis_groups[g].num_inds;
          each_tri(&tree.unpacked.indices[at], n, tree.use_strips,
                   [&](const Tri& t) { add({pos(t[0]), pos(t[1]), pos(t[2]), t, k, d, g}); });
          at += n;
        }
      }
    }
  }
  // the ground at (x, z) nearest to y, up to `reach` from it
  Hit find(float x, float y, float z, float reach) const {
    Hit hit;
    const auto it = m_cells.find({cell(x), cell(z)});
    if (it == m_cells.end()) {
      return hit;
    }
    for (const u32 id : it->second) {
      const auto& [a, b, c, t, tree, draw, group] = m_floors[id];
      const float d = (b.z() - c.z()) * (a.x() - c.x()) + (c.x() - b.x()) * (a.z() - c.z());
      const float u = ((b.z() - c.z()) * (x - c.x()) + (c.x() - b.x()) * (z - c.z())) / d;
      const float w = ((c.z() - a.z()) * (x - c.x()) + (a.x() - c.x()) * (z - c.z())) / d;
      if (u < -1e-4f || w < -1e-4f || u + w > 1.0001f) {
        continue;
      }
      const float h = u * a.y() + w * b.y() + (1 - u - w) * c.y();
      if (std::abs(h - y) < reach) {
        reach = std::abs(h - y);
        hit = {&m_floors[id], {u, w, 1 - u - w}, h};
      }
    }
    return hit;
  }
  // its height; y itself where there's none
  float at(float x, float y, float z, float reach) const {
    const Hit hit = find(x, y, z, reach);
    return hit.floor ? hit.y : y;
  }

 private:
  static int cell(float v) { return (int)std::floor(v / (4 * 4096.f)); }
  void add(const Floor& f) {
    const Vec3 &a = f.a, &b = f.b, &c = f.c, n = (b - a).cross(c - a);
    if (!(n.length() > 1.f) || std::abs(n.y()) < .6f * n.length()) {
      return;
    }
    const int x0 = cell(std::min({a.x(), b.x(), c.x()})), x1 = cell(std::max({a.x(), b.x(), c.x()}));
    const int z0 = cell(std::min({a.z(), b.z(), c.z()})), z1 = cell(std::max({a.z(), b.z(), c.z()}));
    if ((x1 - x0 + 1) * (z1 - z0 + 1) > 400) {
      return;  // (far terrain)
    }
    m_floors.push_back(f);
    for (int x = x0; x <= x1; x++) {
      for (int z = z0; z <= z1; z++) {
        m_cells[{x, z}].push_back((u32)m_floors.size() - 1);
      }
    }
  }
  std::vector<Floor> m_floors;
  std::map<std::array<int, 2>, std::vector<u32>> m_cells;
};

// the middle of the loose part (what its triangles hold together) each vertex is of
std::vector<Vec3> part_middles(const PieceModel::Part& part) {
  std::map<std::array<int, 3>, u32> first;  // (split at the uvs' seams: one place, one vertex)
  std::vector<u32> up(part.pos.size());
  for (u32 i = 0; i < up.size(); i++) {
    const Vec3& p = part.pos[i];
    up[i] = first.emplace(std::array<int, 3>{(int)std::lround(p.x()), (int)std::lround(p.y()), (int)std::lround(p.z())}, i)
                .first->second;
  }
  auto root = [&](u32 i) {
    while (up[i] != i) {
      i = up[i] = up[up[i]];
    }
    return i;
  };
  for (size_t i = 0; i + 2 < part.indices.size(); i += 3) {
    up[root(part.indices[i + 1])] = root(part.indices[i]);
    up[root(part.indices[i + 2])] = root(part.indices[i]);
  }
  std::vector<Vec3> sum(up.size(), Vec3(0, 0, 0));
  std::vector<int> n(up.size());
  for (u32 i = 0; i < up.size(); i++) {
    sum[root(i)] += part.pos[i];
    n[root(i)]++;
  }
  std::vector<Vec3> out;
  for (u32 i = 0; i < up.size(); i++) {
    out.push_back(sum[root(i)] / (float)n[root(i)]);
  }
  return out;
}

// the triangles, in the world, of one stone or rock that stands in the sand
using Stone = std::vector<std::array<Vec3, 3>>;

// a copy's loose parts, each a stone of its own
void add_stones(const PieceModel::Part& part, const std::vector<Vec3>& middles, const std::vector<Vec3>& world,
                std::vector<Stone>& out) {
  std::map<std::array<float, 3>, Stone> by;
  for (size_t i = 0; i + 2 < part.indices.size(); i += 3) {
    const Vec3& m = middles[part.indices[i]];
    by[{m.x(), m.y(), m.z()}].push_back(
        {world[part.indices[i]], world[part.indices[i + 1]], world[part.indices[i + 2]]});
  }
  for (auto& [m, stone] : by) {
    out.push_back(std::move(stone));
  }
}

/*!
 * The sand heaped against the stones and rocks standing in it ("drifts"): a low collar round each one's
 * outline at the ground, higher to windward and running out in a tail behind it, its rim under the ground.
 * It is the ground's own: each vertex takes the picture's place, the light and the normal of the triangle
 * under it, so no edge shows. Before, the flat sand just cut through them.
 */
void sand_drifts(tfrag3::Level& level, const std::vector<Stone>& stones, const Config& config) {
  if (stones.empty() || config.drift_on.empty()) {
    return;
  }
  const Heights ground(level);
  auto& trees = level.tfrag_trees[0];
  auto sand = [&](const Heights::Floor& f) {
    const s32 id = trees[f.tree].draws[f.draw].tree_tex_id;
    return id >= 0 && (size_t)id < level.textures.size() && config.drift_on.count(level.textures[id].debug_name);
  };
  std::map<std::array<u32, 2>, std::vector<std::vector<u32>>> made;  // by tree and draw, its groups
  std::vector<Blend> blends;
  for (auto& tree : trees) {
    blends.push_back(Blend{tree.colors, {}});
  }
  size_t heaps = 0, tris = 0;
  std::map<std::string, int> others;  // (the other grounds stones lie on, for the log)
  constexpr float kM = 4096.f;
  for (const Stone& stone : stones) {
    Vec3 lo = stone[0][0], hi = lo;
    for (const auto& t : stone) {
      for (const Vec3& p : t) {
        for (int k = 0; k < 3; k++) {
          lo[k] = std::min(lo[k], p[k]);
          hi[k] = std::max(hi[k], p[k]);
        }
      }
    }
    // (too small for one to show, or a stone taken out)
    if (std::max(hi.x() - lo.x(), hi.z() - lo.z()) < .22f * kM) {
      continue;
    }
    const auto mid = ground.find((lo.x() + hi.x()) / 2, lo.y(), (lo.z() + hi.z()) / 2, 2.5f * kM);
    if (!mid.floor || !sand(*mid.floor)) {
      if (mid.floor) {
        const s32 id = trees[mid.floor->tree].draws[mid.floor->draw].tree_tex_id;
        others[id >= 0 && (size_t)id < level.textures.size() ? level.textures[id].debug_name : "?"]++;
      }
      continue;
    }
    // where it meets the ground: its triangles' cuts, short lines
    std::vector<std::array<Vec3, 2>> cuts;
    for (const auto& t : stone) {
      float h[3];
      for (int k = 0; k < 3; k++) {
        h[k] = t[k].y() - ground.at(t[k].x(), mid.y, t[k].z(), 2.5f * kM);
      }
      std::array<Vec3, 2> cut;
      int n = 0;
      for (int k = 0; k < 3; k++) {
        const int m = (k + 1) % 3;
        if ((h[k] < 0) != (h[m] < 0) && n < 2) {
          cut[n++] = t[k] + (t[m] - t[k]) * (h[k] / (h[k] - h[m]));
        }
      }
      if (n == 2) {
        cuts.push_back(cut);
      }
    }
    if (cuts.size() < 5) {
      continue;
    }
    Vec3 middle(0, 0, 0);
    for (const auto& cut : cuts) {
      middle += (cut[0] + cut[1]) / (2.f * cuts.size());
    }
    // the outline, as far out as it reaches each way
    const bool big = std::max(hi.x() - lo.x(), hi.z() - lo.z()) > .8f * kM;
    const int kWays = big ? 32 : 12, kRings = big ? 6 : 4;
    std::vector<float> rim(kWays, 0.f);
    for (const auto& cut : cuts) {
      for (int k = 0; k <= 6; k++) {
        const Vec3 p = cut[0] + (cut[1] - cut[0]) * (k / 6.f) - middle;
        const int way = (int)std::floor(std::atan2(p.z(), p.x()) / 6.2831853f * kWays + kWays + .5f) % kWays;
        rim[way] = std::max(rim[way], std::sqrt(p.x() * p.x() + p.z() * p.z()));
      }
    }
    int empty = 0;
    for (float f : rim) {
      empty += f == 0.f;
    }
    if (empty * 2 > kWays) {
      continue;
    }
    while (empty > 0) {
      const auto had = rim;
      for (int i = 0; i < kWays; i++) {
        const float a = had[(i + 1) % kWays], b = had[(i + kWays - 1) % kWays];
        if (had[i] == 0.f && (a > 0 || b > 0)) {
          rim[i] = a > 0 && b > 0 ? (a + b) / 2 : a + b;
          empty--;
        }
      }
    }
    float size = 0;
    for (float f : rim) {
      size += f / kWays;
    }
    struct Spot {
      Heights::Hit hit;
      Vec3 p{0, 0, 0}, n{0, 0, 0};
      float own = 0;  // how much of the heap's normal, against the ground's
      bool ok = false;
    };
    std::vector<Spot> spots(kWays * kRings);
    const float seed = middle.x() * .0013f + middle.z() * .0021f;
    for (int i = 0; i < kWays; i++) {
      const float a = i * 6.2831853f / kWays;
      const float dx = std::cos(a), dz = std::sin(a);
      // (the sand comes from one side, the sea's wind; uneven all round)
      const float lee = dx * .8f + dz * .6f;
      const float uneven = .72f + .22f * std::sin(2 * a + seed) + .16f * std::sin(3 * a + seed * 1.7f) +
                           .10f * std::sin(7 * a + seed * 2.3f);
      const float high = std::clamp(size * (big ? .30f : .42f), .025f * kM, .24f * kM) * uneven * (1.f - .35f * lee);
      const float wide = high * 3.2f * (1.f + 1.1f * std::max(lee, 0.f)) + .03f * kM;
      const float r = rim[i];
      static constexpr float kOut6[6] = {0, 0, .18f, .42f, .72f, 1}, kUp6[6] = {1.1f, 1, .66f, .33f, .09f, 0};
      static constexpr float kOwn6[6] = {1, 1, 1, .85f, .4f, 0};
      static constexpr float kOut4[4] = {0, 0, .42f, 1}, kUp4[4] = {1.1f, 1, .34f, 0}, kOwn4[4] = {1, 1, .8f, 0};
      for (int k = 0; k < kRings; k++) {
        auto& s = spots[i * kRings + k];
        const float out = k == 0 ? r * .72f : r + .01f * kM + wide * (big ? kOut6 : kOut4)[k];
        const float x = middle.x() + dx * out, z = middle.z() + dz * out;
        s.hit = ground.find(x, mid.y, z, 2.5f * kM);
        s.ok = s.hit.floor && sand(*s.hit.floor);
        s.p = Vec3(x, s.hit.y + (k == kRings - 1 ? -.012f * kM : high * (big ? kUp6 : kUp4)[k]), z);
        s.own = (big ? kOwn6 : kOwn4)[k];
      }
    }
    std::vector<std::array<int, 3>> faces;
    for (int i = 0; i < kWays; i++) {
      for (int k = 0; k + 1 < kRings; k++) {
        const int a = i * kRings + k, b = a + 1, c2 = ((i + 1) % kWays) * kRings + k, d = c2 + 1;
        for (const auto& f : {std::array<int, 3>{a, c2, b}, std::array<int, 3>{b, c2, d}}) {
          if (spots[f[0]].ok && spots[f[1]].ok && spots[f[2]].ok) {
            Vec3 n = (spots[f[1]].p - spots[f[0]].p).cross(spots[f[2]].p - spots[f[0]].p);
            n = n.y() < 0 ? n * -1.f : n;
            for (int q : f) {
              spots[q].n += n;
            }
            faces.push_back(f);
          }
        }
      }
    }
    if (faces.empty()) {
      continue;
    }
    // (all in the draw of the ground under its middle: one tree's vertices)
    const auto& home = *mid.floor;
    auto& tree = trees[home.tree];
    TieMix mix{tree.unpacked.vertices, blends[home.tree], true};
    std::vector<u32> ids(spots.size(), UINT32_MAX);
    for (size_t i = 0; i < spots.size(); i++) {
      const auto& s = spots[i];
      if (s.ok && s.hit.floor->tree == home.tree) {
        ids[i] = mix.add(s.hit.floor->t, s.hit.w, s.p, Vec3(0, 1, 0));
        auto& v = tree.unpacked.vertices[ids[i]];
        Vec3 g = TieMix::normal_of(v.nor);
        g = g.y() < 0 ? g * -1.f : g;
        v.nor = TieMix::pack(unit(g * (1 - s.own) + unit(s.n) * s.own), v.nor);
      }
    }
    auto& groups = made[{home.tree, home.draw}];
    groups.resize(tree.draws[home.draw].vis_groups.size());
    for (const auto& f : faces) {
      if (ids[f[0]] == UINT32_MAX || ids[f[1]] == UINT32_MAX || ids[f[2]] == UINT32_MAX) {
        continue;
      }
      for (int q : f) {
        groups[home.group].push_back(ids[q]);
      }
      if (tree.use_strips) {
        groups[home.group].push_back(UINT32_MAX);
      }
      tris++;
    }
    heaps++;
  }
  for (const auto& [key, groups] : made) {
    auto& tree = trees[key[0]];
    auto ours = tree.draws[key[1]];
    const int per_tri = tree.use_strips ? 4 : 3;
    ours.unpacked.idx_of_first_idx_in_full_buffer = (u32)tree.unpacked.indices.size();
    ours.num_triangles = 0;
    for (size_t g = 0; g < groups.size(); g++) {
      ours.vis_groups[g].num_inds = (u32)groups[g].size();
      ours.vis_groups[g].num_tris = (u32)groups[g].size() / per_tri;
      ours.num_triangles += ours.vis_groups[g].num_tris;
      tree.unpacked.indices.insert(tree.unpacked.indices.end(), groups[g].begin(), groups[g].end());
    }
    tree.draws.push_back(std::move(ours));
  }
  for (size_t k = 0; k < trees.size(); k++) {
    blends[k].settle(trees[k].unpacked.vertices);
  }
  lg::info("[enhanced] drifts: {} of {} stones, {} triangles", heaps, stones.size(), tris);
  for (const auto& [name, n] : others) {
    lg::info("[enhanced] drifts: {} stones on {}", n, name);
  }
}

// the point of a triangle nearest to p, as its corners' weights (Ericson, Real-Time Collision Detection)
std::array<float, 3> nearest_on(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c) {
  const Vec3 ab = b - a, ac = c - a, ap = p - a;
  const float d1 = ab.dot(ap), d2 = ac.dot(ap);
  if (d1 <= 0 && d2 <= 0) {
    return {1, 0, 0};
  }
  const Vec3 bp = p - b;
  const float d3 = ab.dot(bp), d4 = ac.dot(bp);
  if (d3 >= 0 && d4 <= d3) {
    return {0, 1, 0};
  }
  const float vc = d1 * d4 - d3 * d2;
  if (vc <= 0 && d1 >= 0 && d3 <= 0) {
    const float v = d1 / std::max(d1 - d3, 1e-9f);
    return {1 - v, v, 0};
  }
  const Vec3 cp = p - c;
  const float d5 = ab.dot(cp), d6 = ac.dot(cp);
  if (d6 >= 0 && d5 <= d6) {
    return {0, 0, 1};
  }
  const float vb = d5 * d2 - d1 * d6;
  if (vb <= 0 && d2 >= 0 && d6 <= 0) {
    const float w = d2 / std::max(d2 - d6, 1e-9f);
    return {1 - w, 0, w};
  }
  const float va = d3 * d6 - d5 * d4;
  if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0) {
    const float w = (d4 - d3) / std::max(d4 - d3 + d5 - d6, 1e-9f);
    return {0, 1 - w, w};
  }
  const float k = 1.f / std::max(va + vb + vc, 1e-9f);
  return {1 - (vb + vc) * k, vb * k, vc * k};
}

/*!
 * The listed protos' copies drawn with our models: each in its copy's place and turn, lit by the baked
 * light of the nearest point of the game's piece, culled with it. The collision stays the game's.
 */
void model_pieces(tfrag3::Level& level, tfrag3::TieTree& tree, Blend& blend, const Config& config,
                  std::vector<Stone>& stones) {
  auto& verts = tree.unpacked.vertices;
  auto& indices = tree.unpacked.indices;
  const auto& packed = tree.packed_vertices;
  std::map<u16, std::pair<std::string, PieceModel>> models;  // by the proto's index
  for (size_t p = 0; p < tree.proto_names.size(); p++) {
    std::string name = tree.proto_names[p];
    if (name.size() > 3 && name.compare(name.size() - 3, 3, ".mb") == 0) {
      name.resize(name.size() - 3);
    }
    const auto it = config.models.find(name);
    PieceModel m;
    if (it != config.models.end() && load_piece(it->second, m)) {
      models[(u16)p] = {name, std::move(m)};
    }
  }
  if (models.empty()) {
    return;
  }
  std::vector<u32> ends;  // the unpacked vertices of each matrix group: up to
  u32 total = 0;
  for (const auto& g : packed.matrix_groups) {
    ends.push_back(total += g.end_vert - g.start_vert);
  }
  auto matrix_of = [&](u32 v) {
    const size_t g = std::upper_bound(ends.begin(), ends.end(), v) - ends.begin();
    return g < ends.size() ? packed.matrix_groups[g].matrix_idx : -1;
  };

  struct Copy {
    std::vector<Tri> tris;
    size_t draw = SIZE_MAX, group = 0;  // its first piece's: drawn there
  };
  std::map<std::pair<u16, int>, Copy> copies;
  std::vector<size_t> start(tree.static_draws.size());
  for (size_t d = 0; d < tree.static_draws.size(); d++) {
    const auto& draw = tree.static_draws[d];
    size_t at = start[d] = draw.unpacked.idx_of_first_idx_in_full_buffer;
    for (size_t g = 0; g < draw.vis_groups.size(); g++) {
      const auto& vis = draw.vis_groups[g];
      if (models.count(vis.tie_proto_idx)) {
        each_tri(&indices[at], vis.num_inds, tree.use_strips, [&](const Tri& t) {
          const int m = matrix_of(t[0]);
          if (m < 0) {
            return;
          }
          auto& c = copies[{vis.tie_proto_idx, m}];
          if (c.draw == SIZE_MAX) {
            c.draw = d;
            c.group = g;
          }
          c.tris.push_back(t);
        });
      }
      at += vis.num_inds;
    }
  }

  // each copy's model, its triangles by the draw they stand by and the texture
  std::map<std::pair<size_t, s32>, std::vector<std::vector<u32>>> made;
  TieMix mix{verts, blend, false};
  std::map<u16, int> count;
  const size_t before = verts.size();
  for (const auto& [key, copy] : copies) {
    const auto& [name, model] = models.at(key.first);
    const auto& mat = packed.matrices[key.second];
    auto axis = [&](int i) { return Vec3(mat[i].x(), mat[i].y(), mat[i].z()); };
    const Vec3 ax = axis(0), ay = axis(1), az = axis(2), at = axis(3);
    const float flip = ax.cross(ay).dot(az) < 0 ? -1.f : 1.f;
    const s32 old_tex = tree.static_draws[copy.draw].tree_tex_id;
    for (const auto& part : model.parts) {
      s32 tex = -1;
      for (size_t i = 0; i < level.textures.size(); i++) {
        if (level.textures[i].debug_name == part.tex &&
            (tex < 0 || (old_tex >= 0 && (size_t)old_tex < level.textures.size() &&
                         level.textures[i].debug_tpage_name == level.textures[old_tex].debug_tpage_name &&
                         level.textures[tex].debug_tpage_name != level.textures[old_tex].debug_tpage_name))) {
          tex = (s32)i;
        }
      }
      if (tex < 0) {  // (or a picture of ours)
        tfrag3::Texture t = level.textures.at(std::max(old_tex, 0));
        t.load_to_pool = false;
        if (load_picture(part.tex, t)) {
          t.debug_name = part.tex;
          tex = (s32)level.textures.size();
          level.textures.push_back(std::move(t));
        } else {
          tex = old_tex;
        }
      }
      const u32 base = (u32)verts.size();
      std::vector<Vec3> world;
      for (size_t i = 0; i < part.pos.size(); i++) {
        const Vec3 &v = part.pos[i], &n = part.nrm[i];
        const Vec3 p = ax * v.x() + ay * v.y() + az * v.z() + at;
        // (normals by the axes' inverse lengths)
        const Vec3 wn = unit(ax * (n.x() / ax.dot(ax)) + ay * (n.y() / ay.dot(ay)) + az * (n.z() / az.dot(az)));
        float best = 1e30f;
        Tri from = copy.tris[0];
        std::array<float, 3> w{1, 0, 0};
        for (const auto& t : copy.tris) {
          const Vec3 a = mix.pos(t[0]), b = mix.pos(t[1]), c = mix.pos(t[2]);
          const auto k = nearest_on(p, a, b, c);
          const Vec3 q = a * k[0] + b * k[1] + c * k[2] - p;
          // (of two faces over a corner, the one that faces the same way)
          const float off = q.dot(q) + 4096.f * 4096.f * 0.04f * (1.f - std::abs(unit((b - a).cross(c - a)).dot(wn)));
          if (off < best) {
            best = off;
            from = t;
            w = k;
          }
        }
        const u32 id = mix.add(from, w, p, wn);
        verts[id].s = part.uv[i][0];
        verts[id].t = part.uv[i][1];
        verts[id].nor = TieMix::pack(wn, 0);
        world.push_back(p);
      }
      if (config.drift.count(name)) {
        add_stones(part, part_middles(part), world, stones);
      }
      auto& groups = made[{copy.draw, tex}];
      groups.resize(tree.static_draws[copy.draw].vis_groups.size());
      auto& out = groups[copy.group];
      for (size_t i = 0; i + 2 < part.indices.size(); i += 3) {
        out.push_back(base + part.indices[i]);
        out.push_back(base + part.indices[flip < 0 ? i + 2 : i + 1]);
        out.push_back(base + part.indices[flip < 0 ? i + 1 : i + 2]);
        if (tree.use_strips) {
          out.push_back(UINT32_MAX);
        }
      }
    }
    count[key.first]++;
  }

  // the game's triangles of them out, ours in draws of their own after each (the categories keep to theirs)
  std::vector<tfrag3::StripDraw> draws;
  std::vector<u32> out, place(tree.static_draws.size() + 1);
  out.reserve(indices.size());
  const int per_tri = tree.use_strips ? 4 : 3;
  for (size_t d = 0; d < tree.static_draws.size(); d++) {
    place[d] = (u32)draws.size();
    auto draw = tree.static_draws[d];
    const auto had = draw.vis_groups;
    size_t at = start[d];
    draw.unpacked.idx_of_first_idx_in_full_buffer = (u32)out.size();
    for (auto& vis : draw.vis_groups) {
      const u32 was = vis.num_inds;
      if (models.count(vis.tie_proto_idx)) {
        const size_t from = out.size();
        const u32 tris = vis.num_tris;
        each_tri(&indices[at], was, tree.use_strips, [&](const Tri& t) {
          if (matrix_of(t[0]) < 0) {
            out.insert(out.end(), t.begin(), t.end());
            if (tree.use_strips) {
              out.push_back(UINT32_MAX);
            }
          }
        });
        vis.num_inds = (u32)(out.size() - from);
        vis.num_tris = vis.num_inds / per_tri;
        draw.num_triangles -= std::min(draw.num_triangles, tris - std::min(tris, vis.num_tris));
      } else {
        out.insert(out.end(), indices.begin() + at, indices.begin() + at + was);
      }
      at += was;
    }
    draws.push_back(std::move(draw));
    for (auto it = made.lower_bound({d, INT32_MIN}); it != made.end() && it->first.first == d; ++it) {
      auto ours = tree.static_draws[d];
      ours.tree_tex_id = it->first.second;
      ours.mode.set_clamp_s_enable(false);  // (our models repeat their textures)
      ours.mode.set_clamp_t_enable(false);
      ours.vis_groups = had;
      ours.unpacked.idx_of_first_idx_in_full_buffer = (u32)out.size();
      ours.num_triangles = 0;
      for (size_t g = 0; g < it->second.size(); g++) {
        const auto& li = it->second[g];
        ours.vis_groups[g].num_inds = (u32)li.size();
        ours.vis_groups[g].num_tris = (u32)li.size() / per_tri;
        ours.num_triangles += ours.vis_groups[g].num_tris;
        out.insert(out.end(), li.begin(), li.end());
      }
      draws.push_back(std::move(ours));
    }
  }
  place.back() = (u32)draws.size();
  for (auto& c : tree.category_draw_indices) {
    c = place[std::min<size_t>(c, place.size() - 1)];
  }
  tree.static_draws = std::move(draws);
  indices = std::move(out);
  for (const auto& [p, n] : count) {
    lg::info("[enhanced] models {}: {} copies", models.at(p).first, n);
  }
  lg::info("[enhanced] models: {} new vertices", verts.size() - before);
}

// the point of the old triangles nearest to p, facing as n does: its triangle and weights
template <typename Pos>
std::pair<Tri, std::array<float, 3>> nearest_of(const std::vector<Tri>& tris, const Vec3& p, const Vec3& n, Pos&& pos) {
  float best = 1e30f;
  std::pair<Tri, std::array<float, 3>> out{tris[0], {1, 0, 0}};
  for (const auto& t : tris) {
    const Vec3 a = pos(t[0]), b = pos(t[1]), c = pos(t[2]);
    const auto k = nearest_on(p, a, b, c);
    const Vec3 q = a * k[0] + b * k[1] + c * k[2] - p;
    const float off = q.dot(q) + 4096.f * 4096.f * 0.04f * (1.f - std::abs(unit((b - a).cross(c - a)).dot(n)));
    if (off < best) {
      best = off;
      out = {t, k};
    }
  }
  return out;
}

/*!
 * The same for the shrubs: a proto's copies, each in its place and turn, colored as the nearest point of
 * the game's piece. (The vegetation's own copies of it stay as they are.)
 */
std::set<u16> model_shrubs(tfrag3::Level& level, tfrag3::ShrubTree& tree, const Config& config,
                           std::vector<Stone>& stones) {
  std::unique_ptr<Heights> ground;  // (only for the protos in "settle")
  std::set<u16> done;  // (protos)
  auto& verts = tree.unpacked.vertices;
  const auto& packed = tree.packed_vertices;
  std::vector<u32> ends;  // the unpacked vertices of each instance group: up to
  u32 total = 0;
  for (const auto& g : packed.instance_groups) {
    ends.push_back(total += g.end_vert - g.start_vert);
  }
  for (size_t p = 0; p < tree.proto_names.size(); p++) {
    std::string name = tree.proto_names[p];
    if (name.size() > 3 && name.compare(name.size() - 3, 3, ".mb") == 0) {
      name.resize(name.size() - 3);
    }
    const auto it = config.models.find(name);
    PieceModel model;
    if (it == config.models.end() || !load_piece(it->second, model)) {
      continue;
    }
    std::map<s32, std::vector<Tri>> copies;  // by matrix
    std::vector<size_t> draws;
    for (size_t d = 0; d < tree.static_draws.size(); d++) {
      const auto& draw = tree.static_draws[d];
      if (draw.proto_idx != p || draw.enh_tier != 0) {
        continue;
      }
      draws.push_back(d);
      each_tri(&tree.indices[draw.first_index_index], draw.num_indices, true, [&](const Tri& t) {
        const size_t g = std::upper_bound(ends.begin(), ends.end(), t[0]) - ends.begin();
        if (g < ends.size()) {
          copies[packed.instance_groups[g].matrix_idx].push_back(t);
        }
      });
    }
    if (copies.empty()) {
      continue;
    }
    done.insert((u16)p);
    const size_t before = verts.size();
    const auto first = tree.static_draws[draws[0]];
    std::vector<tfrag3::ShrubDraw> made;
    for (const auto& part : model.parts) {
      auto draw = first;
      tfrag3::Texture tex = level.textures.at(first.tree_tex_id);
      tex.load_to_pool = false;
      if (load_picture(part.tex, tex)) {
        tex.debug_name = part.tex;
        draw.tree_tex_id = (u32)level.textures.size();
        level.textures.push_back(std::move(tex));
      }
      draw.mode.set_clamp_s_enable(false);
      draw.mode.set_clamp_t_enable(false);
      draw.first_index_index = (u32)tree.indices.size();
      std::vector<Vec3> middles;
      if (config.settle.count(name)) {
        middles = part_middles(part);
        if (!ground) {
          ground = std::make_unique<Heights>(level);
        }
      }
      for (const auto& [m, tris] : copies) {
        const auto& mat = packed.matrices[m];
        auto axis = [&](int i) { return Vec3(mat[i].x(), mat[i].y(), mat[i].z()); };
        const Vec3 ax = axis(0), ay = axis(1), az = axis(2), at = axis(3);
        const u32 base = (u32)verts.size();
        std::vector<Vec3> world;
        for (size_t i = 0; i < part.pos.size(); i++) {
          const Vec3 &v = part.pos[i], &n = part.nrm[i];
          Vec3 q = ax * v.x() + ay * v.y() + az * v.z() + at;
          const Vec3 wn = unit(ax * (n.x() / ax.dot(ax)) + ay * (n.y() / ay.dot(ay)) + az * (n.z() / az.dot(az)));
          const auto [t, w] = nearest_of(tris, q, wn, [&](u32 k) { return Vec3(verts[k].x, verts[k].y, verts[k].z); });
          if (!middles.empty()) {
            const Vec3 foot = ax * middles[i].x() + az * middles[i].z() + at;  // (its place on the model's floor)
            const float h = ground->at(foot.x(), foot.y(), foot.z(), 1.2f * 4096.f);
            q.y() += h - foot.y();
            if (g_game_version == GameVersion::Jak1 && h < -.02f * 4096.f) {
              // (under Jak 1's sea, at height 0: the shallows show the ground alone, and a stone there was a
              // flat pale patch of the game's water)
              q = Vec3(foot.x(), h, foot.z());
            }
          }
          const u32 id = ShrubMix{verts}.add(t, w, q, wn);
          verts[id].s = part.uv[i][0] * 4096.f;  // (shrub.vert's unit)
          verts[id].t = part.uv[i][1] * 4096.f;
          verts[id].pad0 = TieMix::pack(wn, 0);
          world.push_back(q);
        }
        if (!middles.empty() && config.drift.count(name)) {
          add_stones(part, middles, world, stones);
        }
        for (size_t i = 0; i + 2 < part.indices.size(); i += 3) {
          for (int k = 0; k < 3; k++) {
            tree.indices.push_back(base + part.indices[i + k]);
          }
          tree.indices.push_back(UINT32_MAX);
        }
      }
      draw.num_indices = (u32)tree.indices.size() - draw.first_index_index;
      draw.num_triangles = draw.num_indices / 4;
      made.push_back(draw);
    }
    // (ours in the place of the game's first; a list of the same draws, so what counts them by number holds)
    for (size_t k = 0; k < draws.size(); k++) {
      auto& draw = tree.static_draws[draws[k]];
      if (k < made.size()) {
        draw = made[k];
      } else {
        draw.num_indices = draw.num_triangles = 0;
      }
    }
    for (size_t k = draws.size(); k < made.size(); k++) {
      tree.static_draws.push_back(made[k]);
    }
    lg::info("[enhanced] models {}: {} copies, {} new vertices", name, copies.size(), verts.size() - before);
  }
  return done;
}

/*!
 * The same for a moving model: "merc:<model>". A part's material names the game's draw it stands in for by
 * its texture, or "<picture of ours>@<that texture>"; the model's other draws stay. Each vertex moves with
 * the bone of the old draw's nearest point.
 */
void model_mercs(tfrag3::Level& level, const Config& config) {
  auto& md = level.merc_data;
  for (auto& model : level.merc_data.models) {
    const auto it = config.models.find("merc:" + model.name);
    PieceModel ours;
    if (it == config.models.end() || !load_piece(it->second, ours)) {
      continue;
    }
    size_t tris = 0;
    for (const auto& part : ours.parts) {
      const size_t cut = part.tex.find('@');
      const std::string old_name = cut == std::string::npos ? part.tex : part.tex.substr(cut + 1);
      tfrag3::MercDraw* draw = nullptr;
      for (auto& effect : model.effects) {
        for (auto& d : effect.all_draws) {
          if (!draw && !effect.has_mod_draw && d.tree_tex_id >= 0 && (size_t)d.tree_tex_id < level.textures.size() &&
              level.textures[d.tree_tex_id].debug_name == old_name) {
            draw = &d;
          }
        }
      }
      std::vector<Tri> olds;
      if (draw) {
        each_tri(&md.indices[draw->first_index], draw->index_count, !draw->no_strip,
                 [&](const Tri& t) { olds.push_back(t); });
      }
      if (olds.empty()) {
        lg::warn("[enhanced] models {}: no draw with {}", it->first, old_name);
        continue;
      }
      if (cut != std::string::npos) {
        const std::string picture = part.tex.substr(0, cut);
        s32 id = -1;
        for (size_t i = 0; i < level.textures.size(); i++) {
          if (level.textures[i].debug_name == picture) {
            id = (s32)i;
          }
        }
        if (id < 0) {
          tfrag3::Texture tex = level.textures[draw->tree_tex_id];
          tex.load_to_pool = false;
          if (load_picture(picture, tex)) {
            tex.debug_name = picture;
            id = (s32)level.textures.size();
            level.textures.push_back(std::move(tex));
          }
        }
        draw->tree_tex_id = id < 0 ? draw->tree_tex_id : id;
      }
      draw->mode.set_clamp_s_enable(false);
      draw->mode.set_clamp_t_enable(false);
      const u32 base = (u32)md.vertices.size();
      for (size_t i = 0; i < part.pos.size(); i++) {
        const auto [t, w] =
            nearest_of(olds, part.pos[i], part.nrm[i], [&](u32 v) { return md.vertices[v].pos_vec; });
        tfrag3::MercVertex v = md.vertices[t[std::max_element(w.begin(), w.end()) - w.begin()]];
        v.pos_vec = part.pos[i];
        v.normal_vec = part.nrm[i];
        v.st[0] = part.uv[i][0];
        v.st[1] = part.uv[i][1];
        md.vertices.push_back(v);
      }
      // (strips of one triangle: a list in its first draw means a player's model to Merc2)
      draw->no_strip = false;
      draw->first_index = (u32)md.indices.size();
      for (size_t i = 0; i + 2 < part.indices.size(); i += 3) {
        for (int k = 0; k < 3; k++) {
          md.indices.push_back(base + part.indices[i + k]);
        }
        md.indices.push_back(UINT32_MAX);
      }
      draw->index_count = (u32)md.indices.size() - draw->first_index;
      draw->num_triangles = draw->index_count / 4;
      tris += draw->num_triangles;
    }
    lg::info("[enhanced] models {}: {} triangles", it->first, tris);
  }
}

/*!
 * The same for the ground's pieces ("tfrag:<texture>" in models): every triangle with that texture out, a
 * model of them all in, made in the level's own space (meters). Each of its triangles is culled with the
 * game's piece it is nearest to. With balls ([file, [x, y, z, radius], ...], meters): only the triangles
 * that lie in one of them. "tfrag+:<texture>": the game's stay, the model is put over them.
 */
void model_ground(tfrag3::Level& level, tfrag3::TfragTree& tree, Blend& blend, const Config& config) {
  auto& verts = tree.unpacked.vertices;
  auto& indices = tree.unpacked.indices;
  auto texture = [&](s32 id) {
    return id >= 0 && (size_t)id < level.textures.size() ? level.textures[id].debug_name : std::string();
  };
  TieMix mix{verts, blend, false};
  for (const auto& [key, file] : config.models) {
    const bool over = key.rfind("tfrag+:", 0) == 0;
    if (!over && key.rfind("tfrag:", 0) != 0) {
      continue;
    }
    const std::string old_name = key.substr(over ? 7 : 6);
    const auto balls = config.models_at.find(key);
    auto goes = [&](const Vec3& a, const Vec3& b, const Vec3& c) {
      if (balls == config.models_at.end()) {
        return true;
      }
      for (const auto& s : balls->second) {
        const Vec3 at = Vec3(s[0], s[1], s[2]) * 4096.f;
        const float r = s[3] * 4096.f;
        if ((a - at).length() < r && (b - at).length() < r && (c - at).length() < r) {
          return true;
        }
      }
      return false;
    };
    struct Old {
      Tri t;
      Vec3 a, b, c, lo, hi;
      size_t draw, group;
    };
    std::vector<Old> olds;
    for (size_t d = 0; d < tree.draws.size(); d++) {
      const auto& draw = tree.draws[d];
      if (texture(draw.tree_tex_id) != old_name) {
        continue;
      }
      size_t at = draw.unpacked.idx_of_first_idx_in_full_buffer;
      for (size_t g = 0; g < draw.vis_groups.size(); g++) {
        each_tri(&indices[at], draw.vis_groups[g].num_inds, tree.use_strips, [&](const Tri& t) {
          Old o{t, mix.pos(t[0]), mix.pos(t[1]), mix.pos(t[2]), {}, {}, d, g};
          if (!goes(o.a, o.b, o.c)) {
            return;
          }
          for (int i = 0; i < 3; i++) {
            o.lo[i] = std::min({o.a[i], o.b[i], o.c[i]});
            o.hi[i] = std::max({o.a[i], o.b[i], o.c[i]});
          }
          olds.push_back(o);
        });
        at += draw.vis_groups[g].num_inds;
      }
    }
    PieceModel model;
    if (olds.empty() || !load_piece(file, model)) {
      continue;
    }
    // the old triangles near each cell of the level, to look for the nearest there first
    constexpr float kCell = 3 * 4096.f;
    auto cell = [&](float v) { return (int)std::floor(v / kCell); };
    std::map<std::array<int, 3>, std::vector<const Old*>> cells;
    std::vector<const Old*> all;
    for (const auto& o : olds) {
      all.push_back(&o);
      for (int x = cell(o.lo[0] - 4096.f); x <= cell(o.hi[0] + 4096.f); x++) {
        for (int y = cell(o.lo[1] - 4096.f); y <= cell(o.hi[1] + 4096.f); y++) {
          for (int z = cell(o.lo[2] - 4096.f); z <= cell(o.hi[2] + 4096.f); z++) {
            cells[{x, y, z}].push_back(&o);
          }
        }
      }
    }
    const size_t before = verts.size(), had_draws = tree.draws.size();
    size_t tris = 0;
    const int per_tri = tree.use_strips ? 4 : 3;
    for (const auto& part : model.parts) {
      s32 tex = tree.draws[olds[0].draw].tree_tex_id;
      for (size_t i = 0; i < level.textures.size(); i++) {
        if (level.textures[i].debug_name == part.tex) {
          tex = (s32)i;
          break;
        }
      }
      const u32 base = (u32)verts.size();
      std::vector<const Old*> by(part.pos.size());
      for (size_t i = 0; i < part.pos.size(); i++) {
        const Vec3 p = part.pos[i];
        float best = 1e30f;
        std::array<float, 3> w{1, 0, 0};
        const auto near_by = cells.find({cell(p[0]), cell(p[1]), cell(p[2])});
        for (const Old* old : near_by != cells.end() ? near_by->second : all) {
          const Old& o = *old;
          float box = 0;
          for (int k = 0; k < 3; k++) {
            const float out = std::max({o.lo[k] - p[k], p[k] - o.hi[k], 0.f});
            box += out * out;
          }
          if (box >= best) {
            continue;
          }
          const auto k = nearest_on(p, o.a, o.b, o.c);
          const Vec3 q = o.a * k[0] + o.b * k[1] + o.c * k[2] - p;
          const float turn = std::abs(unit((o.b - o.a).cross(o.c - o.a)).dot(part.nrm[i]));
          const float off = q.dot(q) + 4096.f * 4096.f * 0.04f * (1.f - turn);
          if (off < best) {
            best = off;
            by[i] = &o;
            w = k;
          }
        }
        const u32 id = mix.add(by[i]->t, w, p, part.nrm[i]);
        verts[id].s = part.uv[i][0];
        verts[id].t = part.uv[i][1];
        verts[id].nor = TieMix::pack(part.nrm[i], 0);
      }
      std::map<size_t, std::vector<std::vector<u32>>> made;  // by the game's draw, its groups
      for (size_t i = 0; i + 2 < part.indices.size(); i += 3) {
        const Old& o = *by[part.indices[i]];
        auto& groups = made[o.draw];
        groups.resize(tree.draws[o.draw].vis_groups.size());
        for (int k = 0; k < 3; k++) {
          groups[o.group].push_back(base + part.indices[i + k]);
        }
        if (tree.use_strips) {
          groups[o.group].push_back(UINT32_MAX);
        }
      }
      for (const auto& [d, groups] : made) {
        auto ours = tree.draws[d];
        ours.tree_tex_id = tex;
        ours.mode.set_clamp_s_enable(false);  // (our models repeat their textures)
        ours.mode.set_clamp_t_enable(false);
        ours.unpacked.idx_of_first_idx_in_full_buffer = (u32)indices.size();
        ours.num_triangles = 0;
        for (size_t g = 0; g < groups.size(); g++) {
          ours.vis_groups[g].num_inds = (u32)groups[g].size();
          ours.vis_groups[g].num_tris = (u32)groups[g].size() / per_tri;
          ours.num_triangles += ours.vis_groups[g].num_tris;
          indices.insert(indices.end(), groups[g].begin(), groups[g].end());
        }
        tris += ours.num_triangles;
        tree.draws.push_back(std::move(ours));
      }
    }
    // (the game's own: their draws written again without them, the old indices left unused)
    for (size_t d = 0; d < had_draws && !over; d++) {
      auto& draw = tree.draws[d];
      if (texture(draw.tree_tex_id) != old_name) {
        continue;
      }
      size_t at = draw.unpacked.idx_of_first_idx_in_full_buffer;
      draw.unpacked.idx_of_first_idx_in_full_buffer = (u32)indices.size();
      draw.num_triangles = 0;
      for (auto& vis : draw.vis_groups) {
        std::vector<u32> keep;
        each_tri(&indices[at], vis.num_inds, tree.use_strips, [&](const Tri& t) {
          if (!goes(mix.pos(t[0]), mix.pos(t[1]), mix.pos(t[2]))) {
            keep.insert(keep.end(), t.begin(), t.end());
            if (tree.use_strips) {
              keep.push_back(UINT32_MAX);
            }
          }
        });
        at += vis.num_inds;
        vis.num_inds = (u32)keep.size();
        vis.num_tris = (u32)keep.size() / per_tri;
        draw.num_triangles += vis.num_tris;
        indices.insert(indices.end(), keep.begin(), keep.end());
      }
    }
    lg::info("[enhanced] models {}: {} triangles into {}, {} new vertices", key, olds.size(), tris,
             verts.size() - before);
  }
}

const Rules kNoRules;

constexpr u32 kTileOneIn = 6;  // a texture's other pictures: on one in so many of its whole tiles

bool load_picture(const std::string& file, tfrag3::Texture& tex) {
  const auto path = file_util::get_jak_project_dir() / "custom_assets" /
                    game_version_names[g_game_version] / "textures" / (file + ".jpg");
  int w = 0, h = 0, n = 0;
  u8* px = stbi_load(path.string().c_str(), &w, &h, &n, 4);
  if (!px) {
    lg::warn("[enhanced] textures: can't read {}", path.string());
    return false;
  }
  tex.w = w;
  tex.h = h;
  tex.data.resize((size_t)w * h);
  std::memcpy(tex.data.data(), px, tex.data.size() * 4);
  for (u32& p : tex.data) {
    p = (p & 0xffffffu) | 0x80000000u;  // (the game's opaque alpha)
  }
  stbi_image_free(px);
  tex.enh_picture = file;
  return true;
}

/*!
 * Our pictures in place of the listed textures. The ones after the first go on whole tiles (a square of
 * the texture's repeat) of the ground and walls picked by where they are, so that what they show (fallen
 * plaster) isn't on every one: a tile's triangles are those joined to each other in the same square of
 * the texture's coordinates.
 */
void swap_textures(tfrag3::Level& level, const Config& config) {
  const size_t had = level.textures.size();
  for (const auto& [name, pictures] : config.textures) {
    const auto& files = pictures.files;
    std::vector<s32> others;
    std::vector<bool> ours(had, false);
    bool any = false;
    for (size_t i = 0; i < had; i++) {
      if (level.textures[i].debug_name != name || files.empty() || !load_picture(files[0], level.textures[i])) {
        continue;
      }
      ours[i] = any = true;
      for (size_t f = 1; f < files.size() && others.size() + 1 < files.size(); f++) {
        tfrag3::Texture t = level.textures[i];
        t.load_to_pool = false;
        if (load_picture(files[f], t)) {
          others.push_back((s32)level.textures.size());
          level.textures.push_back(std::move(t));
        }
      }
    }
    if (any && pictures.world > 0) {
      // (the game turns and mirrors each of its tiles: their rims are seen as straight lines)
      const float k = 1.f / (pictures.world * 4096.f);
      size_t moved = 0;
      for (auto& tree : level.tfrag_trees[0]) {
        auto& verts = tree.unpacked.vertices;
        std::unordered_map<u32, u32> copy;
        for (auto& draw : tree.draws) {
          if (draw.tree_tex_id < 0 || (size_t)draw.tree_tex_id >= had || !ours[draw.tree_tex_id]) {
            continue;
          }
          size_t n = 0;
          for (const auto& vis : draw.vis_groups) {
            n += vis.num_inds;
          }
          for (size_t i = 0; i < n; i++) {
            u32& v = tree.unpacked.indices[draw.unpacked.idx_of_first_idx_in_full_buffer + i];
            if (v == UINT32_MAX) {
              continue;
            }
            const auto [it, fresh] = copy.emplace(v, (u32)verts.size());
            if (fresh) {
              auto p = verts[v];
              p.s = p.x * k;
              p.t = p.z * k;
              verts.push_back(p);
            }
            v = it->second;
          }
        }
        moved += copy.size();
      }
      lg::info("[enhanced] textures {}: laid over the ground, {} vertices", name, moved);
    }
    if (!any || others.empty()) {
      continue;
    }
    int tiles = 0, dressed = 0;
    for (auto& tree : level.tfrag_trees[0]) {
      auto& verts = tree.unpacked.vertices;
      auto& indices = tree.unpacked.indices;
      std::vector<Tri> tris;
      std::map<Tri, int> id_of;
      auto sorted = [](Tri t) {
        std::sort(t.begin(), t.end());
        return t;
      };
      auto each = [&](auto&& fn) {
        const size_t draws = tree.draws.size();
        for (size_t d = 0; d < draws; d++) {
          const s32 id = tree.draws[d].tree_tex_id;
          if (id >= 0 && (size_t)id < had && ours[id]) {
            fn(d);
          }
        }
      };
      each([&](size_t d) {
        size_t at = tree.draws[d].unpacked.idx_of_first_idx_in_full_buffer;
        for (const auto& vis : tree.draws[d].vis_groups) {
          each_tri(&indices[at], vis.num_inds, tree.use_strips, [&](const Tri& t) {
            if (id_of.emplace(sorted(t), (int)tris.size()).second) {
              tris.push_back(t);
            }
          });
          at += vis.num_inds;
        }
      });
      if (tris.empty()) {
        continue;
      }
      // joined over a shared corner (place and texture square alike)
      std::vector<int> up(tris.size());
      auto root = [&](int i) {
        while (up[i] != i) {
          i = up[i] = up[up[i]];
        }
        return i;
      };
      std::vector<bool> whole(tris.size(), true);
      std::map<std::array<int, 5>, int> corner;
      for (size_t i = 0; i < tris.size(); i++) {
        up[i] = (int)i;
        float cs = 0, ct = 0;
        for (u32 v : tris[i]) {
          cs += verts[v].s / 3.f;
          ct += verts[v].t / 3.f;
        }
        const int cell_s = (int)std::floor(cs), cell_t = (int)std::floor(ct);
        for (u32 v : tris[i]) {
          const auto& p = verts[v];
          if (p.s < cell_s - 0.03f || p.s > cell_s + 1.03f || p.t < cell_t - 0.03f || p.t > cell_t + 1.03f) {
            whole[i] = false;
          }
          const auto it = corner.emplace(std::array<int, 5>{(int)std::lround(p.x / 64.f), (int)std::lround(p.y / 64.f),
                                                            (int)std::lround(p.z / 64.f), cell_s, cell_t},
                                         (int)i).first;
          up[root((int)i)] = root(it->second);
        }
      }
      struct Tile {
        double uv = 0, area = 0, x = 0, y = 0, z = 0;
        bool whole = true;
        int picture = -1;
      };
      std::map<int, Tile> tile;
      for (size_t i = 0; i < tris.size(); i++) {
        const auto &a = verts[tris[i][0]], &b = verts[tris[i][1]], &c = verts[tris[i][2]];
        auto& t = tile[root((int)i)];
        const double uv = std::abs((b.s - a.s) * (c.t - a.t) - (c.s - a.s) * (b.t - a.t)) * 0.5;
        t.uv += uv;
        t.area += Vec3(b.x - a.x, b.y - a.y, b.z - a.z).cross(Vec3(c.x - a.x, c.y - a.y, c.z - a.z)).length() * 0.5 /
                  (4096. * 4096.);
        t.x += uv * (a.x + b.x + c.x) / 3.;
        t.y += uv * (a.y + b.y + c.y) / 3.;
        t.z += uv * (a.z + b.z + c.z) / 3.;
        t.whole = t.whole && whole[i];
      }
      for (auto& [r, t] : tile) {
        tiles++;
        if (!t.whole || t.uv < 0.9 || t.uv > 1.1 || t.area < 1.5) {
          continue;
        }
        const u32 h = (u32)((int)std::lround(t.x / t.uv / 2048.) * 73856093) ^
                      (u32)((int)std::lround(t.y / t.uv / 2048.) * 19349663) ^
                      (u32)((int)std::lround(t.z / t.uv / 2048.) * 83492791);
        const u32 m = (h ^ (h >> 13)) * 0x5bd1e995u, k = m ^ (m >> 15);
        if (k % kTileOneIn == 0) {
          t.picture = (int)((k / kTileOneIn) % others.size());
          dressed++;
        }
      }
      // those tiles' triangles out of their draws and into new ones
      std::vector<tfrag3::StripDraw> made;
      each([&](size_t d) {
        std::vector<std::vector<u32>> rest(tree.draws[d].vis_groups.size());
        std::vector<std::vector<std::vector<u32>>> take(others.size(), rest);
        bool some = false;
        size_t at = tree.draws[d].unpacked.idx_of_first_idx_in_full_buffer;
        for (size_t g = 0; g < rest.size(); g++) {
          const u32 num = tree.draws[d].vis_groups[g].num_inds;
          each_tri(&indices[at], num, tree.use_strips, [&](const Tri& t) {
            const int pic = tile.at(root(id_of.at(sorted(t)))).picture;
            auto& out = pic < 0 ? rest[g] : take[pic][g];
            some = some || pic >= 0;
            out.insert(out.end(), t.begin(), t.end());
            if (tree.use_strips) {
              out.push_back(UINT32_MAX);
            }
          });
          at += num;
        }
        if (!some) {
          return;
        }
        auto put = [&](tfrag3::StripDraw& draw, const std::vector<std::vector<u32>>& groups) {
          draw.unpacked.idx_of_first_idx_in_full_buffer = indices.size();
          draw.num_triangles = 0;
          for (size_t g = 0; g < groups.size(); g++) {
            draw.vis_groups[g].num_inds = groups[g].size();
            draw.vis_groups[g].num_tris = groups[g].size() / (tree.use_strips ? 4 : 3);
            draw.num_triangles += draw.vis_groups[g].num_tris;
            indices.insert(indices.end(), groups[g].begin(), groups[g].end());
          }
        };
        for (size_t p = 0; p < others.size(); p++) {
          tfrag3::StripDraw draw = tree.draws[d];
          draw.tree_tex_id = others[p];
          put(draw, take[p]);
          if (draw.num_triangles) {
            made.push_back(std::move(draw));
          }
        }
        put(tree.draws[d], rest);
      });
      tree.draws.insert(tree.draws.end(), made.begin(), made.end());
    }
    lg::info("[enhanced] textures {}: {} tiles, {} with another picture", name, tiles, dressed);
  }
}

struct Count {
  size_t from = 0, to = 0, verts = 0;
  int coarse = 0;  // the most two light colors made one differ
};

/*!
 * TIE's and tfrag's draws (strips grouped by visibility): the listed groups' triangles split, the
 * index buffer written again. surface_of: which surface a draw's group belongs to (null: as it is).
 */
template <typename F>
void round_strips(std::vector<tfrag3::StripDraw>& draws,
                  std::vector<u32>& indices,
                  std::vector<tfrag3::PreloadedVertex>& verts,
                  Blend& blend,
                  bool strips,
                  F&& surface_of,
                  Count& count) {
  std::map<std::string, Surface> surfaces;
  auto each_group = [&](auto&& fn) {
    for (size_t d = 0; d < draws.size(); d++) {
      size_t at = draws[d].unpacked.idx_of_first_idx_in_full_buffer;
      for (auto& vis : draws[d].vis_groups) {
        const u32 was = vis.num_inds;  // (fn may write the group's new length)
        fn(d, vis, at);
        at += was;
      }
    }
  };
  bool any = false;
  each_group([&](size_t d, tfrag3::StripDraw::VisGroup& vis, size_t at) {
    std::string key;
    bool own = false;
    const Rule* rule = surface_of(d, vis, &key, &own);
    if (!rule) {
      return;
    }
    any = true;
    auto& s = surfaces[key];
    s.rule = *rule;
    each_tri(&indices[at], vis.num_inds, strips, [&](const Tri& t) { s.add(t); });
  });
  if (!any) {
    return;
  }
  const size_t verts_before = verts.size();
  TieMix mix{verts, blend, false};
  for (auto& [key, s] : surfaces) {
    s.build(mix);
    count.from += s.tris.size();
  }
  std::vector<u32> out;
  out.reserve(indices.size() * 2);
  size_t last = SIZE_MAX;
  std::vector<u32> first(draws.size(), 0);
  each_group([&](size_t d, tfrag3::StripDraw::VisGroup& vis, size_t at) {
    if (d != last) {
      first[d] = out.size();
      last = d;
    }
    std::string key;
    bool own = false;
    const size_t start = out.size();
    if (surface_of(d, vis, &key, &own)) {
      mix.own_normal = own;
      const u32 made = surfaces[key].emit(&indices[at], vis.num_inds, strips, mix, out);
      draws[d].num_triangles += made - std::min(vis.num_tris, made);
      count.to += made;
      vis.num_tris = made;
    } else {
      out.insert(out.end(), indices.begin() + at, indices.begin() + at + vis.num_inds);
    }
    vis.num_inds = out.size() - start;
  });
  for (size_t d = 0; d < draws.size(); d++) {
    draws[d].unpacked.idx_of_first_idx_in_full_buffer = first[d];
  }
  indices = std::move(out);
  count.verts += verts.size() - verts_before;
}
}  // namespace

bool enhanced_piece_modeled(std::string proto) {
  static const auto models = load_config().models;
  const char* env = std::getenv("JAK_ENHANCED_ROUNDED");
  if (env && env[0] == '0') {
    return false;
  }
  if (proto.size() > 3 && proto.compare(proto.size() - 3, 3, ".mb") == 0) {
    proto.resize(proto.size() - 3);
  }
  return models.count(proto) != 0;
}

void enhanced_round_level(tfrag3::Level& level, const std::string& name) {
  const char* env = std::getenv("JAK_ENHANCED_ROUNDED");
  if (env && env[0] == '0') {
    return;
  }
  const auto t0 = std::chrono::steady_clock::now();
  const Config config = load_config();
  swap_textures(level, config);
  if (config.protos.empty() && config.wind.empty() && config.tfrag.empty() && config.leaves.empty()) {
    return;
  }
  Count count;
  auto texture = [&](s32 id) {
    return id >= 0 && (size_t)id < level.textures.size() ? level.textures[id].debug_name : std::string();
  };

  std::vector<Stone> stones;
  model_mercs(level, config);
  for (auto& tree : level.tie_trees[0]) {
    Blend blend{tree.colors, {}};
    const s32 first_model = (s32)level.textures.size();
    std::vector<bool> modeled;
    for (const auto& n : tree.proto_names) {
      modeled.push_back(config.models.count(n) ||
                        (n.size() > 3 && config.models.count(n.substr(0, n.size() - 3))));
    }
    for (const auto& [tex, file] : config.leaves) {
      model_leaves(level, tree, blend, tex, file, modeled);
    }
    model_pieces(level, tree, blend, config, stones);
    round_strips(
        tree.static_draws, tree.unpacked.indices, tree.unpacked.vertices, blend, tree.use_strips,
        [&](size_t d, const tfrag3::StripDraw::VisGroup& vis, std::string* key, bool* own) {
          // (a leaf's model, model_leaves', is round already)
          const s32 id = tree.static_draws[d].tree_tex_id;
          const Rule* r = vis.tie_proto_idx < tree.proto_names.size() &&
                                  (id < first_model || first_model == (s32)level.textures.size())
                              ? find(modeled[vis.tie_proto_idx] ? kNoRules : config.protos,
                                     tree.proto_names[vis.tie_proto_idx])
                              : nullptr;
          if (r) {
            *key = tree.proto_names[vis.tie_proto_idx];
            *own = d >= tree.category_draw_indices[(int)tfrag3::TieCategory::NORMAL_ENVMAP];
          }
          return r;
        },
        count);
    // the game's wind ties: the pieces in their own space, one stream a draw, grouped by instance
    // (every copy the same triangles, so split once)
    Surface s;
    TieMix mix{tree.unpacked.vertices, blend, false};
    const size_t before = tree.unpacked.vertices.size();
    for (auto& draw : tree.instanced_wind_draws) {
      if (const Rule* r = find(config.wind, texture(draw.tree_tex_id))) {
        s.rule = *r;
        each_tri(draw.vertex_index_stream.data(), draw.vertex_index_stream.size(), tree.use_strips,
                 [&](const Tri& t) { s.add(t); });
      }
    }
    if (!s.tris.empty()) {
      s.build(mix);
      count.from += s.tris.size();
      for (auto& draw : tree.instanced_wind_draws) {
        if (!find(config.wind, texture(draw.tree_tex_id))) {
          continue;
        }
        std::vector<u32> out;
        size_t at = 0;
        draw.num_triangles = 0;
        for (auto& g : draw.instance_groups) {
          const size_t start = out.size();
          draw.num_triangles +=
              s.emit(&draw.vertex_index_stream[at], g.num, tree.use_strips, mix, out);
          at += g.num;
          g.num = out.size() - start;
        }
        count.to += draw.num_triangles;
        draw.vertex_index_stream = std::move(out);
      }
      count.verts += tree.unpacked.vertices.size() - before;
    }
    blend.settle(tree.unpacked.vertices);
    count.coarse = std::max(count.coarse, blend.spread);
  }

  if (!config.tfrag.empty() || !config.models.empty()) {
    for (auto& tree : level.tfrag_trees[0]) {
      Blend blend{tree.colors, {}};
      const size_t game_draws = tree.draws.size();  // (our models' come after: round already)
      model_ground(level, tree, blend, config);
      round_strips(
          tree.draws, tree.unpacked.indices, tree.unpacked.vertices, blend, tree.use_strips,
          [&](size_t d, const tfrag3::StripDraw::VisGroup&, std::string* key, bool* own) {
            const Rule* r =
                d < game_draws ? find(config.tfrag, texture(tree.draws[d].tree_tex_id)) : nullptr;
            *key = "tfrag";
            *own = false;
            return r;
          },
          count);
      blend.settle(tree.unpacked.vertices);
      count.coarse = std::max(count.coarse, blend.spread);
    }
  }

  for (auto& tree : level.shrub_trees) {
    const auto modeled = model_shrubs(level, tree, config, stones);
    std::map<u16, Surface> surfaces;
    for (const auto& draw : tree.static_draws) {
      const Rule* r = draw.proto_idx < tree.proto_names.size() && !modeled.count(draw.proto_idx)
                          ? find(config.protos, tree.proto_names[draw.proto_idx])
                          : nullptr;
      // (the vegetation's own copies are moved about later, by their vertices: left as they are)
      if (r && draw.enh_tier == 0) {
        auto& s = surfaces[draw.proto_idx];
        s.rule = *r;
        each_tri(&tree.indices[draw.first_index_index], draw.num_indices, true,
                 [&](const Tri& t) { s.add(t); });
      }
    }
    if (surfaces.empty()) {
      continue;
    }
    ShrubMix mix{tree.unpacked.vertices};
    const size_t before = tree.unpacked.vertices.size();
    for (auto& [p, s] : surfaces) {
      s.build(mix);
      count.from += s.tris.size();
    }
    for (auto& draw : tree.static_draws) {
      auto it = surfaces.find(draw.proto_idx);
      if (it == surfaces.end() || draw.enh_tier != 0) {
        continue;
      }
      std::vector<u32> out;
      draw.num_triangles =
          it->second.emit(&tree.indices[draw.first_index_index], draw.num_indices, true, mix, out);
      count.to += draw.num_triangles;
      draw.first_index_index = tree.indices.size();
      draw.num_indices = out.size();
      tree.indices.insert(tree.indices.end(), out.begin(), out.end());
    }
    count.verts += tree.unpacked.vertices.size() - before;
  }

  sand_drifts(level, stones, config);

  if (count.to) {
    lg::info("[enhanced] rounded {}: {} triangles into {}, {} new vertices ({} MB), light within {}/255, {} ms",
             name, count.from, count.to, count.verts, count.verts * 32 / 1048576, count.coarse,
             std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
                 .count());
  }
}
