#include "EnhancedGlowLights.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>

#include "common/custom_data/Tfrag3Data.h"
#include "common/log/log.h"

#include "game/graphics/opengl_renderer/loader/common.h"

namespace {

constexpr float kM = 4096.f;

// A glowing texture: its name (a part of it), what kind of glow, how strong its light, how far
// it reaches, how wide a cell gathers its triangles, how far above the surface the light sits,
// and its color (r < 0: from the texture's bright texels).
struct GlowTex {
  int game;          // 0 Jak 1, 1 Jak II, 2 Jak 3, -1 all
  const char* name;  // a part of the texture's name
  EnhancedGlowKind kind;
  float strength;
  float radius_m;
  float cell_m;
  float lift_m;
  float r = -1.f, g = 0.f, b = 0.f;
};

// (names found with JAK_ENHANCED_GLOW_DUMP=1; textures with any of kNever in their name never
// glow: the env maps, the lamps' wooden posts)
const char* const kNever[] = {"environment", "wood", "pole", "-top"};

// clang-format off
const GlowTex kTable[] = {
    // Jak 1 (lavatube's textures are all "lava-...": the lava itself by its full name, "=")
    {0, "=lava-floor",                  kGlowLava, 1.0f, 9.f, 7.f, 1.2f, 1.f, 0.42f, 0.12f},
    {0, "=lava-floor-deadly",           kGlowLava, 1.0f, 9.f, 7.f, 1.2f, 1.f, 0.42f, 0.12f},
    {0, "=lava-ground-hot",             kGlowLava, 0.7f, 7.f, 5.f, 0.8f, 1.f, 0.42f, 0.12f},
    {0, "=lava-ground-hot-blend",       kGlowLava, 0.6f, 7.f, 5.f, 0.8f, 1.f, 0.42f, 0.12f},
    {0, "=lava-ground-hot-trim",        kGlowLava, 0.5f, 6.f, 4.f, 0.6f, 1.f, 0.42f, 0.12f},
    {0, "=lava-ground-floor-blend",     kGlowLava, 0.6f, 7.f, 5.f, 0.8f, 1.f, 0.42f, 0.12f},
    {0, "=lava-bottom-structure-blend", kGlowLava, 0.4f, 7.f, 7.f, 0.8f, 1.f, 0.42f, 0.12f},
    {0, "=lava-vent-fire",              kGlowLava, 0.6f, 6.f, 3.f, 0.6f},
    {0, "=lava-green",                  kGlowEco,  0.4f, 5.f, 2.f, 0.4f},
    {0, "vil3-lava-bottom",             kGlowLava, 1.0f, 9.f, 7.f, 1.2f, 1.f, 0.42f, 0.12f},
    {0, "lava-bottom",                  kGlowLava, 1.0f, 9.f, 7.f, 1.2f, 1.f, 0.42f, 0.12f},
    {0, "crystal",                      kGlowCrystal, 0.7f, 6.f, 3.f, 0.6f},
    {0, "eco-valve-inside",             kGlowEco,  0.6f, 5.f, 2.f, 0.4f},
    {0, "bluelight",                    kGlowEco,  0.5f, 5.f, 2.f, 0.4f},
    {0, "=vil-lamp",                    kGlowLamp, 0.6f, 6.f, 2.f, 0.3f},
    {0, "=bch-lamp",                    kGlowLamp, 0.6f, 6.f, 2.f, 0.3f},
    {0, "vil3-lamp-",                   kGlowLamp, 0.6f, 6.f, 2.f, 0.3f},
    // Jak II and 3: Haven's lamp textures (ctyport, ctywide, the Hip Hog)
    {-1, "city-bluelight",    kGlowLamp, 0.5f, 5.f, 2.5f, 0.3f},
    {-1, "city-redlight",     kGlowLamp, 0.4f, 4.f, 2.5f, 0.3f},
    {-1, "city-greenlight",   kGlowLamp, 0.4f, 4.f, 2.5f, 0.3f},
    {-1, "city-yellowlight",  kGlowLamp, 0.5f, 5.f, 2.5f, 0.3f},
    {-1, "light-blue",        kGlowLamp, 0.4f, 4.f, 2.5f, 0.3f},
    {-1, "litwindow",         kGlowNeon, 0.35f, 5.f, 3.f, 0.4f},
    {-1, "=hip-tbluelit01",   kGlowNeon, 0.45f, 4.f, 2.f, 0.3f},
    {-1, "=hip-tboothlight01", kGlowNeon, 0.45f, 4.f, 2.f, 0.3f},
    {-1, "=hip-tredlight01",  kGlowNeon, 0.45f, 4.f, 2.f, 0.3f},
    {-1, "=hip-tamblit01",    kGlowNeon, 0.45f, 4.f, 2.f, 0.3f},
    {-1, "=hip-tredlite01",   kGlowNeon, 0.45f, 4.f, 2.f, 0.3f},
    {-1, "=hip-tgreenlite01", kGlowNeon, 0.45f, 4.f, 2.f, 0.3f},
    {-1, "=hip-blue-light",   kGlowNeon, 0.45f, 4.f, 2.f, 0.3f},
    // lava (Jak II's and Jak 3's level textures keep "lava" for the lava itself)
    {1, "lava",              kGlowLava,    1.0f, 9.f, 7.f, 1.2f, 1.f, 0.42f, 0.12f},
    {2, "lava",              kGlowLava,    1.0f, 9.f, 7.f, 1.2f, 1.f, 0.42f, 0.12f},
};
// clang-format on

float luma_of(u32 px) {
  return (0.3f * (px & 0xff) + 0.59f * ((px >> 8) & 0xff) + 0.11f * ((px >> 16) & 0xff)) / 255.f;
}

// The texture's color where it is brightest (the top quarter of its texels by luma), at full value
// (max channel 1); `hot` the share of its texels near white.
bool bright_color(const tfrag3::Texture& tex, float* out, float* hot, float* mean) {
  if (tex.data.empty()) {
    return false;
  }
  std::vector<float> l(tex.data.size());
  for (size_t i = 0; i < tex.data.size(); i++) {
    l[i] = luma_of(tex.data[i]);
  }
  std::vector<float> sorted = l;
  const size_t q = sorted.size() * 3 / 4;
  std::nth_element(sorted.begin(), sorted.begin() + q, sorted.end());
  const float thr = sorted[q];
  double acc[3] = {0, 0, 0}, sum = 0;
  size_t n_hot = 0;
  for (size_t i = 0; i < tex.data.size(); i++) {
    sum += l[i];
    n_hot += l[i] > 0.85f;
    if (l[i] < thr) {
      continue;
    }
    const u32 px = tex.data[i];
    acc[0] += px & 0xff;
    acc[1] += (px >> 8) & 0xff;
    acc[2] += (px >> 16) & 0xff;
  }
  const double peak = std::max(acc[0], std::max(acc[1], acc[2]));
  if (peak <= 0) {
    return false;
  }
  for (int k = 0; k < 3; k++) {
    out[k] = (float)(acc[k] / peak);
  }
  *hot = (float)n_hot / (float)tex.data.size();
  *mean = (float)(sum / tex.data.size());
  return true;
}

struct Cell {
  double area = 0;  // game units squared
  double p[3] = {0, 0, 0};
  double n[3] = {0, 0, 0};
  int entry = 0;
  int tex = 0;
};

std::string lower(std::string s) {
  for (auto& c : s) {
    c = (char)std::tolower((unsigned char)c);
  }
  return s;
}

}  // namespace

std::vector<EnhancedGlowSource> enhanced_glow_scan(const LevelData* lev, int game) {
  std::vector<EnhancedGlowSource> out;
  if (!lev || !lev->level) {
    return out;
  }
  const auto& L = *lev->level;
  static const bool dump = [] {
    const char* e = std::getenv("JAK_ENHANCED_GLOW_DUMP");
    return e && *e && *e != '0';
  }();
  // each texture: its table entry (-1: none)
  std::vector<int> entry(L.textures.size(), -1);
  for (size_t t = 0; t < L.textures.size(); t++) {
    const std::string n = lower(L.textures[t].debug_name);
    if (std::any_of(std::begin(kNever), std::end(kNever),
                    [&](const char* x) { return n.find(x) != std::string::npos; })) {
      continue;
    }
    for (size_t e = 0; e < std::size(kTable); e++) {
      const char* pat = kTable[e].name;
      const bool hit = pat[0] == '=' ? n == pat + 1 : n.find(pat) != std::string::npos;
      if ((kTable[e].game < 0 || kTable[e].game == game) && hit) {
        entry[t] = (int)e;
        break;
      }
    }
  }
  std::vector<u32> tris(L.textures.size(), 0);
  std::unordered_map<u64, Cell> cells;
  auto add_tris = [&](const std::vector<tfrag3::StripDraw>& draws, const std::vector<u32>& is,
                      const std::vector<tfrag3::PreloadedVertex>& vs, bool strips) {
    for (size_t k = 0; k < draws.size(); k++) {
      const auto& d = draws[k];
      if (d.tree_tex_id < 0 || (size_t)d.tree_tex_id >= L.textures.size()) {
        continue;
      }
      const u32 a = d.unpacked.idx_of_first_idx_in_full_buffer;
      const u32 b = k + 1 < draws.size() ? draws[k + 1].unpacked.idx_of_first_idx_in_full_buffer
                                         : (u32)is.size();
      const int ti = d.tree_tex_id;
      const int e = entry[ti];
      if (e < 0 && !dump) {
        continue;
      }
      const float cell = kTable[std::max(e, 0)].cell_m * kM;
      auto tri = [&](u32 i0, u32 i1, u32 i2) {
        if (i0 >= vs.size() || i1 >= vs.size() || i2 >= vs.size()) {
          return;
        }
        tris[ti]++;
        if (e < 0) {
          return;
        }
        const auto &A = vs[i0], &B = vs[i1], &C = vs[i2];
        const float u[3] = {B.x - A.x, B.y - A.y, B.z - A.z};
        const float v[3] = {C.x - A.x, C.y - A.y, C.z - A.z};
        float n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
        const float area = 0.5f * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (area <= 0.f) {
          return;
        }
        const float c[3] = {(A.x + B.x + C.x) / 3.f, (A.y + B.y + C.y) / 3.f, (A.z + B.z + C.z) / 3.f};
        const s64 cx = (s64)std::floor(c[0] / cell), cy = (s64)std::floor(c[1] / cell),
                  cz = (s64)std::floor(c[2] / cell);
        const u64 key = ((u64)(cx & 0xfffff) << 40) | ((u64)(cy & 0xfffff) << 20) | (u64)(cz & 0xfffff);
        auto& ce = cells[key ^ ((u64)e << 60)];
        ce.entry = e;
        ce.tex = ti;
        ce.area += area;
        for (int q = 0; q < 3; q++) {
          ce.p[q] += c[q] * area;
          // (strips flip their winding every triangle: the normal's sign is not to be trusted, so
          // it's summed facing up-ish and its side chosen at the end)
          ce.n[q] += n[q] * 0.5f * (n[1] < 0.f ? -1.f : 1.f);
        }
      };
      if (strips) {
        u32 s0 = UINT32_MAX, s1 = UINT32_MAX;
        for (u32 q = a; q < b && q < is.size(); q++) {
          const u32 i = is[q];
          if (i == UINT32_MAX) {
            s0 = s1 = UINT32_MAX;
            continue;
          }
          if (s0 != UINT32_MAX && s1 != UINT32_MAX) {
            tri(s0, s1, i);
          }
          s0 = s1;
          s1 = i;
        }
      } else {
        for (u32 q = a; q + 2 < b && q + 2 < is.size(); q += 3) {
          tri(is[q], is[q + 1], is[q + 2]);
        }
      }
    }
  };
  for (const auto& tree : L.tfrag_trees[0]) {
    if (tree.kind == tfrag3::TFragmentTreeKind::LOWRES ||
        tree.kind == tfrag3::TFragmentTreeKind::LOWRES_TRANS) {
      continue;
    }
    add_tris(tree.draws, tree.unpacked.indices, tree.unpacked.vertices, tree.use_strips);
  }
  for (const auto& tree : L.tie_trees[0]) {
    add_tris(tree.static_draws, tree.unpacked.indices, tree.unpacked.vertices, tree.use_strips);
  }
  if (dump) {
    for (size_t t = 0; t < L.textures.size(); t++) {
      if (!tris[t]) {
        continue;
      }
      float c[3] = {0, 0, 0}, hot = 0, mean = 0;
      bright_color(L.textures[t], c, &hot, &mean);
      lg::info("[enhanced] glowdump {} {}/{} tris {} bright {:.2f} {:.2f} {:.2f} hot {:.2f} mean {:.2f}{}",
               L.level_name, L.textures[t].debug_tpage_name, L.textures[t].debug_name, tris[t], c[0],
               c[1], c[2], hot, mean, entry[t] >= 0 ? " GLOW" : "");
    }
  }
  // the texture colors, once each
  std::unordered_map<int, std::array<float, 3>> tex_color;
  for (const auto& [key, ce] : cells) {
    const auto& g = kTable[ce.entry];
    const float area_m2 = (float)(ce.area / (kM * kM));
    // (a speck: a lamp's bulb is ~0.1 m2, a lava cell tens)
    if (area_m2 < 0.05f) {
      continue;
    }
    EnhancedGlowSource s;
    double nl = std::sqrt(ce.n[0] * ce.n[0] + ce.n[1] * ce.n[1] + ce.n[2] * ce.n[2]);
    // (a flat-ish patch lifts along its normal; a closed shape (a crystal, a bulb) sums to little
    // normal: lifted up a little)
    float nrm[3] = {0.f, 1.f, 0.f};
    if (nl > 0.3 * ce.area) {
      for (int q = 0; q < 3; q++) {
        nrm[q] = (float)(ce.n[q] / nl);
      }
    }
    const float lift = g.lift_m * kM * (nl > 0.3 * ce.area ? 1.f : 0.5f);
    for (int q = 0; q < 3; q++) {
      s.pos[q] = (float)(ce.p[q] / ce.area) + nrm[q] * lift;
    }
    if (g.r >= 0.f) {
      s.color[0] = g.r;
      s.color[1] = g.g;
      s.color[2] = g.b;
    } else {
      auto it = tex_color.find(ce.tex);
      if (it == tex_color.end()) {
        std::array<float, 3> c = {1.f, 1.f, 1.f};
        float hot, mean;
        bright_color(L.textures[ce.tex], c.data(), &hot, &mean);
        it = tex_color.emplace(ce.tex, c).first;
      }
      std::memcpy(s.color, it->second.data(), sizeof(s.color));
      // (a glowing texture is painted pale, near white at its core: its light carries its hue, so
      // the hue is doubled, as the eye reads the glow's color around it)
      const float gray = (s.color[0] + s.color[1] + s.color[2]) / 3.f;
      float peak = 0.f;
      for (float& c : s.color) {
        c = std::max(gray + (c - gray) * 2.5f, 0.f);
        peak = std::max(peak, c);
      }
      for (float& c : s.color) {
        c = peak > 0.f ? c / peak : 1.f;
      }
    }
    // bigger patches glow further and stronger, within limits (sqrt of the area, ~2 m wide = 1)
    const float size_k = std::clamp(std::sqrt(area_m2) / 2.f, 0.35f, 1.3f);
    s.radius = g.radius_m * kM * std::clamp(size_k, 0.6f, 1.25f);
    s.strength = g.strength * size_k;
    s.kind = g.kind;
    out.push_back(s);
  }
  if (!out.empty() || dump) {
    lg::info("[enhanced] glow lights {}: {} from {} cells", L.level_name, out.size(), cells.size());
  }
  return out;
}
