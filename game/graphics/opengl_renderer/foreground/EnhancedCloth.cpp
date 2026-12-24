#include "EnhancedCloth.h"

#include <cmath>
#include <cstring>
#include <unordered_map>

#include "game/graphics/opengl_renderer/EnhancedPost.h"

namespace {
struct LightList {
  u64 frame = UINT64_MAX;
  std::vector<EnhancedCharLight> lights;
};
LightList g_now, g_last;

math::Vector3f to_world(const math::Vector3f& v) {
  const auto& r = g_enhanced_camera.rot;  // (view[col] = sum over row of world[row] * rot[row][col])
  math::Vector3f out;
  for (int row = 0; row < 3; row++) {
    out[row] = r[row][0] * v[0] + r[row][1] * v[1] + r[row][2] * v[2];
  }
  return out;
}

struct Key {
  u32 v[3];
  bool operator==(const Key& o) const { return v[0] == o.v[0] && v[1] == o.v[1] && v[2] == o.v[2]; }
};
struct KeyHash {
  size_t operator()(const Key& k) const {
    return (k.v[0] * 73856093u) ^ (k.v[1] * 19349663u) ^ (k.v[2] * 83492791u);
  }
};

u32 pack_normal(const math::Vector3f& n) {
  u32 out = 0;
  for (int i = 0; i < 3; i++) {
    const int q = (int)std::lround(std::min(std::max(n[i], -1.f), 1.f) * 511.f);
    out |= ((u32)q & 0x3ff) << (10 * i);
  }
  return out;
}
}  // namespace

void enhanced_char_light_add(u64 frame,
                             const math::Vector3f& view_pos,
                             const math::Vector3f& view_key_dir,
                             const math::Vector3f& key_color,
                             const math::Vector3f& ambient,
                             bool dry) {
  if (!g_enhanced_camera.valid) {
    return;
  }
  if (g_now.frame != frame) {
    std::swap(g_now, g_last);
    g_now.frame = frame;
    g_now.lights.clear();
  }
  if (g_now.lights.size() >= 256) {
    return;
  }
  const auto& t = g_enhanced_camera.trans;
  g_now.lights.push_back({to_world(view_pos) + math::Vector3f(t[0], t[1], t[2]),
                          to_world(view_key_dir), key_color, ambient, dry});
}

const EnhancedCharLight* enhanced_char_light_near(u64 frame, const math::Vector3f& pos) {
  const EnhancedCharLight* best = nullptr;
  float best_d = 6.f * 4096.f;
  // (the last frame's too: a cloth drawn ahead of its wearer's bucket)
  for (const auto* list : {&g_now, &g_last}) {
    if (list->frame == UINT64_MAX || list->frame + 1 < frame) {
      continue;
    }
    for (const auto& l : list->lights) {
      const float d = (l.pos - pos).length();
      if (d < best_d) {
        best_d = d;
        best = &l;
      }
    }
    if (best) {
      break;
    }
  }
  return best;
}

math::Vector3f enhanced_strip_normals(const u32* indices,
                                      u32 count,
                                      const u8* xyz,
                                      u8* packed,
                                      size_t stride) {
  // (by position: neighbouring rows are strips of their own and repeat the vertices they share)
  static std::unordered_map<Key, math::Vector3f, KeyHash> sum;
  sum.clear();
  auto at = [&](u32 i) {
    math::Vector3f p;
    std::memcpy(p.data(), xyz + i * stride, 12);
    return p;
  };
  auto key = [&](u32 i) {
    Key k;
    std::memcpy(k.v, xyz + i * stride, 12);
    return k;
  };

  struct Tri {
    u32 v[3];
    math::Vector3f n;
  };
  static std::vector<Tri> run;
  run.clear();
  // a run of triangles sharing edges keeps one side by the strip's own rule (every other one turned);
  // the next run is put on the side its neighbours already have
  auto flush = [&]() {
    float agree = 0.f;
    for (const auto& t : run) {
      for (u32 v : t.v) {
        const auto it = sum.find(key(v));
        if (it != sum.end()) {
          agree += it->second.dot(t.n);
        }
      }
    }
    for (const auto& t : run) {
      for (u32 v : t.v) {
        auto it = sum.try_emplace(key(v), math::Vector3f(0.f, 0.f, 0.f)).first;
        it->second += agree < 0.f ? t.n * -1.f : t.n;
      }
    }
    run.clear();
  };

  math::Vector3f center(0.f, 0.f, 0.f);
  u32 n_center = 0;
  u32 len = 0;
  for (u32 i = 0; i < count; i++) {
    if (indices[i] == UINT32_MAX) {
      flush();
      len = 0;
      continue;
    }
    center += at(indices[i]);
    n_center++;
    if (++len < 3) {
      continue;
    }
    const u32 a = indices[i - 2], b = indices[i - 1], c = indices[i];
    math::Vector3f n = (at(b) - at(a)).cross(at(c) - at(a));  // (its length: twice the area)
    if (n.length() < 1e-3f) {
      flush();  // (a degenerate one joins two rows: the side starts over)
      continue;
    }
    run.push_back({{a, b, c}, (len & 1) ? n : n * -1.f});
  }
  flush();

  for (u32 i = 0; i < count; i++) {
    if (indices[i] == UINT32_MAX) {
      continue;
    }
    u32 out = 0;
    const auto it = sum.find(key(indices[i]));
    if (it != sum.end()) {
      const float l = it->second.length();
      if (l > 1e-3f) {
        out = pack_normal(it->second * (1.f / l));
      }
    }
    std::memcpy(packed + indices[i] * stride, &out, 4);
  }
  return n_center ? center * (1.f / n_center) : center;
}
