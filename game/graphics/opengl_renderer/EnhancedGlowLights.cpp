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
  bool streets = false;  // Jak II's city streets only (their pages), and only at night
  bool night = false;    // Jak 1's: only from dusk to dawn, its noon stays as it was
  bool lantern = false;  // Jak 1's lanterns: a real lamp each from dusk to dawn (EnhancedGlowSource)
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
    {0, "=vil-lamp",                    kGlowLamp, 0.6f, 6.f, 2.f, 0.3f, -1.f, 0.f, 0.f, false, false, true},
    {0, "=bch-lamp",                    kGlowLamp, 0.6f, 6.f, 2.f, 0.3f, -1.f, 0.f, 0.f, false, false, true},
    {0, "=jng-lamp",                    kGlowLamp, 0.6f, 6.f, 2.f, 0.3f, -1.f, 0.f, 0.f, false, true, true},
    {0, "vil3-lamp-",                   kGlowLamp, 0.6f, 6.f, 2.f, 0.3f, -1.f, 0.f, 0.f, false, false, true},
    // (Rock Village: the braziers' coals, the Blue Sage's lights and instruments)
    {0, "=vil2-coal",                   kGlowLava, 0.6f, 6.f, 4.f, 0.5f, 1.f, 0.5f, 0.16f, false, true},
    {0, "=vil2-glow-01",                kGlowLava, 0.7f, 7.f, 4.f, 0.5f, 1.f, 0.5f, 0.12f, false, true},
    {0, "=sage-bluelite",               kGlowEco,  0.7f, 7.f, 4.f, 0.5f, -1.f, 0.f, 0.f, false, true},
    {0, "=vil2-sticklight-tip",         kGlowEco,  0.9f, 6.f, 6.f, 0.3f, -1.f, 0.f, 0.f, false, true},
    {0, "=vil2-bluering",               kGlowEco,  0.5f, 5.f, 3.f, 0.3f, -1.f, 0.f, 0.f, false, true},
    {0, "=vil2-pinklight",              kGlowEco,  0.5f, 4.f, 3.f, 0.3f, -1.f, 0.f, 0.f, false, true},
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
    // (Jak 3's Haven: the small lamps by the slums' doors, the industrial bulges and warning lights)
    {2, "=ctyslumc-light-amber",     kGlowLamp, 0.4f, 4.f, 2.5f, 0.3f},
    {2, "light-self-illuminated",    kGlowLamp, 0.45f, 5.f, 3.f, 0.4f},
    {2, "=city-ind-redlight",        kGlowLamp, 0.4f, 4.f, 2.5f, 0.3f},
    {2, "=city-yellow-light-monster", kGlowLamp, 0.4f, 4.f, 2.5f, 0.3f},
    {2, "=city-red-light-monster",   kGlowLamp, 0.4f, 4.f, 2.5f, 0.3f},
    // lava (Jak II's and Jak 3's level textures keep "lava" for the lava itself)
    {1, "lava",              kGlowLava,    1.0f, 9.f, 7.f, 1.2f, 1.f, 0.42f, 0.12f},
    {2, "lava",              kGlowLava,    1.0f, 9.f, 7.f, 1.2f, 1.f, 0.42f, 0.12f},
    // (Jak II's streets: the generic districts' yellow and blue lamps, the industrial bulges and
    // warning lights, the farms' and the market's lamps, the palace's and the stadium's)
    {1, "=city-light-yellow",        kGlowLamp, 0.4f,  4.f, 2.5f, 0.3f, -1.f, 0.f, 0.f, true},
    {1, "=city-lamp-bluelight",      kGlowLamp, 0.45f, 5.f, 2.5f, 0.3f, -1.f, 0.f, 0.f, true},
    {1, "light-self-illuminated",    kGlowLamp, 0.45f, 5.f, 3.f,  0.4f, -1.f, 0.f, 0.f, true},
    {1, "=city-ind-redlight",        kGlowLamp, 0.4f,  4.f, 2.5f, 0.3f, -1.f, 0.f, 0.f, true},
    {1, "=cty-ind-blue-light",       kGlowLamp, 0.4f,  4.f, 2.5f, 0.3f, -1.f, 0.f, 0.f, true},
    {1, "=city-farm-lamp",           kGlowLamp, 0.45f, 5.f, 2.5f, 0.3f, -1.f, 0.f, 0.f, true},
    {1, "=city-mark-ball-light",     kGlowLamp, 0.4f,  4.f, 2.5f, 0.3f, -1.f, 0.f, 0.f, true},
    {1, "=city-mark-redlight",       kGlowLamp, 0.4f,  4.f, 2.5f, 0.3f, -1.f, 0.f, 0.f, true},
    {1, "=citywide-stadium-lightbank", kGlowLamp, 0.5f, 7.f, 4.f, 0.4f, -1.f, 0.f, 0.f, true},
    {1, "=ctyn-light-amber",         kGlowLamp, 0.45f, 5.f, 2.5f, 0.3f, -1.f, 0.f, 0.f, true},
    {1, "=stdmb-light-05",           kGlowLamp, 0.45f, 5.f, 2.5f, 0.3f, -1.f, 0.f, 0.f, true},
    {1, "=stdm-light-fix-a",         kGlowLamp, 0.45f, 5.f, 3.f,  0.4f, -1.f, 0.f, 0.f, true},
    {1, "=stdm-redlight",            kGlowLamp, 0.4f,  4.f, 2.5f, 0.3f, -1.f, 0.f, 0.f, true},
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

// (a glowing texture is painted pale, near white at its core: its light carries its hue, so the hue
// is boosted, as the eye reads the glow's color around it)
void boost_hue(float* color) {
  const float gray = (color[0] + color[1] + color[2]) / 3.f;
  float peak = 0.f;
  for (int k = 0; k < 3; k++) {
    color[k] = std::max(gray + (color[k] - gray) * 2.5f, 0.f);
    peak = std::max(peak, color[k]);
  }
  for (int k = 0; k < 3; k++) {
    color[k] = peak > 0.f ? color[k] / peak : 1.f;
  }
}

// the signs' pictures (Jak 3's, and Jak II's in the city's pages, "cty...": not the Hip Hog's room):
// the name's start, its end
struct SignTex {
  int game;  // as GlowTex's
  const char* begin;
  const char* end;
};
const SignTex kSigns[] = {
    {-1, "sign-", ""},
    {-1, "baron-neon-", "-on"},  // (the tubes lit; the others are the dark glass)
    {-1, "hiphog-daxter-neon-on", ""},
    {-1, "hiphog-neon-clock", ""},
    {-1, "hiphog-exterior-", "-on"},  // (the Hip Hog's front in the port: its colored tubes)
    {2, "city-mark-hangsign", ""},
    {1, "praxis-", "-on"},             // (the Praxis sign: its letters and bars)
    {1, "ctygenb-ticker-backing", ""},  // (the news tickers' red panel; the letters run over it)
    {1, "fish-on", ""},                // (the market's shops)
    {1, "fresh-fish-on", ""},
    {1, "rugs-on", ""},
    {1, "rugs-rug", ""},
    {1, "tools-neon-on", ""},
    {1, "tools-neon-square", ""},
};

bool starts(const std::string& s, const char* with) {
  return s.rfind(with, 0) == 0;
}

std::unordered_map<std::string, EnhancedSignPicture> g_sign_pictures;

struct SignPiece {
  float pos[3];
  float color[3];  // hue x level
  float area;      // m2
};
std::vector<SignPiece> g_sign_pieces;
std::vector<EnhancedSignLight> g_sign_lights;
std::vector<EnhancedSignQuad> g_sign_quads_new;  // this frame's, as the sprites are drawn
std::vector<EnhancedSignQuad> g_sign_quads;      // the last gathered

// How much of its quad a picture fills: its texels' mean alpha (0x80 is opaque).
float cover_of(const tfrag3::Texture& tex) {
  if (tex.data.empty()) {
    return 0.f;
  }
  double sum = 0;
  for (const u32 px : tex.data) {
    sum += std::min((px >> 24) / 128.f, 1.f);
  }
  return (float)(sum / tex.data.size());
}

}  // namespace

const EnhancedSignPicture* enhanced_glow_sign_picture(const std::string& page_name) {
  // (the pool writes a level's page without the slash: "ctyslumb-spritesign-tall-a")
  std::string key = page_name;
  key.erase(std::remove(key.begin(), key.end(), '/'), key.end());
  const auto it = g_sign_pictures.find(key);
  return it == g_sign_pictures.end() ? nullptr : &it->second;
}

u32& enhanced_glow_sign_generation() {
  static u32 gen = 1;
  return gen;
}

void enhanced_glow_sign_add(const EnhancedSignPicture& pic,
                            const float* pos,
                            const float* side_x,
                            const float* side_y,
                            const float* rgba) {
  if (g_sign_pieces.size() > 512) {
    return;
  }
  const float w = std::sqrt(side_x[0] * side_x[0] + side_x[1] * side_x[1] + side_x[2] * side_x[2]) / kM;
  const float h = std::sqrt(side_y[0] * side_y[0] + side_y[1] * side_y[1] + side_y[2] * side_y[2]) / kM;
  const float a = std::min(rgba[3] * 2.f, 1.f);
  if (w * h < 0.05f || a <= 0.02f) {
    return;
  }
  // (a poster: its quad for the composite, once: both faces of a sign are the same quad)
  const float keep = a * std::clamp((pic.cover - 0.6f) / 0.3f, 0.f, 1.f);
  if (keep > 0.05f && g_sign_quads_new.size() < 128) {
    EnhancedSignQuad q;
    for (int k = 0; k < 3; k++) {
      q.pos[k] = pos[k];
      q.half_x[k] = side_x[k] * 0.5f;
      q.half_y[k] = side_y[k] * 0.5f;
    }
    q.keep = keep;
    const auto normal = [](const EnhancedSignQuad& s, float* n) {
      n[0] = s.half_x[1] * s.half_y[2] - s.half_x[2] * s.half_y[1];
      n[1] = s.half_x[2] * s.half_y[0] - s.half_x[0] * s.half_y[2];
      n[2] = s.half_x[0] * s.half_y[1] - s.half_x[1] * s.half_y[0];
      const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
      for (int k = 0; k < 3; k++) {
        n[k] /= std::max(len, 1e-6f);
      }
    };
    float n[3];
    normal(q, n);
    bool twin = false;
    for (auto& o : g_sign_quads_new) {
      const float dx = o.pos[0] - q.pos[0], dy = o.pos[1] - q.pos[1], dz = o.pos[2] - q.pos[2];
      if (dx * dx + dy * dy + dz * dz > 0.5f * kM * 0.5f * kM) {
        continue;
      }
      float on[3];
      normal(o, on);
      if (std::abs(on[0] * n[0] + on[1] * n[1] + on[2] * n[2]) > 0.95f) {
        o.keep = std::max(o.keep, keep);
        twin = true;
        break;
      }
    }
    if (!twin) {
      g_sign_quads_new.push_back(q);
    }
  }
  // (a big sign is a few lights, one every ~7 m of it, not one point in its middle)
  const int nx = std::clamp((int)std::lround(w / 7.f), 1, 6);
  const int ny = std::clamp((int)std::lround(h / 7.f), 1, 6);
  for (int iy = 0; iy < ny; iy++) {
    for (int ix = 0; ix < nx; ix++) {
      const float u = (ix + 0.5f) / nx - 0.5f, v = (iy + 0.5f) / ny - 0.5f;
      SignPiece p;
      for (int k = 0; k < 3; k++) {
        p.pos[k] = pos[k] + side_x[k] * u + side_y[k] * v;
        p.color[k] = pic.color[k] * pic.level * a * std::min(rgba[k] * 2.f, 1.2f);
      }
      p.area = w * h / (float)(nx * ny);
      g_sign_pieces.push_back(p);
    }
  }
}

std::vector<EnhancedSignLight>& enhanced_glow_signs_gather(double time) {
  struct Sum {
    float color[3] = {0.f, 0.f, 0.f};
    float area = 0.f, peak = 0.f;
  };
  std::vector<Sum> sums(g_sign_lights.size());
  for (const auto& p : g_sign_pieces) {
    // the light nearest to it within 3 m, else a new one here
    int best = -1;
    float bd = 3.f * kM * 3.f * kM;
    for (size_t i = 0; i < g_sign_lights.size(); i++) {
      const auto& l = g_sign_lights[i];
      const float dx = l.pos[0] - p.pos[0], dy = l.pos[1] - p.pos[1], dz = l.pos[2] - p.pos[2];
      const float d2 = dx * dx + dy * dy + dz * dz;
      if (d2 < bd) {
        bd = d2;
        best = (int)i;
      }
    }
    if (best < 0) {
      if (g_sign_lights.size() >= 256) {
        continue;
      }
      EnhancedSignLight l{};
      std::memcpy(l.pos, p.pos, sizeof(l.pos));
      g_sign_lights.push_back(l);
      sums.emplace_back();
      best = (int)g_sign_lights.size() - 1;
    }
    auto& s = sums[best];
    for (int k = 0; k < 3; k++) {
      s.color[k] += p.color[k] * p.area;
    }
    s.area += p.area;
    s.peak = std::max(s.peak, p.area);
  }
  g_sign_pieces.clear();
  g_sign_quads.swap(g_sign_quads_new);
  g_sign_quads_new.clear();
  for (size_t i = 0; i < g_sign_lights.size(); i++) {
    const auto& s = sums[i];
    if (s.area <= 0.f) {
      continue;
    }
    auto& l = g_sign_lights[i];
    l.seen = time;
    // (its size: the biggest quad's, the others lie over it: the two faces, the neon's layers)
    const float side = std::sqrt(s.peak);
    const float k = std::clamp(side / 4.f, 0.3f, 1.4f) / s.area;
    for (int c = 0; c < 3; c++) {
      l.color[c] = s.color[c] * k;
    }
    l.radius = std::clamp(4.f + 1.3f * side, 5.f, 13.f) * kM;
  }
  return g_sign_lights;
}

const std::vector<EnhancedSignQuad>& enhanced_glow_sign_quads() {
  return g_sign_quads;
}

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
    const std::string& tpage = L.textures[t].debug_tpage_name;
    const bool streets = starts(tpage, "cty") || starts(tpage, "stadium-");
    if (game == 2 || (game == 1 && streets)) {
      // (the signs' pictures, by page and name, no slash)
      for (const auto& sg : kSigns) {
        if (sg.game >= 0 && sg.game != game) {
          continue;
        }
        const std::string end = sg.end;
        if (n.rfind(sg.begin, 0) != 0 ||
            (!end.empty() && (n.size() < end.size() || n.compare(n.size() - end.size(), end.size(), end) != 0))) {
          continue;
        }
        const std::string page = tpage + L.textures[t].debug_name;
        EnhancedSignPicture pic;
        float hot = 0.f, mean = 0.f;
        if (!g_sign_pictures.count(page) && bright_color(L.textures[t], pic.color, &hot, &mean)) {
          const float raw[3] = {pic.color[0], pic.color[1], pic.color[2]};
          boost_hue(pic.color);
          pic.level = std::clamp(mean * 2.5f, 0.15f, 1.f);
          pic.cover = cover_of(L.textures[t]);
          g_sign_pictures[page] = pic;
          if (dump) {
            lg::info("[enhanced] glowdump sign {} bright {:.2f} {:.2f} {:.2f} mean {:.2f} -> {:.2f} {:.2f} "
                     "{:.2f} level {:.2f} cover {:.2f}",
                     page, raw[0], raw[1], raw[2], mean, pic.color[0], pic.color[1], pic.color[2], pic.level,
                     pic.cover);
          }
        }
        break;
      }
    }
    if (std::any_of(std::begin(kNever), std::end(kNever),
                    [&](const char* x) { return n.find(x) != std::string::npos; })) {
      continue;
    }
    for (size_t e = 0; e < std::size(kTable); e++) {
      const char* pat = kTable[e].name;
      const bool hit = pat[0] == '=' ? n == pat + 1 : n.find(pat) != std::string::npos;
      if ((kTable[e].game < 0 || kTable[e].game == game) && hit && (streets || !kTable[e].streets)) {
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
        // (four bits hold 16 entries: two of the table's could share a cell's key, and merge two
        // places' lights. Six for Jak 1 and II, two of them x's top ones, always its sign: their
        // cells stay within 2^17. Jak 3 keeps its own, and so its list)
        auto& ce = cells[game <= 1 ? (key & ~(3ull << 58)) | ((u64)e << 58) : key ^ ((u64)e << 60)];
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
    // (the actors' models too: which of them have a glowing picture)
    for (const auto& m : L.merc_data.models) {
      std::vector<u32> by_tex(L.textures.size(), 0);
      for (const auto& e : m.effects) {
        for (const auto& d : e.all_draws) {
          if (d.tree_tex_id >= 0 && (size_t)d.tree_tex_id < by_tex.size()) {
            by_tex[d.tree_tex_id] += d.num_triangles;
          }
        }
      }
      for (size_t t = 0; t < by_tex.size(); t++) {
        float c[3] = {0, 0, 0}, hot = 0, mean = 0;
        if (by_tex[t] && bright_color(L.textures[t], c, &hot, &mean)) {
          lg::info("[enhanced] glowdump merc {} {} {} tris {} bright {:.2f} {:.2f} {:.2f} hot {:.2f} mean {:.2f}",
                   L.level_name, m.name, L.textures[t].debug_name, by_tex[t], c[0], c[1], c[2], hot, mean);
        }
      }
    }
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
  // (Jak 1's lanterns: one lamp each at its glass's middle, whatever cells the panes fell in)
  struct Lantern {
    double p[3], area;
  };
  std::vector<Lantern> lanterns;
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
      boost_hue(s.color);
    }
    // bigger patches glow further and stronger, within limits (sqrt of the area, ~2 m wide = 1)
    const float size_k = std::clamp(std::sqrt(area_m2) / 2.f, 0.35f, 1.3f);
    s.radius = g.radius_m * kM * std::clamp(size_k, 0.6f, 1.25f);
    s.strength = g.strength * size_k;
    s.kind = g.kind;
    s.night_only = g.streets || g.night;
    if (g.lantern) {
      s.part = EnhancedGlowSource::kDay;
      Lantern* l = nullptr;
      for (auto& o : lanterns) {
        double d2 = 0;
        for (int q = 0; q < 3; q++) {
          const double d = o.p[q] / o.area - ce.p[q] / ce.area;
          d2 += d * d;
        }
        if (d2 < 1.7 * kM * 1.7 * kM) {
          l = &o;
          break;
        }
      }
      if (!l) {
        l = &lanterns.emplace_back(Lantern{{0, 0, 0}, 0});
      }
      for (int q = 0; q < 3; q++) {
        l->p[q] += ce.p[q];
      }
      l->area += ce.area;
      if (g.night) {
        continue;  // (no light by day to keep)
      }
    }
    out.push_back(s);
  }
  for (const auto& l : lanterns) {
    if (l.area < 0.8 * kM * kM) {
      continue;  // (a stray pane)
    }
    EnhancedGlowSource s;
    for (int q = 0; q < 3; q++) {
      s.pos[q] = (float)(l.p[q] / l.area);
      s.color[q] = 1.f;  // (its color, reach and strength: tuning glow.lantern, EnhancedPostScene)
    }
    s.radius = kM;
    s.strength = 1.f;
    s.kind = kGlowLamp;
    s.night_only = true;
    s.part = EnhancedGlowSource::kLantern;
    if (dump) {
      lg::info("[enhanced] glowdump lantern {:.1f} {:.1f} {:.1f} m", s.pos[0] / kM, s.pos[1] / kM,
               s.pos[2] / kM);
    }
    out.push_back(s);
  }
  if (!out.empty() || dump) {
    lg::info("[enhanced] glow lights {}: {} from {} cells", L.level_name, out.size(), cells.size());
  }
  return out;
}
