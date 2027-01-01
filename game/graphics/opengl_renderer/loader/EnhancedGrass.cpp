#include "EnhancedGrass.h"

#include "EnhancedSnow.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <future>
#include <list>
#include <mutex>
#include <unordered_map>

#include "common/log/log.h"
#include "common/util/FileUtil.h"
#include "common/util/Timer.h"
#include "common/util/json_util.h"
#include "common/versions/versions.h"

#include "game/graphics/enhanced_state.h"
#include "game/graphics/opengl_renderer/BucketRenderer.h"
#include "game/graphics/opengl_renderer/EnhancedGpuSpan.h"
#include "game/graphics/opengl_renderer/EnhancedPost.h"
#include "game/graphics/opengl_renderer/EnhancedTune.h"
#include "game/graphics/opengl_renderer/loader/EnhancedScenery.h"
#include <map>
#include "game/graphics/opengl_renderer/loader/EnhancedTerrain.h"
#include "game/graphics/opengl_renderer/loader/EnhancedVegetation.h"
#include "game/graphics/pipelines/opengl.h"
#include "game/runtime.h"

float g_enhanced_grass = [] {
  const char* env = std::getenv("JAK_ENHANCED_GRASS");
  return env ? std::clamp((float)std::atof(env), 0.f, 1.f) : 1.f;
}();

namespace {

constexpr float kMeter = 4096.f;
constexpr float kStep = 0.5f;  // m between the baked floor heights
constexpr float kTile = 4.f;   // m, a tile's side
constexpr float kNoFloor = -1e7f;
// the levels of detail: blades per tile, segments per blade, reach (m)
constexpr std::array<int, 3> kBlades = {1536, 640, 160};
constexpr std::array<int, 3> kSegs = {6, 4, 2};
constexpr std::array<float, 3> kReach = {26.f, 60.f, 170.f};
// (Jak 1's lawns: short blades need fewer segments, and as they have their floor's own color they can
// end sooner: far up a hillside the few wide ones left lay on it as flakes, and what is smooth ground
// again the composite shades coarsely (VRS), blades it can't)
constexpr std::array<int, 3> kLawnSegs = {4, 3, 2};
constexpr float kLawnReach = 45.f;
// A tile is drawn with only as many of its blades as can show at its distance. v2: each blade has
// its own reach by its place in the tile's sequence (shrub_grass.vert reach_of), the later ones
// reach less: a tile 22 m away shows 68% of a level's 1536, one at 55 m a third of its 640, one at
// 150 m 20 of its 160. The rest ran the whole vertex shader, 13 / 9 / 5 times each, only to be
// hidden: about half of the grass's vertex work. The counts a tile may get, per level (the first:
// all of them), so the tiles still go in a few instanced draws:
constexpr int kCountSteps = 7;
constexpr int kCounts[3][kCountSteps] = {{1536, 1344, 1152, 992, 848, 736, 640},
                                         {640, 512, 400, 304, 240, 192, 160},
                                         {160, 120, 88, 60, 40, 24, 12}};

struct Zone {
  float x = 0, z = 0, radius = 50;  // m
  float water = -1000.f;            // m
  float density = 1.f;
  std::string level;
  bool heightfield = false;  // its floor is the height field under everything (no level's own)
  // painted in photo mode (EnhancedNotes, kept in grass_paint/<name>.json): where it's lush, where
  // it has thinned away (x, z, the brush's radius, m). None: lush in the middle, thinning out
  // toward the radius
  std::string paint;
  std::vector<std::array<float, 3>> lush, edge;
  // m, unpainted zones: full grass out to radius - edge, thinning over the last edge meters
  // (0: full only within 70% of the radius)
  float full_edge = 0.f;
  float fade = 12.f;  // m: past the lush strokes, how far it thins away where no edge stroke is near
  // made by the editor's brush (grass_paint/user_zones.json): baked from the kept floors, nearest
  // its height y (m), drawn with whichever shrub tree draws first
  bool user = false;
  float y = 0.f;
};

constexpr size_t kMaxZones = 512;  // (reserved: the zones never move while the loader reads them)
constexpr float kUserRadius = 40.f;

fs::path user_zones_path() {
  return file_util::get_jak_project_dir() / "game" / "assets" / "enhanced" / "grass_paint" / "user_zones.json";
}

// the painted grass's look (its strokes' own: one for all of them)
std::mutex g_style_mutex;
EnhancedGrassStyle g_style;
bool g_style_loaded = false;

void read_style(const nlohmann::json& j) {
  if (!j.contains("style") || g_style_loaded) {
    return;
  }
  const auto& s = j["style"];
  std::lock_guard<std::mutex> lock(g_style_mutex);
  g_style.height = s.value("height", 1.f);
  g_style.width = s.value("width", 1.f);
  g_style.density = s.value("density", 1.f);
  g_style.wind = s.value("wind", 1.f);
  for (auto [key, out] : {std::pair{"color", g_style.color}, std::pair{"dry", g_style.dry}}) {
    if (s.contains(key) && s[key].is_array() && s[key].size() == 3) {
      for (int c = 0; c < 3; c++) {
        out[c] = s[key][c].get<float>();
      }
    }
  }
  g_style_loaded = true;
}

fs::path paint_path(const std::string& name);

void read_paint(Zone& z) {
  if (z.paint.empty() || !file_util::file_exists(paint_path(z.paint).string())) {
    return;
  }
  const auto pp = paint_path(z.paint);
  auto pj = parse_commented_json(file_util::read_text_file(pp), pp.string());
  z.fade = pj.value("fade", z.fade);
  for (const char* key : {"lush", "edge"}) {
    for (const auto& q : pj.at(key)) {
      (key[0] == 'l' ? z.lush : z.edge)
          .push_back({q[0].get<float>(), q[1].get<float>(), q.size() > 2 ? q[2].get<float>() : 0.f});
    }
  }
  read_style(pj);
}

fs::path paint_path(const std::string& name) {
  return file_util::get_jak_project_dir() / "game" / "assets" / "enhanced" / "grass_paint" /
         (name + ".json");
}

// game/assets/enhanced/grass.json, this game's zones (read once), then the brush's
std::vector<Zone>& zones() {
  static std::mutex mutex;
  static bool loaded = false;
  static std::vector<Zone> out;
  std::lock_guard<std::mutex> lock(mutex);
  if (loaded) {
    return out;
  }
  loaded = true;
  out.reserve(kMaxZones);
  const auto path = file_util::get_jak_project_dir() / "game" / "assets" / "enhanced" / "grass.json";
  // (the brush's zones, after the listed ones)
  auto read_user = [&] {
    try {
      if (!file_util::file_exists(user_zones_path().string())) {
        return;
      }
      auto j = parse_commented_json(file_util::read_text_file(user_zones_path()), "user_zones.json");
      const std::string game = game_version_names[g_game_version];
      if (!j.contains(game)) {
        return;
      }
      for (const auto& e : j.at(game)) {
        if (out.size() >= kMaxZones) {
          break;
        }
        Zone z;
        z.user = true;
        z.x = e.value("x", 0.f);
        z.y = e.value("y", 0.f);
        z.z = e.value("z", 0.f);
        z.radius = e.value("radius", kUserRadius);
        z.paint = e.value("paint", std::string());
        z.full_edge = e.value("edge", z.full_edge);
        z.water = e.value("water", z.water);
        read_paint(z);
        out.push_back(z);
      }
    } catch (const std::exception& e) {
      lg::error("[enhanced] user_zones.json: {}", e.what());
    }
  };
  if (!file_util::file_exists(path.string())) {
    read_user();
    return out;
  }
  try {
    auto j = parse_commented_json(file_util::read_text_file(path), path.string());
    const std::string game = game_version_names[g_game_version];
    if (j.contains(game)) {
      for (const auto& e : j.at(game)) {
        Zone z;
        z.x = e.value("x", z.x);
        z.z = e.value("z", z.z);
        z.radius = e.value("radius", z.radius);
        z.water = e.value("water", z.water);
        z.density = e.value("density", z.density);
        z.level = e.value("level", z.level);
        z.heightfield = e.value("floor", std::string()) == "heightfield";
        z.paint = e.value("paint", std::string());
        z.full_edge = e.value("edge", z.full_edge);
        read_paint(z);
        out.push_back(z);
      }
    }
  } catch (const std::exception& e) {
    lg::error("[enhanced] grass.json: {}", e.what());
  }
  read_user();
  return out;
}

// a zone's field, kept with the shrub tree that draws it
struct GrassField {
  u64 id = 0;           // for its GL objects (render thread, keyed by this)
  float x0 = 0, z0 = 0;  // the first height's place (game units)
  int n = 0;            // heights per side
  std::vector<float> heights;  // game units, kNoFloor where there's none
  std::vector<float> lush;     // 0..1: how full and tall the grass is there (0: none)
  // (a brush's field: 1 where another ground lies over its floor, bake_user_field; else empty)
  std::vector<u8> covered;
  std::vector<float> tile_lush;  // the most of it in each 4 m tile (nt x nt, from the corner)
  int nt = 0;
  size_t zone = 0;
  float cx = 0, cz = 0, radius = 0, water = 0;  // game units
  float density = 1.f;
  int tod = 0;
  float base_rgb[3] = {0.5f, 0.5f, 0.5f};
  // on the level's own grassy floors (enhanced_grass_ground_fields), not a listed zone: no zone of
  // its own (f.zone unused), drawn under grass.ground
  bool ground_class = false;
  // (theirs: the blades' mean color, and each spot's (rgb 8 bits each, 0..2, packed in a float)
  float color[3] = {0, 0, 0};
  std::vector<float> color_packed;
  // the ground-class fields the same shrub tree draws (kept on the tree's field; n == 0: a holder
  // with no field of its own)
  std::vector<std::shared_ptr<GrassField>> ground;

  float height_at(float x, float z) const {
    int i = (int)std::lround((x - x0) / (kStep * kMeter));
    int k = (int)std::lround((z - z0) / (kStep * kMeter));
    if (i < 0 || k < 0 || i >= n || k >= n) {
      return kNoFloor;
    }
    return heights[k * n + i];
  }
};

std::atomic<u64> g_next_field = 1;

// how lush each of a field's spots (and the most of it in each tile): by the painting (full within
// the lush strokes, thinner and shorter toward the edge's, gone past them), else by the distance
// from the middle
struct Lush {
  std::vector<float> spots, tiles;
};
// A painted meadow's border, softened over grass.edge_soft meters (1.5 each way: two box blurs, a
// smooth ramp about 3 m wide; 0: as it was). Two things ended a meadow like a carpet, at full height
// and density up to a clean line:
//  - the ground of another level (or the dunes' height field) lying over the meadow's floor: the
//    blades stood on the floor under the sand and came out of it cut. Now there's none where the
//    floor is covered, and the grass thins out and shortens over the last meters before it;
//  - an edge stroke touching a lush one (the brush used as an eraser, a path kept clear): from full
//    to none within one 0.5 m spot.
// (shrub_grass.vert: density and height by lushness, ragged by its noise)
float edge_soft() {
  static const EnhancedTune k_soft("grass.edge_soft", 1.5f);
  return std::clamp((float)k_soft, 0.f, 8.f);
}
void soften_lush(std::vector<float>& spots, int n) {
  const int r = (int)std::lround(edge_soft() / kStep);
  if (r <= 0 || n <= 2 * r) {
    return;
  }
  std::vector<float> tmp(spots.size());
  const float inv = 1.f / (2 * r + 1);
  for (int pass = 0; pass < 2; pass++) {
    // rows into tmp, then columns back (a running sum; the border's spots repeat past it)
    for (int k = 0; k < n; k++) {
      const float* row = &spots[k * n];
      float sum = 0;
      for (int i = -r; i <= r; i++) {
        sum += row[std::clamp(i, 0, n - 1)];
      }
      for (int i = 0; i < n; i++) {
        tmp[k * n + i] = sum * inv;
        sum += row[std::min(i + r + 1, n - 1)] - row[std::max(i - r, 0)];
      }
    }
    for (int i = 0; i < n; i++) {
      float sum = 0;
      for (int k = -r; k <= r; k++) {
        sum += tmp[std::clamp(k, 0, n - 1) * n + i];
      }
      for (int k = 0; k < n; k++) {
        spots[k * n + i] = sum * inv;
        sum += tmp[std::min(k + r + 1, n - 1) * n + i] - tmp[std::max(k - r, 0) * n + i];
      }
    }
  }
}

Lush bake_lush(const GrassField& f, const Zone& zone) {
  Lush out;
  out.spots.assign(f.n * f.n, 0.f);
  // (only the strokes near enough to matter)
  std::vector<std::array<float, 3>> lush, edge;
  for (const auto& q : zone.lush) {
    if (std::hypot(q[0] - zone.x, q[1] - zone.z) < zone.radius + 40.f) {
      lush.push_back(q);
    }
  }
  for (const auto& q : zone.edge) {
    if (std::hypot(q[0] - zone.x, q[1] - zone.z) < zone.radius + 40.f) {
      edge.push_back(q);
    }
  }
  const bool painted = !zone.paint.empty();
  // (a brush's zone: not where an earlier zone's field is, no grass twice)
  std::vector<std::array<float, 3>> before;
  if (zone.user) {
    const auto& all = zones();
    for (size_t zi = 0; zi < f.zone && zi < all.size(); zi++) {
      before.push_back({all[zi].x, all[zi].z, all[zi].radius});
    }
  }
  for (int k = 0; k < f.n; k++) {
    for (int i = 0; i < f.n; i++) {
      const float x = (f.x0 + i * kStep * kMeter) / kMeter, z = (f.z0 + k * kStep * kMeter) / kMeter;
      float v = 0.f;
      bool taken = false;
      for (const auto& b : before) {
        taken |= std::hypot(x - b[0], z - b[1]) < b[2] - 1.f;
      }
      if (taken) {
        continue;
      }
      if (!painted) {
        const float d = std::hypot(x - zone.x, z - zone.z);
        float t = zone.full_edge > 0.f
                      ? std::clamp((d - (zone.radius - zone.full_edge)) / zone.full_edge, 0.f, 1.f)
                      : std::clamp((d / zone.radius - 0.7f) / 0.3f, 0.f, 1.f);
        v = 1.f - t * t * (3.f - 2.f * t);
      } else if (!lush.empty()) {
        float dl = 1e30f, de = 1e30f;
        for (const auto& q : lush) {
          dl = std::min(dl, std::hypot(q[0] - x, q[1] - z) - q[2]);
        }
        for (const auto& q : edge) {
          de = std::min(de, std::hypot(q[0] - x, q[1] - z) - q[2]);
        }
        dl = std::max(dl, 0.f);
        de = std::max(de, 0.f);
        // (the share of the way from the lush to the edge; and not much past the lush strokes
        // where no edge is near: over the fade)
        float t = std::clamp((dl / (dl + de + 1e-3f) - 0.3f) / 0.45f, 0.f, 1.f);
        // (an edge stroke near: as far as it, up to 60 m)
        float span = de < 60.f ? std::max(zone.fade, std::min(dl + de, 60.f)) : zone.fade;
        float beyond = std::clamp(dl / std::max(span, 0.5f), 0.f, 1.f);
        v = (1.f - t * t * (3.f - 2.f * t)) * (1.f - beyond * beyond * (3.f - 2.f * beyond));
      }
      out.spots[k * f.n + i] = v;
    }
  }
  if (painted) {
    soften_lush(out.spots, f.n);
  }
  if (!f.covered.empty()) {
    // (how open the floor is around each spot: none left at the covered ground's border, all of
    // it from a ramp's width before)
    std::vector<float> open(f.covered.size());
    for (size_t i = 0; i < open.size(); i++) {
      open[i] = f.covered[i] ? 0.f : 1.f;
    }
    soften_lush(open, f.n);
    for (size_t i = 0; i < open.size(); i++) {
      const float t = std::clamp(open[i] * 2.f - 1.f, 0.f, 1.f);
      out.spots[i] *= f.covered[i] ? 0.f : t * t * (3.f - 2.f * t);
    }
  }
  out.tiles.assign(f.nt * f.nt, 0.f);
  for (int k = 0; k < f.n; k++) {
    for (int i = 0; i < f.n; i++) {
      // (each height counts for the tiles it touches)
      const float fx = i * kStep / kTile, fz = k * kStep / kTile;
      for (int dz = -1; dz <= 0; dz++) {
        for (int dx = -1; dx <= 0; dx++) {
          int ti = (int)std::floor(fx + dx * 0.01f), tk = (int)std::floor(fz + dz * 0.01f);
          if (ti >= 0 && tk >= 0 && ti < f.nt && tk < f.nt) {
            auto& m = out.tiles[tk * f.nt + ti];
            m = std::max(m, out.spots[k * f.n + i]);
          }
        }
      }
    }
  }
  return out;
}

// the painting changed in photo mode: the zones' strokes, a new version of them
std::mutex g_paint_mutex;
u64 g_paint_version = 0;
std::vector<std::array<float, 3>> g_paint_lush, g_paint_edge;
float g_paint_fade = 12.f;

}  // namespace
EnhancedGrassGround g_enhanced_grass_ground;

namespace {
// the lawns drawn so far (render thread), for the shade under them
std::unordered_map<u64, std::weak_ptr<const GrassField>> g_lawns;
u64 g_lawns_version = 1;
}  // namespace

u64 enhanced_lawns_version() {
  return g_lawns_version;
}

std::function<bool(float, float, float*, float*)> enhanced_lawns() {
  std::vector<std::shared_ptr<const GrassField>> all;
  for (auto it = g_lawns.begin(); it != g_lawns.end();) {
    if (auto f = it->second.lock()) {
      all.push_back(std::move(f));
      ++it;
    } else {
      it = g_lawns.erase(it);
    }
  }
  return [all = std::move(all)](float x, float z, float* lush, float* y) {
    bool any = false;
    for (const auto& f : all) {
      const int i = (int)std::lround((x - f->x0) / (kStep * kMeter));
      const int k = (int)std::lround((z - f->z0) / (kStep * kMeter));
      if (i < 0 || k < 0 || i >= f->n || k >= f->n) {
        continue;
      }
      const size_t c = (size_t)k * f->n + i;
      const float l = c < f->lush.size() ? f->lush[c] : 1.f;
      if (f->heights[c] > kNoFloor && (!any || l > *lush)) {
        *lush = l;
        *y = f->heights[c];
        any = true;
      }
    }
    return any;
  };
}
namespace {

// zones whose floor is a level without shrubs (desoasis: the oasis): baked there, drawn by the
// nearest shrub tree of any level (its time of day colors), by zone
struct Host {
  const tfrag3::ShrubTree* tree = nullptr;
  float dist = 1e30f;
  int tod = 0;
  float base_rgb[3] = {0.5f, 0.5f, 0.5f};
};
std::mutex g_orphan_mutex;
std::unordered_map<size_t, std::shared_ptr<GrassField>> g_orphans;
std::unordered_map<size_t, Host> g_hosts;
std::unordered_map<size_t, u64> g_user_drawn;  // a brush zone's field: the frame it was last drawn in

// the last few loaded levels' floors (for the brush's zones), and the bakes going on
struct KeptFloor {
  std::string level;
  GrassFloorNear floor, ground;
};
std::mutex g_floor_mutex;
std::list<KeptFloor> g_floors;
constexpr size_t kKeptFloors = 10;
std::mutex g_bake_mutex;
std::list<std::future<void>> g_bakes;
std::unordered_map<size_t, u64> g_bake_asked;  // each brush zone's latest bake asked for (a count)
u64 g_bake_count = 0;

std::shared_ptr<GrassField> bake_user_field(size_t zi);

// a brush zone's field baked (again) on a worker: from all the floors kept now
void bake_user_zone(size_t zi) {
  std::lock_guard<std::mutex> lock(g_bake_mutex);
  const u64 ask = ++g_bake_count;
  g_bake_asked[zi] = ask;
  // (the finished ones dropped)
  for (auto it = g_bakes.begin(); it != g_bakes.end();) {
    if (it->wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      it = g_bakes.erase(it);
    } else {
      ++it;
    }
  }
  g_bakes.push_back(std::async(std::launch::async, [zi, ask] {
    auto field = bake_user_field(zi);
    {
      std::lock_guard<std::mutex> block(g_bake_mutex);
      if (g_bake_asked[zi] != ask) {
        return;  // (a newer one asked for)
      }
    }
    if (field) {
      std::lock_guard<std::mutex> olock(g_orphan_mutex);
      g_orphans[zi] = field;
    }
  }));
}

// the GL side (render thread): each field's heights texture, dropped when unused for a while
struct FieldGl {
  GLuint tex = 0;
  double last_used = 0;
  // repainted while playing: the new lushness being baked (on a worker), then in use
  u64 paint_version = 0;
  float soft = -1.f;  // the border's softness its lushness was baked with (grass.edge_soft)
  std::future<Lush> job;
  std::vector<float> tile_lush;
};
struct GrassGl {
  bool made = false;
  GLuint vao = 0, vbo = 0, white = 0;
  GLuint noise = 0;  // shrub_grass.vert's smooth noise (enh_noise)
  std::unordered_map<u64, FieldGl> fields;
  std::vector<math::Vector4f> tiles[3][kCountSteps];  // by level of detail and blade count
  std::vector<math::Vector4f> all;
};
GrassGl g_gl;

void make_gl() {
  g_gl.made = true;
  glGenVertexArrays(1, &g_gl.vao);
  glGenBuffers(1, &g_gl.vbo);
  glBindVertexArray(g_gl.vao);
  glBindBuffer(GL_ARRAY_BUFFER, g_gl.vbo);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(math::Vector4f), nullptr);
  glBindVertexArray(0);
  const u32 white = 0xffffffff;
  glGenTextures(1, &g_gl.white);
  glBindTexture(GL_TEXTURE_2D, g_gl.white);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  // the blades' noise: 4 channels of smooth value noise, each its own random lattice of 32 x 32
  // (wrapping), 8 texels a lattice cell (quintic between), so a feature per 1/32 of the texture
  {
    constexpr int kN = 256, kL = 32, kPer = kN / kL;
    std::vector<u8> lattice(kL * kL * 4);
    u32 st = 0x9E3779B9u;
    for (auto& v : lattice) {
      st ^= st << 13;
      st ^= st >> 17;
      st ^= st << 5;
      v = (u8)(st >> 24);
    }
    std::vector<u8> px(kN * kN * 4);
    for (int y = 0; y < kN; y++) {
      for (int x = 0; x < kN; x++) {
        const int cx = x / kPer, cy = y / kPer;
        float fx = (x % kPer) / (float)kPer, fy = (y % kPer) / (float)kPer;
        fx = fx * fx * fx * (fx * (fx * 6.f - 15.f) + 10.f);
        fy = fy * fy * fy * (fy * (fy * 6.f - 15.f) + 10.f);
        for (int c = 0; c < 4; c++) {
          auto at = [&](int i, int k) {
            return (float)lattice[(((k % kL) * kL) + (i % kL)) * 4 + c];
          };
          const float a = at(cx, cy) + (at(cx + 1, cy) - at(cx, cy)) * fx;
          const float b = at(cx, cy + 1) + (at(cx + 1, cy + 1) - at(cx, cy + 1)) * fx;
          px[(y * kN + x) * 4 + c] = (u8)std::lround(a + (b - a) * fy);
        }
      }
    }
    glGenTextures(1, &g_gl.noise);
    glBindTexture(GL_TEXTURE_2D, g_gl.noise);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kN, kN, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
  }
  glBindTexture(GL_TEXTURE_2D, 0);
}

void upload_field(GLuint tex, const GrassField& f, const std::vector<float>& lush) {
  // (r: the floor's height, g: how lush, b: the ground-class blades' color there (packed, read
  // with texelFetch))
  std::vector<float> rg(f.heights.size() * 4, 0.f);
  for (size_t i = 0; i < f.heights.size(); i++) {
    rg[i * 4] = f.heights[i];
    rg[i * 4 + 1] = lush.empty() ? 1.f : lush[i];
    rg[i * 4 + 2] = i < f.color_packed.size() ? f.color_packed[i] : 0.f;
  }
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, f.n, f.n, 0, GL_RGBA, GL_FLOAT, rg.data());
  glBindTexture(GL_TEXTURE_2D, 0);
}

FieldGl& field_gl(const std::shared_ptr<const GrassField>& fp, double now) {
  const auto& f = *fp;
  auto& gl = g_gl.fields[f.id];
  gl.last_used = now;
  // repainted: baked again on a worker (holding the field), swapped in when done
  if (!f.ground_class && !zones()[f.zone].paint.empty()) {
    if (gl.job.valid() && gl.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      auto l = gl.job.get();
      gl.tile_lush = std::move(l.tiles);
      if (gl.tex) {
        upload_field(gl.tex, f, l.spots);
      }
    }
    std::lock_guard<std::mutex> lock(g_paint_mutex);
    // (also when the border's softness is tuned: grass.edge_soft, live)
    const float soft = edge_soft();
    if (gl.soft < 0.f) {
      gl.soft = soft;  // (the field's own bake had it)
    }
    if (!gl.job.valid() && (gl.paint_version != g_paint_version || gl.soft != soft)) {
      const bool repainted = g_paint_version > 0;
      gl.paint_version = g_paint_version;
      gl.soft = soft;
      Zone zone = zones()[f.zone];
      if (repainted) {
        zone.lush = g_paint_lush;
        zone.edge = g_paint_edge;
        zone.fade = g_paint_fade;
      }
      gl.job = std::async(std::launch::async, [fp, zone] { return bake_lush(*fp, zone); });
    }
  }
  if (!gl.tex) {
    glGenTextures(1, &gl.tex);
    upload_field(gl.tex, f, f.lush);
    glBindTexture(GL_TEXTURE_2D, gl.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
  }
  // (the fields of levels gone: their textures freed after 20 s unused)
  for (auto it = g_gl.fields.begin(); it != g_gl.fields.end();) {
    if (now - it->second.last_used > 20.0 && !it->second.job.valid()) {
      glDeleteTextures(1, &it->second.tex);
      it = g_gl.fields.erase(it);
    } else {
      ++it;
    }
  }
  return gl;
}
}  // namespace

bool enhanced_grass_painted(std::vector<std::array<float, 3>>* lush,
                            std::vector<std::array<float, 3>>* edge,
                            float* fade) {
  {
    std::lock_guard<std::mutex> lock(g_paint_mutex);
    if (g_paint_version > 0) {
      *lush = g_paint_lush;
      *edge = g_paint_edge;
      *fade = g_paint_fade;
      return true;
    }
  }
  // (every painted zone's strokes: each file has those near it, some twice)
  bool any = false;
  lush->clear();
  edge->clear();
  for (const auto& zone : zones()) {
    if (zone.paint.empty()) {
      continue;
    }
    for (int side = 0; side < 2; side++) {
      auto& out = side ? *edge : *lush;
      for (const auto& q : side ? zone.edge : zone.lush) {
        if (std::find(out.begin(), out.end(), q) == out.end()) {
          out.push_back(q);
        }
      }
    }
    if (!any) {
      *fade = zone.fade;
    }
    any = true;
  }
  return any;
}

void enhanced_grass_paint(const std::vector<std::array<float, 3>>& lush,
                          const std::vector<std::array<float, 3>>& edge,
                          float fade,
                          bool save) {
  {
    std::lock_guard<std::mutex> lock(g_paint_mutex);
    g_paint_lush = lush;
    g_paint_edge = edge;
    g_paint_fade = fade;
    g_paint_version++;
  }
  if (!save) {
    return;
  }
  // kept for the next start: each painted zone's strokes near it
  for (const auto& zone : zones()) {
    if (zone.paint.empty()) {
      continue;
    }
    nlohmann::json j;
    j["comment"] =
        "Painted in the in-game editor (EnhancedEditor): lush, the tall full grass; edge, where it has thinned "
        "away. Points x, z, the brush's radius (m, the game's world); fade: how far it thins away past "
        "the lush where no edge is near (m)";
    j["fade"] = std::round(fade * 10) / 10;
    {
      const auto s = enhanced_grass_style();
      j["style"] = {{"height", s.height},
                    {"width", s.width},
                    {"density", s.density},
                    {"wind", s.wind},
                    {"color", {s.color[0], s.color[1], s.color[2]}},
                    {"dry", {s.dry[0], s.dry[1], s.dry[2]}}};
    }
    for (const char* key : {"lush", "edge"}) {
      auto& arr = j[key] = nlohmann::json::array();
      for (const auto& q : key[0] == 'l' ? lush : edge) {
        if (std::hypot(q[0] - zone.x, q[1] - zone.z) < zone.radius + 40.f) {
          arr.push_back({std::round(q[0] * 10) / 10, std::round(q[1] * 10) / 10,
                         std::round(q[2] * 10) / 10});
        }
      }
    }
    try {
      file_util::create_dir_if_needed_for_file(paint_path(zone.paint));
      file_util::write_text_file(paint_path(zone.paint), j.dump());
    } catch (const std::exception& e) {
      lg::error("[enhanced] grass paint: {}", e.what());
    }
  }
}

bool enhanced_grass_zone_at(float x, float z) {
  for (const auto& zone : zones()) {
    // (as far as its painting is kept: grass_paint keeps strokes within 40 m of it)
    if (!zone.paint.empty() && std::hypot(x - zone.x, z - zone.z) < zone.radius + 40.f) {
      return true;
    }
  }
  return false;
}

bool enhanced_grass_has_zones() {
  return true;  // (the brush may make one anywhere)
}

bool enhanced_grass_field_at(float x, float z, float margin) {
  for (const auto& zone : zones()) {
    if (!zone.paint.empty() && std::hypot(x - zone.x, z - zone.z) < zone.radius - margin) {
      return true;
    }
  }
  return false;
}

namespace {
void save_user_zones() {
  nlohmann::json j = nlohmann::json::object();
  try {
    if (file_util::file_exists(user_zones_path().string())) {
      j = parse_commented_json(file_util::read_text_file(user_zones_path()), "user_zones.json");
    }
  } catch (const std::exception&) {
    j = nlohmann::json::object();
  }
  auto arr = nlohmann::json::array();
  for (const auto& z : zones()) {
    if (z.user) {
      arr.push_back({{"x", std::round(z.x * 10) / 10},
                     {"y", std::round(z.y * 10) / 10},
                     {"z", std::round(z.z * 10) / 10},
                     {"radius", z.radius},
                     {"paint", z.paint}});
      if (z.full_edge > 0.f) {
        arr.back()["edge"] = z.full_edge;
      }
      if (z.water > -999.f) {
        arr.back()["water"] = z.water;
      }
    }
  }
  j[game_version_names[g_game_version]] = arr;
  try {
    file_util::create_dir_if_needed_for_file(user_zones_path());
    file_util::write_text_file(user_zones_path(), j.dump(1));
  } catch (const std::exception& e) {
    lg::error("[enhanced] user_zones.json: {}", e.what());
  }
}

std::shared_ptr<GrassField> bake_user_field(size_t zi) {
  const Zone zone = zones()[zi];
  std::vector<GrassFloorNear> floors, grounds;
  {
    std::lock_guard<std::mutex> lock(g_floor_mutex);
    for (const auto& f : g_floors) {
      floors.push_back(f.floor);
      if (f.ground) {
        grounds.push_back(f.ground);
      }
    }
  }
  // (a level from scratch: only its own ground, the game's world under it doesn't count)
  if (g_enhanced_menu.blank_world) {
    floors.clear();
    floors.push_back([](float x, float z, float, float* y) {
      *y = enhanced_terrain_height(x / kMeter, z / kMeter) * kMeter;
      return true;
    });
  }
  if (floors.empty()) {
    return nullptr;
  }
  const float cx = zone.x * kMeter, cz = zone.z * kMeter, r = zone.radius * kMeter;
  auto field = std::make_shared<GrassField>();
  field->id = g_next_field++;
  field->n = (int)std::ceil(2.f * zone.radius / kStep) + 1;
  field->x0 = cx - r;
  field->z0 = cz - r;
  field->heights.assign(field->n * field->n, kNoFloor);
  // (each height the floor nearest its neighbor's: up and down the slopes from the middle's)
  int filled = 0;
  std::vector<float> row_ref(field->n, zone.y * kMeter);
  for (int k = 0; k < field->n; k++) {
    float ref = row_ref[0];
    for (int i = 0; i < field->n; i++) {
      const float x = field->x0 + i * kStep * kMeter, z = field->z0 + k * kStep * kMeter;
      const float want = i > 0 ? ref : row_ref[i];
      float best = 0, y;
      bool found = false;
      for (const auto& fl : floors) {
        if (fl(x, z, want, &y) && (!found || std::abs(y - want) < std::abs(best - want))) {
          best = y;
          found = true;
        }
      }
      // (a jump of more than 3 m: another layer, not this floor)
      if (found && std::abs(best - want) < 3.f * kMeter) {
        field->heights[k * field->n + i] = best;
        ref = best;
        row_ref[i] = best;
        filled++;
      } else {
        ref = row_ref[i];
      }
    }
  }
  // where a ground lies over this floor, up to 6 m above it (the dunes over the oasis' own ground
  // at its border; not a TIE: under a palm's leaves or a rock's overhang the grass stays): no grass,
  // bake_lush. Not a layer just over it (a decal, a path's strip: 25 cm)
  // (off: 5 to 90 ms a zone at every bake, 9 s of the loader's time in one session, for at most 1.6%
  // of a zone's spots, under the sand where they aren't seen)
  static const EnhancedTune k_cover("grass.cover", 0.f);
  int covered = 0;
  const auto cover_start = std::chrono::steady_clock::now();
  if (!grounds.empty() && k_cover > 0.f) {
    field->covered.assign(field->n * field->n, 0);
    for (int k = 0; k < field->n; k++) {
      for (int i = 0; i < field->n; i++) {
        const float h = field->heights[k * field->n + i];
        if (h <= kNoFloor) {
          continue;
        }
        const float x = field->x0 + i * kStep * kMeter, z = field->z0 + k * kStep * kMeter;
        for (const auto& g : grounds) {
          float y;
          // (the ground nearest 3 m above: one within 6 m over the floor is nearer than the floor)
          if (g(x, z, h + 3.f * kMeter, &y) && y > h + 0.25f * kMeter && y < h + 6.f * kMeter) {
            field->covered[k * field->n + i] = 1;
            covered++;
            break;
          }
        }
      }
    }
    if (!covered) {
      field->covered.clear();
    }
  }
  const float cover_ms =
      std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - cover_start).count();
  field->nt = (int)std::ceil(2.f * zone.radius / kTile);
  field->zone = zi;
  {
    Zone painted = zone;
    std::lock_guard<std::mutex> lock(g_paint_mutex);
    if (g_paint_version > 0) {
      painted.lush = g_paint_lush;
      painted.edge = g_paint_edge;
      painted.fade = g_paint_fade;
    }
    auto l = bake_lush(*field, painted);
    field->lush = std::move(l.spots);
    field->tile_lush = std::move(l.tiles);
  }
  field->cx = cx;
  field->cz = cz;
  field->radius = r;
  field->water = zone.water * kMeter;
  field->density = zone.density;
  lg::info("[enhanced] grass: the brush's zone {} at {:.0f}, {:.0f} baked ({} of {} heights on a floor, {} "
           "under another ground in {:.1f} ms, {} levels' floors)",
           zi, zone.x, zone.z, filled, field->n * field->n, covered, cover_ms, floors.size());
  // (test: JAK_ENHANCED_GRASS_PROBE="x0,z0,x1,z1[;...]" (m): along those lines, what each zone's
  // field has and the floors there: its height, its lushness, the highest floor of all and the
  // highest ground)
  for (const char* probe = std::getenv("JAK_ENHANCED_GRASS_PROBE"); probe && *probe;) {
    float px0 = 0, pz0 = 0, px1 = 0, pz1 = 0;
    if (std::sscanf(probe, "%f,%f,%f,%f", &px0, &pz0, &px1, &pz1) == 4) {
      for (int s = 0; s <= 16; s++) {
        const float x = (px0 + (px1 - px0) * s / 16.f) * kMeter, z = (pz0 + (pz1 - pz0) * s / 16.f) * kMeter;
        const int i = (int)std::lround((x - field->x0) / (kStep * kMeter));
        const int k = (int)std::lround((z - field->z0) / (kStep * kMeter));
        if (i < 0 || k < 0 || i >= field->n || k >= field->n) {
          continue;
        }
        float top = kNoFloor, ground_top = kNoFloor, y;
        for (const auto& fl : floors) {
          if (fl(x, z, 1e8f, &y)) {
            top = std::max(top, y);
          }
        }
        for (const auto& g : grounds) {
          if (g(x, z, 1e8f, &y)) {
            ground_top = std::max(ground_top, y);
          }
        }
        const size_t at = (size_t)k * field->n + i;
        lg::info("[enhanced] grass probe: zone {} at {:.1f} {:.1f}: height {:.2f} lush {:.2f} covered {} "
                 "top floor {:.2f} top ground {:.2f} (m)",
                 zi, x / kMeter, z / kMeter, field->heights[at] / kMeter, field->lush[at],
                 field->covered.empty() ? 0 : (int)field->covered[at], top / kMeter, ground_top / kMeter);
      }
    }
    probe = std::strchr(probe, ';');
    probe = probe ? probe + 1 : nullptr;
  }
  return field;
}
}  // namespace

void enhanced_grass_keep_floor(const std::string& level, GrassFloorNear floor, GrassFloorNear ground) {
  {
    std::lock_guard<std::mutex> lock(g_floor_mutex);
    g_floors.remove_if([&](const auto& f) { return f.level == level; });
    g_floors.push_back({level, std::move(floor), std::move(ground)});
    while (g_floors.size() > kKeptFloors) {
      g_floors.pop_front();
    }
  }
  // (the brush's zones near enough: baked again with this floor too)
  auto& all = zones();
  const size_t n = all.size();
  for (size_t zi = 0; zi < n; zi++) {
    if (all[zi].user) {
      bake_user_zone(zi);
    }
  }
}

bool enhanced_grass_add_zone(float x, float y, float z) {
  auto& all = zones();
  if (all.size() >= kMaxZones) {
    return false;
  }
  Zone zone;
  zone.user = true;
  zone.x = std::round(x * 10) / 10;
  zone.y = y;
  zone.z = std::round(z * 10) / 10;
  zone.radius = kUserRadius;
  zone.paint = fmt::format("user_{}_{:.0f}_{:.0f}", game_version_names[g_game_version], zone.x, zone.z);
  all.push_back(zone);
  save_user_zones();
  lg::info("[enhanced] grass: a new zone for the brush at {:.0f}, {:.0f} ({} m around)", zone.x, zone.z, kUserRadius);
  bake_user_zone(all.size() - 1);
  return true;
}

void enhanced_grass_counts(int* zone_count, int* user_zones, int* fields) {
  *zone_count = (int)zones().size();
  *user_zones = 0;
  for (const auto& z : zones()) {
    *user_zones += z.user;
  }
  std::lock_guard<std::mutex> lock(g_orphan_mutex);
  *fields = (int)g_orphans.size();
}

EnhancedGrassStyle enhanced_grass_style() {
  std::lock_guard<std::mutex> lock(g_style_mutex);
  return g_style;
}

void enhanced_set_grass_style(const EnhancedGrassStyle& style) {
  std::lock_guard<std::mutex> lock(g_style_mutex);
  g_style = style;
  g_style_loaded = true;
}

void enhanced_prepare_grass(tfrag3::Level& level, const std::string& name, const GrassFloor& floor) {
  for (size_t zi = 0; zi < zones().size(); zi++) {
    const auto& zone = zones()[zi];
    if (zone.user) {
      continue;  // (baked from the kept floors: enhanced_grass_keep_floor)
    }
    const float cx = zone.x * kMeter, cz = zone.z * kMeter, r = zone.radius * kMeter;
    // (any level's shrubs may draw a field baked in a level without any: the nearest tree)
    Host mine;
    for (size_t t = 0; t < level.shrub_trees.size(); t++) {
      const auto& verts = level.shrub_trees[t].unpacked.vertices;
      for (size_t v = 0; v < verts.size(); v += 3) {
        float d = std::hypot(verts[v].x - cx, verts[v].z - cz);
        if (d < mine.dist) {
          mine.tree = &level.shrub_trees[t];
          mine.dist = d;
          mine.tod = verts[v].color_index;
          for (int c = 0; c < 3; c++) {
            mine.base_rgb[c] = verts[v].rgba_base[c] / 255.f;
          }
        }
      }
    }
    if (mine.tree) {
      std::lock_guard<std::mutex> lock(g_orphan_mutex);
      auto& host = g_hosts[zi];
      if (mine.dist < host.dist) {
        host = mine;
      }
    }
    if (!zone.level.empty() && zone.level != name) {
      continue;
    }
    // the level's own floor over the zone (not just the height field under everything): a few
    // hundred spots
    int inside = 0, own = 0, any = 0;
    float lo = 1e30f, hi = -1e30f;
    for (int i = 0; i < 24; i++) {
      for (int k = 0; k < 24; k++) {
        float x = cx + ((i + 0.5f) / 24.f * 2.f - 1.f) * r;
        float z = cz + ((k + 0.5f) / 24.f * 2.f - 1.f) * r;
        if (std::hypot(x - cx, z - cz) > r) {
          continue;
        }
        inside++;
        float y;
        bool mine = false;
        bool got = floor(x, z, &y, &mine);
        any += got;
        if (got && (mine || zone.heightfield)) {
          own++;
          lo = std::min(lo, y);
          hi = std::max(hi, y);
        }
      }
    }
    if (own == 0) {
      if (any > 0) {
        lg::info("[enhanced] grass: zone {} over {}, but not on its own floor ({} of {} spots on the "
                 "height field)",
                 zi, name, any, inside);
      }
      continue;
    }
    lg::info("[enhanced] grass: zone {} in {}: {}% of it the level's floor, {:.1f} to {:.1f} m high", zi,
             name, 100 * own / std::max(inside, 1), lo / kMeter, hi / kMeter);
    if (own < inside / 4) {
      continue;  // (only its edge: another level has it)
    }
    // the shrub tree with a vertex nearest the middle draws it (its time of day colors); none: a
    // nearby level's (an orphan field)
    int best_tree = -1;
    const tfrag3::ShrubGpuVertex* best_vert = nullptr;
    float best = 1e30f;
    for (size_t t = 0; t < level.shrub_trees.size(); t++) {
      const auto& verts = level.shrub_trees[t].unpacked.vertices;
      for (size_t v = 0; v < verts.size(); v += 3) {
        float d = std::hypot(verts[v].x - cx, verts[v].z - cz);
        if (d < best) {
          best = d;
          best_tree = (int)t;
          best_vert = &verts[v];
        }
      }
    }
    if (zone.heightfield) {
      best_tree = -1;
    }
    if (best_tree >= 0 && level.shrub_trees[best_tree].enh_grass) {
      lg::warn("[enhanced] grass: zone {} shares its shrub tree with another, skipped", zi);
      continue;
    }
    auto field = std::make_shared<GrassField>();
    field->id = g_next_field++;
    field->n = (int)std::ceil(2.f * zone.radius / kStep) + 1;
    field->x0 = cx - r;
    field->z0 = cz - r;
    field->heights.assign(field->n * field->n, kNoFloor);
    int filled = 0;
    for (int k = 0; k < field->n; k++) {
      for (int i = 0; i < field->n; i++) {
        float y;
        bool mine = false;
        if (floor(field->x0 + i * kStep * kMeter, field->z0 + k * kStep * kMeter, &y, &mine)) {
          field->heights[k * field->n + i] = y;
          filled++;
        }
      }
    }
    // (where its floor is lowest: a pond's bed, to set the zone's water by)
    {
      float low = 1e30f;
      for (float h : field->heights) {
        if (h > kNoFloor) {
          low = std::min(low, h);
        }
      }
      double sx = 0, sz = 0;
      int cnt = 0;
      for (int k = 0; k < field->n; k++) {
        for (int i = 0; i < field->n; i++) {
          if (field->heights[k * field->n + i] < low + 1.5f * kMeter &&
              field->heights[k * field->n + i] > kNoFloor) {
            sx += field->x0 + i * kStep * kMeter;
            sz += field->z0 + k * kStep * kMeter;
            cnt++;
          }
        }
      }
      if (cnt) {
        lg::info("[enhanced] grass: zone {}: lowest floor {:.1f} m, its hollow around {:.0f}, {:.0f} m "
                 "({} heights within 1.5 m of it)",
                 zi, low / kMeter, sx / cnt / kMeter, sz / cnt / kMeter, cnt);
      }
    }
    field->nt = (int)std::ceil(2.f * zone.radius / kTile);
    field->zone = zi;
    {
      auto l = bake_lush(*field, zone);
      field->lush = std::move(l.spots);
      field->tile_lush = std::move(l.tiles);
    }
    field->cx = cx;
    field->cz = cz;
    field->radius = r;
    field->water = zone.water * kMeter;
    field->density = zone.density;
    if (best_tree < 0) {
      std::lock_guard<std::mutex> lock(g_orphan_mutex);
      g_orphans[zi] = field;
      lg::info("[enhanced] grass: zone {} baked in {} ({}x{} heights, {} with floor), no shrubs: drawn "
               "with the nearest level's",
               zi, name, field->n, field->n, filled);
      continue;
    }
    field->tod = best_vert->color_index;
    for (int c = 0; c < 3; c++) {
      field->base_rgb[c] = best_vert->rgba_base[c] / 255.f;
    }
    level.shrub_trees[best_tree].enh_grass = field;
    lg::info("[enhanced] grass: zone {} baked in {} ({}x{} heights, {} with floor), drawn with shrub "
             "tree {} ({:.1f} m from the middle)",
             zi, name, field->n, field->n, filled, best_tree, best / kMeter);
  }
}

void enhanced_grass_ground_fields(tfrag3::Level& level,
                                  const std::string& name,
                                  const float bounds[4],
                                  const GrassGround& ground) {
  if (level.shrub_trees.empty()) {
    return;
  }
  Timer timer;
  // 1: the grassy floor on a 2 m grid (the highest floor's texture)
  constexpr float kCell = 2.f;    // m
  constexpr float kSquare = 64.f;  // m, a field's side
  const float x0 = std::floor(bounds[0] / kMeter / kSquare) * kSquare;
  const float z0 = std::floor(bounds[1] / kMeter / kSquare) * kSquare;
  const int sq_x = std::max(0, (int)std::ceil((bounds[2] / kMeter - x0) / kSquare));
  const int sq_z = std::max(0, (int)std::ceil((bounds[3] / kMeter - z0) / kSquare));
  if (sq_x * sq_z == 0 || sq_x * sq_z > 4096) {
    return;
  }
  const int per = (int)(kSquare / kCell);
  const int gx = sq_x * per, gz = sq_z * per;
  std::vector<u8> grassy(gx * gz, 0);
  for (int k = 0; k < gz; k++) {
    for (int i = 0; i < gx; i++) {
      float y, rgb[3];
      float g = 0.f;
      if (ground((x0 + (i + 0.5f) * kCell) * kMeter, (z0 + (k + 0.5f) * kCell) * kMeter, &y, &g, rgb) &&
          g >= 0.5f) {
        grassy[k * gx + i] = 1;
      }
    }
  }
  // 2: a field for each 64 m square with enough of it (a patch of 160 m2 or more), heights and how
  // lush every half meter (grassy or not, softened over ~2 m so the edge thins out)
  constexpr int kMinCells = 40;
  int made = 0, cells_total = 0;
  std::vector<int> sq_cells(sq_x * sq_z, 0);
  for (int sk = 0; sk < sq_z; sk++) {
    for (int si = 0; si < sq_x; si++) {
      for (int k = sk * per; k < (sk + 1) * per; k++) {
        for (int i = si * per; i < (si + 1) * per; i++) {
          sq_cells[sk * sq_x + si] += grassy[k * gx + i];
        }
      }
    }
  }
  for (int sk = 0; sk < sq_z; sk++) {
    for (int si = 0; si < sq_x; si++) {
      const int cells = sq_cells[sk * sq_x + si];
      // (a square with a little of it, next to one with enough: a field too, or the grass running
      // across would stop at a straight line)
      bool next_to = false;
      for (int dk = -1; dk <= 1 && cells > 0 && cells < kMinCells; dk++) {
        for (int di = -1; di <= 1; di++) {
          const int ni = si + di, nk = sk + dk;
          if ((di || dk) && ni >= 0 && nk >= 0 && ni < sq_x && nk < sq_z &&
              sq_cells[nk * sq_x + ni] >= kMinCells) {
            next_to = true;
          }
        }
      }
      if (cells < kMinCells && !next_to) {
        continue;
      }
      const float cx = (x0 + (si + 0.5f) * kSquare) * kMeter, cz = (z0 + (sk + 0.5f) * kSquare) * kMeter;
      const float r = kSquare * 0.5f * kMeter;
      auto field = std::make_shared<GrassField>();
      field->id = g_next_field++;
      field->ground_class = true;
      field->n = (int)std::ceil(kSquare / kStep) + 1;
      field->x0 = cx - r;
      field->z0 = cz - r;
      field->heights.assign(field->n * field->n, kNoFloor);
      // (how grassy: also kMargin spots past the square's edge, so the blur below goes on into the
      // neighbor square as it does there: no straight cut or step of density at the 64 m edges)
      constexpr int kMargin = 4;
      const int ne = field->n + 2 * kMargin;
      std::vector<float> raw_e(ne * ne, 0.f);
      std::vector<u8> others(field->n * field->n, 0);  // (grass, but another field's)
      std::vector<std::array<float, 3>> floor_rgb(field->n * field->n, {-1.f, 0.f, 0.f});
      double rgb_sum[3] = {0, 0, 0};
      int rgb_count = 0;
      for (int ke = 0; ke < ne; ke++) {
        for (int ie = 0; ie < ne; ie++) {
          const int i = ie - kMargin, k = ke - kMargin;
          const bool inside = i >= 0 && k >= 0 && i < field->n && k < field->n;
          float y, rgb[3];
          float g = 0.f;
          if (ground(field->x0 + i * kStep * kMeter, field->z0 + k * kStep * kMeter, &y, &g, rgb)) {
            raw_e[ke * ne + ie] = std::abs(g);
            if (!inside) {
              continue;
            }
            others[k * field->n + i] = g < 0.f;
            field->heights[k * field->n + i] = y;
            if (g > 0.f) {
              for (int c = 0; c < 3; c++) {
                rgb_sum[c] += rgb[c];
                floor_rgb[k * field->n + i][c] = rgb[c];
              }
              rgb_count++;
            }
          }
        }
      }
      // (the blades the color of the grass texture under them)
      for (int c = 0; c < 3; c++) {
        field->color[c] = rgb_count ? (float)(rgb_sum[c] / rgb_count) : 0.3f;
      }
      // (a box blur 2 m wide, twice: the grass fades within a meter or two of its floor's edge)
      const int n = field->n;
      std::vector<float> tmp(raw_e.size());
      for (int pass = 0; pass < 2; pass++) {
        for (int k = 0; k < ne; k++) {
          for (int i = 0; i < ne; i++) {
            float s = 0;
            int c = 0;
            for (int d = -2; d <= 2; d++) {
              int ii = std::clamp(i + d, 0, ne - 1);
              s += raw_e[k * ne + ii];
              c++;
            }
            tmp[k * ne + i] = s / c;
          }
        }
        for (int k = 0; k < ne; k++) {
          for (int i = 0; i < ne; i++) {
            float s = 0;
            int c = 0;
            for (int d = -2; d <= 2; d++) {
              int kk = std::clamp(k + d, 0, ne - 1);
              s += tmp[kk * ne + i];
              c++;
            }
            raw_e[k * ne + i] = s / c;
          }
        }
      }
      std::vector<float> raw(n * n);
      for (int k = 0; k < n; k++) {
        for (int i = 0; i < n; i++) {
          raw[k * n + i] = raw_e[(k + kMargin) * ne + i + kMargin];
        }
      }
      field->lush.resize(raw.size());
      for (size_t q = 0; q < raw.size(); q++) {
        float t = std::clamp((raw[q] - 0.35f) / 0.6f, 0.f, 1.f);
        field->lush[q] = others[q] ? 0.f : t * t * (3.f - 2.f * t);
      }
      field->nt = (int)std::ceil(kSquare / kTile);
      field->tile_lush.assign(field->nt * field->nt, 0.f);
      for (int k = 0; k < n; k++) {
        for (int i = 0; i < n; i++) {
          const float fx = i * kStep / kTile, fz = k * kStep / kTile;
          for (int dz = -1; dz <= 0; dz++) {
            for (int dx = -1; dx <= 0; dx++) {
              int ti = (int)std::floor(fx + dx * 0.01f), tk = (int)std::floor(fz + dz * 0.01f);
              if (ti >= 0 && tk >= 0 && ti < field->nt && tk < field->nt) {
                auto& m = field->tile_lush[tk * field->nt + ti];
                m = std::max(m, field->lush[k * n + i]);
              }
            }
          }
        }
      }
      field->cx = cx;
      field->cz = cz;
      field->radius = r;
      field->water = -1e6f * kMeter;
      field->density = 1.f;
      // its light: the shrub tree with a vertex nearest the middle draws it, lit like one of that
      // tree's brighter vertices near it (not the nearest's alone: it may sit in a rock's shade)
      int best_tree = -1;
      float best = 1e30f;
      for (size_t t = 0; t < level.shrub_trees.size(); t++) {
        const auto& verts = level.shrub_trees[t].unpacked.vertices;
        for (size_t v = 0; v < verts.size(); v += 3) {
          float d = std::hypot(verts[v].x - cx, verts[v].z - cz);
          if (d < best) {
            best = d;
            best_tree = (int)t;
          }
        }
      }
      if (best_tree < 0) {
        continue;
      }
      auto& tree = level.shrub_trees[best_tree];
      {
        const auto& verts = tree.unpacked.vertices;
        const float reach = std::max(best + 8.f * kMeter, r);
        std::vector<std::pair<float, size_t>> order;
        for (size_t v = 0; v < verts.size(); v++) {
          if (std::hypot(verts[v].x - cx, verts[v].z - cz) < reach) {
            const auto* c = verts[v].rgba_base;
            float lum = 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
            if (g_game_version == GameVersion::Jak1 && tree.time_of_day_colors.color_count) {
              // (its shrubs' light is all in the hours' colors: by the base alone the pick was one
              // black at every hour, and so the blades whose floor isn't in view)
              float s = 0;
              for (int p = 0; p < 8; p++) {
                s += tree.time_of_day_colors.read(verts[v].color_index, p, 1);
              }
              lum *= s;
            }
            order.emplace_back(lum, v);
          }
        }
        if (order.empty()) {
          continue;
        }
        std::sort(order.begin(), order.end());
        const auto& vert = verts[order[order.size() * 3 / 4].second];
        field->tod = vert.color_index;
        for (int c = 0; c < 3; c++) {
          field->base_rgb[c] = vert.rgba_base[c] / 255.f;
        }
        // each spot's blade color: the floor's as drawn, over the light the blades get (the host
        // vertex's colors over the day, as shrub_grass.vert lights them: albedo * 2.2 * base lum *
        // tod * 4), so they come out the floor's own tone; packed 8 bits a channel, 0..2
        const auto& tod = tree.time_of_day_colors;
        float light[3];
        const float base = std::max(0.2126f * field->base_rgb[0] + 0.7152f * field->base_rgb[1] +
                                        0.0722f * field->base_rgb[2],
                                    0.05f);
        for (int c = 0; c < 3; c++) {
          float s = 0;
          for (int p = 0; p < 8; p++) {
            s += tod.color_count ? tod.read(vert.color_index, p, c) : 128;
          }
          light[c] = std::max(2.2f * base * 4.f * s / 8.f / 255.f, 0.02f);
        }
        field->color_packed.assign(floor_rgb.size(), 0.f);
        for (size_t q = 0; q < floor_rgb.size(); q++) {
          if (floor_rgb[q][0] < 0.f) {
            continue;
          }
          u32 packed = 0;
          for (int c = 0; c < 3; c++) {
            float a = std::clamp(floor_rgb[q][c] / light[c], 0.f, 2.f);
            packed |= (u32)std::lround(a * 127.5f) << (8 * c);
          }
          field->color_packed[q] = (float)packed;
        }
        for (int c = 0; c < 3; c++) {
          field->color[c] = std::min(field->color[c] / light[c], 2.f);
        }
      }
      if (!tree.enh_grass) {
        auto holder = std::make_shared<GrassField>();
        holder->ground_class = true;  // (n == 0: nothing of its own)
        tree.enh_grass = holder;
      }
      std::static_pointer_cast<GrassField>(tree.enh_grass)->ground.push_back(field);
      if (std::getenv("JAK_ENHANCED_GRASS_LOG")) {
        lg::info("[enhanced] grass: ground field at {:.0f} {:.0f} {:.0f} m, {} m2", cx / kMeter,
                  field->height_at(cx, cz) / kMeter, cz / kMeter, cells * kCell * kCell);
      }
      made++;
      cells_total += cells;
    }
  }
  lg::info("[enhanced] grass: {} grassy floor {:.0f} m2 in {} fields of {:.0f} m (ground class), {:.0f} ms",
           name, cells_total * kCell * kCell, made, kSquare, timer.getMs());
}

namespace {
// The frame so far (its color, mipmapped, and depth), copied before the first ground-class field
// draws: each blade takes the floor's color as drawn under its foot (shrub_grass.vert), not a
// color baked at load (the post lights the same texture olive in one spot, orange in another)
struct SceneCopy {
  GLuint fbo = 0, color = 0, depth = 0;
  GLuint nfbo = 0, normal = 0;  // (the normals: their length is the post's material tag)
  int w = 0, h = 0;
  u64 frame = ~0ull;
  bool ok = false;
};
SceneCopy g_scene;
constexpr int kSceneColorUnit = 11, kSceneDepthUnit = 12, kSceneNormalUnit = 13, kNoiseUnit = 14;

bool copy_scene(SharedRenderState* render_state) {
  auto& s = g_scene;
  if (s.frame == render_state->frame_idx) {
    return s.ok;
  }
  s.frame = render_state->frame_idx;
  s.ok = false;
  // (only into the frame itself: not a reflection's or a shadow's target)
  GLint bound = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &bound);
  if ((GLuint)bound != render_state->render_fb) {
    return false;
  }
  const int full_w = render_state->render_fb_w, full_h = render_state->render_fb_h;
  if (full_w <= 0 || full_h <= 0) {
    return false;
  }
  // (Jak 1's lawns take the floor's color blurred over 16 pixels: a quarter of the size does, the
  // whole copy cost as much as their blades. Not with MSAA: a resolve can't scale too)
  GLint samples = 0;
  glGetIntegerv(GL_SAMPLES, &samples);
  const int div = render_state->version != GameVersion::Jak3 && samples <= 1 ? 4 : 1;
  const int w = std::max(1, full_w / div), h = std::max(1, full_h / div);
  if (!s.fbo || w != s.w || h != s.h) {
    if (!s.fbo) {
      glGenFramebuffers(1, &s.fbo);
      glGenTextures(1, &s.color);
      glGenTextures(1, &s.depth);
    }
    s.w = w;
    s.h = h;
    glBindTexture(GL_TEXTURE_2D, s.color);
    const int levels = 1 + (int)std::floor(std::log2((float)std::max(w, h)));
    for (int l = 0; l < levels; l++) {
      glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA16F, std::max(1, w >> l), std::max(1, h >> l), 0, GL_RGBA,
                   GL_FLOAT, nullptr);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, s.depth);
    // (the render buffer's format: a depth blit needs the same on both sides)
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH24_STENCIL8, w, h, 0, GL_DEPTH_STENCIL,
                 GL_UNSIGNED_INT_24_8, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER, s.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s.color, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, s.depth, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (!s.nfbo) {
      glGenFramebuffers(1, &s.nfbo);
      glGenTextures(1, &s.normal);
    }
    glBindTexture(GL_TEXTURE_2D, s.normal);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER, s.nfbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s.normal, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    complete = complete && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, render_state->render_fb);
    if (!complete) {
      lg::warn("[enhanced] grass: scene copy framebuffer incomplete");
      glDeleteFramebuffers(1, &s.fbo);
      s.fbo = 0;
      return false;
    }
  }
  // (and for msaa, resolves it)
  glBindFramebuffer(GL_READ_FRAMEBUFFER, render_state->render_fb);
  glReadBuffer(GL_COLOR_ATTACHMENT0);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s.fbo);
  glBlitFramebuffer(0, 0, full_w, full_h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, div > 1 ? GL_LINEAR : GL_NEAREST);
  glBlitFramebuffer(0, 0, full_w, full_h, 0, 0, w, h, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
  glReadBuffer(GL_COLOR_ATTACHMENT1);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s.nfbo);
  glBlitFramebuffer(0, 0, full_w, full_h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  glReadBuffer(GL_COLOR_ATTACHMENT0);
  glBindFramebuffer(GL_FRAMEBUFFER, render_state->render_fb);
  glActiveTexture(GL_TEXTURE0 + kSceneColorUnit);
  glBindTexture(GL_TEXTURE_2D, s.color);
  glGenerateMipmap(GL_TEXTURE_2D);
  glActiveTexture(GL_TEXTURE0);
  s.ok = true;
  return true;
}

struct LateField {
  std::shared_ptr<const GrassField> field;
  int tod;
  float base_rgb[3];
  const tfrag3::ShrubTree* tree;
  TfragRenderSettings settings;
  float density_mul;
  GLuint tod_tex;
};
std::vector<LateField> g_late;
u64 g_late_frame = ~0ull;

void draw_field(const std::shared_ptr<const GrassField>& fp,
                int tod,
                const float* base_rgb,
                const tfrag3::ShrubTree& tree,
                const TfragRenderSettings& settings,
                SharedRenderState* render_state,
                ScopedProfilerNode& prof,
                float density_mul = 1.f) {
  const auto& f = *fp;
  const auto& cam = settings.camera.trans;
  const bool is_lawn = render_state->version != GameVersion::Jak3 && f.ground_class;
  static const EnhancedTune k_lawn_reach("grass.lawn_reach_m", kLawnReach);
  std::array<float, 3> reach = kReach;
  if (is_lawn) {
    reach[2] = std::max((float)k_lawn_reach, 30.f);
    reach[1] = std::min(reach[1], 0.8f * reach[2]);
    reach[0] = std::min(reach[0], 0.8f * reach[1]);
  }
  if (f.n == 0 || std::hypot(cam.x() - f.cx, cam.z() - f.cz) > f.radius + reach[2] * kMeter) {
    return;
  }
  using clock = std::chrono::steady_clock;
  static const auto start = clock::now();
  const float now = std::chrono::duration<float>(clock::now() - start).count();
  auto& fgl = field_gl(fp, now);
  const auto& tile_lush = fgl.tile_lush.empty() ? f.tile_lush : fgl.tile_lush;
  const float step = kStep * kMeter;
  // (its ground darkened under it by the composite, so gaps between blades don't show bare sand;
  // one field a frame: not the ground-class ones, whose floor is a grass texture already and whose
  // squares would show the one darkened)
  if (!f.ground_class) {
    auto& gg = g_enhanced_grass_ground;
    gg.zone[0] = f.cx / kMeter;
    gg.zone[1] = f.cz / kMeter;
    gg.zone[2] = f.radius / kMeter;
    gg.zone[3] = f.density * g_enhanced_grass;
    gg.water = f.water / kMeter;
    gg.frame = render_state->frame_idx;
    gg.tex = fgl.tex;
    // (the texture's texels sit on the heights: its corner half a step before the first)
    gg.field[0] = (f.x0 - step * 0.5f) / kMeter;
    gg.field[1] = (f.z0 - step * 0.5f) / kMeter;
    gg.field[2] = f.n * kStep;
  }

  if (is_lawn && !g_lawns.count(f.id)) {
    g_lawns[f.id] = fp;
    g_lawns_version++;
  }

  // the tiles near and in view, each with its level of detail (by its nearest point)
  const float tile = kTile * kMeter;
  const int nt = f.nt;
  for (auto& lod_tiles : g_gl.tiles) {
    for (auto& t : lod_tiles) {
      t.clear();
    }
  }
  // (the blades' reach by their rank, as shrub_grass.vert's reach_of / rank_of: the levels' reaches
  // at the ranks where their blades end, log-interpolated; v2 only: the old grass's blades reach
  // as far as their level. grass.by_reach 0: every tile all its level's blades, as before)
  static const EnhancedTune k_by_reach("grass.by_reach", 1.f);
  static const EnhancedTune k_v2("shaders.tune_grass_v2", 1.f);
  static const EnhancedTune k_lod_near("shaders.tune_grass_lod_near", 18.f);
  const bool by_reach = k_by_reach > 0.5f && k_v2 > 0.5f;
  const float reach_log[4] = {std::log(reach[2] * kMeter), std::log(reach[1] * kMeter),
                              std::log(reach[0] * kMeter),
                              std::log(std::max((float)k_lod_near, 0.1f) * kMeter)};
  const float k2 = (float)kBlades[2] / kBlades[0], k1 = (float)kBlades[1] / kBlades[0];
  // (a brush zone's field is its circle: a later zone leaves an earlier one's circle alone
  // (bake_lush), the brush makes a new zone outside them, but the heights and the strokes fill the
  // whole square around it: in its corners the neighbor zones' blades were drawn twice, the same
  // ones on the same spots. Only the tiles within the circle, and the strokes' fade past it)
  static const EnhancedTune k_zone_clip("grass.zone_clip", 1.f);
  const bool clip = !f.ground_class && f.zone < zones().size() && zones()[f.zone].user &&
                    k_zone_clip > 0.5f;
  const float clip_r = f.radius + (f.zone < zones().size() ? zones()[f.zone].fade : 12.f) * kMeter;
  for (int i = 0; i < nt; i++) {
    for (int k = 0; k < nt; k++) {
      float x0 = f.cx - f.radius + i * tile, z0 = f.cz - f.radius + k * tile;
      float mx = x0 + tile * 0.5f, mz = z0 + tile * 0.5f;
      // (none of it there)
      if (tile_lush[k * nt + i] < 0.02f) {
        continue;
      }
      if (clip && std::hypot(std::max(std::abs(mx - f.cx) - tile * 0.5f, 0.f),
                             std::max(std::abs(mz - f.cz) - tile * 0.5f, 0.f)) > clip_r) {
        continue;
      }
      float y = f.height_at(mx, mz);
      for (int c = 0; c < 4 && y <= kNoFloor; c++) {
        y = f.height_at(x0 + (c & 1) * tile, z0 + (c >> 1) * tile);
      }
      if (y <= kNoFloor) {
        continue;
      }
      float dx = std::max({x0 - cam.x(), 0.f, cam.x() - (x0 + tile)});
      float dz = std::max({z0 - cam.z(), 0.f, cam.z() - (z0 + tile)});
      float dy = std::max(std::abs(cam.y() - y) - 1.f * kMeter, 0.f);
      float d = std::sqrt(dx * dx + dz * dz + dy * dy);
      int lod = d < reach[0] * kMeter ? 0 : d < reach[1] * kMeter ? 1 : d < reach[2] * kMeter ? 2 : 3;
      if (lod > 2) {
        continue;
      }
      math::Vector4f sphere(mx, y + 0.4f * kMeter, mz, tile * 0.71f + 1.f * kMeter);
      if (!sphere_in_view_ref(sphere, settings.camera.planes)) {
        continue;
      }
      int step = 0;
      if (by_reach) {
        // (the blades that can show: those whose reach is past the tile's nearest point, level
        // with the camera at the least (no blade is nearer than that; a blade is drawn up to
        // 12% of a clump's cell off its tile); the smallest count that has them all)
        const float flat = std::max(std::sqrt(dx * dx + dz * dz) - 0.25f * kMeter, 1.f);
        const float l = std::log(flat);
        const float rank =
            l >= reach_log[1]   ? k2 * (reach_log[0] - l) / (reach_log[0] - reach_log[1])
            : l >= reach_log[2] ? k2 + (k1 - k2) * (reach_log[1] - l) / (reach_log[1] - reach_log[2])
                                : k1 + (1.f - k1) * (reach_log[2] - l) /
                                           std::max(reach_log[2] - reach_log[3], 1e-3f);
        const int need = (int)std::ceil(std::clamp(rank, 0.f, 1.f) * kBlades[0]) + 2;
        while (step + 1 < kCountSteps && kCounts[lod][step + 1] >= need) {
          step++;
        }
      }
      g_gl.tiles[lod][step].emplace_back(x0, z0, (float)lod, 0.f);
    }
  }
  g_gl.all.clear();
  for (const auto& lod_tiles : g_gl.tiles) {
    for (const auto& t : lod_tiles) {
      g_gl.all.insert(g_gl.all.end(), t.begin(), t.end());
    }
  }
  if (g_gl.all.empty() || !render_state->shaders[ShaderId::SHRUB_GRASS].okay()) {
    return;
  }

  if (!g_gl.made) {
    make_gl();
  }
  static EnhancedGpuSpan span("grass");
  EnhancedGpuSpan::Scope span_scope(span, render_state->frame_idx);
  GLuint heights = fgl.tex;
  // (ground-class fields: the floor's color as drawn, from the frame so far)
  static const EnhancedTune k_screen("grass.ground_screen", 1.f);
  const bool screen = f.ground_class && k_screen > 0.f && copy_scene(render_state);
  auto& sh = render_state->shaders[ShaderId::SHRUB_GRASS];
  first_tfrag_draw_setup(settings.camera, render_state, ShaderId::SHRUB_GRASS);
  const auto id = sh.id();
  glActiveTexture(GL_TEXTURE3);
  glBindTexture(GL_TEXTURE_2D, heights);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, g_gl.white);
  glUniform1i(glGetUniformLocation(id, "tex_T3"), 3);
  glUniform1i(glGetUniformLocation(id, "tex_T10"), 10);
  glUniform1i(glGetUniformLocation(id, "enh_scene_color"), kSceneColorUnit);
  glUniform1i(glGetUniformLocation(id, "enh_scene_depth"), kSceneDepthUnit);
  glUniform1i(glGetUniformLocation(id, "enh_scene_normal"), kSceneNormalUnit);
  glUniform1f(glGetUniformLocation(id, "enh_screen"), screen ? (float)k_screen : 0.f);
  {
    // (the blades the floor's material for the post: its tag, read under each foot)
    // (Jak 1's lawns: plain, as their floor, also where it isn't in view)
    static const EnhancedTune k_tag("grass.ground_tag", 1.f);
    glUniform1f(glGetUniformLocation(id, "enh_tag_len"),
                screen && k_tag > 0.f ? (is_lawn ? 1.f : 0.97f) : 0.f);
    // (and lit nearly as it: with their own faces' normals the near blades were in the shade against
    // the sun)
    static const EnhancedTune k_normal("grass.lawn_normal", 1.f);
    glUniform1f(glGetUniformLocation(id, "enh_own_normal"), is_lawn && screen ? (float)k_normal : 0.f);
  }
  {
    // (without the frame's copy: a plain texture on its units, not what the post left there. A
    // shadow map (depth compare on) under these samplers is undefined behavior to the driver, which
    // said so for every draw: thousands of warnings a minute in the log over a painted meadow)
    glActiveTexture(GL_TEXTURE0 + kSceneColorUnit);
    glBindTexture(GL_TEXTURE_2D, screen ? g_scene.color : g_gl.white);
    glActiveTexture(GL_TEXTURE0 + kSceneDepthUnit);
    glBindTexture(GL_TEXTURE_2D, screen ? g_scene.depth : g_gl.white);
    glActiveTexture(GL_TEXTURE0 + kSceneNormalUnit);
    glBindTexture(GL_TEXTURE_2D, screen ? g_scene.normal : g_gl.white);
    glActiveTexture(GL_TEXTURE0);
  }
  glUniform1f(glGetUniformLocation(id, "enh_tile"), tile);
  glUniform4f(glGetUniformLocation(id, "enh_field"), f.x0 - step * 0.5f, f.z0 - step * 0.5f,
              f.n * step, f.water);
  glUniform4f(glGetUniformLocation(id, "enh_zone"), f.cx, f.cz, f.radius,
              f.density * g_enhanced_grass);
  glUniform3f(glGetUniformLocation(id, "enh_counts"), (float)kBlades[0], (float)kBlades[1],
              (float)kBlades[2]);
  glUniform3f(glGetUniformLocation(id, "enh_reach"), reach[0] * kMeter, reach[1] * kMeter,
              reach[2] * kMeter);
  glUniform1i(glGetUniformLocation(id, "enh_tod"), tod);
  glUniform3f(glGetUniformLocation(id, "enh_base_rgb"), base_rgb[0], base_rgb[1], base_rgb[2]);
  {
    // (the painted grass's look: the listed fields' too, they're painted the same way)
    auto s = enhanced_grass_style();
    if (f.ground_class) {
      // (the ground's own color, not the painted green, the tips a little paler; shorter than a
      // meadow's, so the floor's own texture shows between them)
      static const EnhancedTune k_height("grass.ground_height", 0.6f);
      static const EnhancedTune k_dry("grass.ground_dry", 1.25f);
      // (each spot's color is the floor's there, shrub_grass.vert reads it: a tint over it)
      static const EnhancedTune k_tint("grass.ground_tint", {1.7f, 1.7f, 1.7f});
      static const EnhancedTune k_width("grass.ground_width", 0.6f);
      s.height = k_height;
      s.width = k_width;
      for (int c = 0; c < 3; c++) {
        s.color[c] = f.color[c] * k_tint[c];
        s.dry[c] = std::min(s.color[c] * k_dry + 0.04f, 1.f);
      }
      s.density = 1.f;
    }
    // (the shore: Jak 3's zones only, the oasis's meadow has its water line 12 m up the banks
    // of its pond (no grass on the sand below); Jak 1's and 2's keep their hard line at the water)
    static const EnhancedTune k_shore("grass.shore", 1.2f);  // m of height
    const float shore = render_state->version == GameVersion::Jak3 && f.water > -900.f * kMeter
                            ? std::max((float)k_shore, 0.f) * kMeter
                            : 0.f;
    // (under the snow's weight: only tips stand out of it)
    s.height /= 1.f + 3.5f * enhanced_snow_depth_now();
    glUniform1f(glGetUniformLocation(id, "enh_snow"), enhanced_snow_cover_now());
    glUniform4f(glGetUniformLocation(id, "enh_style"), s.height, s.width, s.wind, shore);
    {
      static const EnhancedTune k_tint("grass.ground_tint", {1.7f, 1.7f, 1.7f});
      static const EnhancedTune k_spot("grass.ground_spot", 1.f);  // 0: the field's mean color
      glUniform4f(glGetUniformLocation(id, "enh_grass_ground"), k_tint[0], k_tint[1], k_tint[2],
                  f.ground_class && !f.color_packed.empty() ? (float)k_spot : 0.f);
    }
    glUniform3f(glGetUniformLocation(id, "enh_grass_color"), s.color[0], s.color[1], s.color[2]);
    glUniform3f(glGetUniformLocation(id, "enh_grass_dry"), s.dry[0], s.dry[1], s.dry[2]);
    glUniform4f(glGetUniformLocation(id, "enh_zone"), f.cx, f.cz, f.radius,
                std::min(f.density * s.density * density_mul, 1.f) * g_enhanced_grass);
  }
  {
    // (test: grass.test_time >= 0 holds the blades' clock there: two variants photographed with
    // the wind's sway frozen can be compared pixel by pixel)
    static const EnhancedTune k_test_time("grass.test_time", -1.f);
    glUniform1f(glGetUniformLocation(id, "enh_time"), k_test_time >= 0.f ? (float)k_test_time : now);
  }
  glUniform1f(glGetUniformLocation(id, "enh_wind"),
              g_enhanced_wind.enabled ? g_enhanced_wind.now() : 0.f);
  const auto& pl = g_enhanced_player;
  glUniform4f(glGetUniformLocation(id, "enh_player"), pl.pos[0], pl.pos[1], pl.pos[2],
              pl.valid && g_enhanced_wind.push ? g_enhanced_wind.push_radius * kMeter : 0.f);
  const auto ps = enhanced_pushers_now();
  const int pushers = g_enhanced_wind.push ? ps.count : 0;
  glUniform1i(glGetUniformLocation(id, "enh_pusher_count"), pushers);
  if (pushers > 0) {
    glUniform4fv(glGetUniformLocation(id, "enh_pushers"), pushers, &ps.pos[0][0]);
  }
  float crush[4] = {};
  GLuint crush_tex = g_enhanced_wind.push ? enhanced_crush_map(crush) : 0;
  glUniform4f(glGetUniformLocation(id, "enh_crush"), crush[0], crush[1], crush[2],
              crush_tex ? crush[3] : 0.f);
  glUniform1i(glGetUniformLocation(id, "tex_T4"), 4);
  glActiveTexture(GL_TEXTURE4);
  glBindTexture(GL_TEXTURE_2D, crush_tex);
  // (the noise: unit 14, which the post binds again for its own passes)
  glUniform1i(glGetUniformLocation(id, "enh_noise"), kNoiseUnit);
  glActiveTexture(GL_TEXTURE0 + kNoiseUnit);
  glBindTexture(GL_TEXTURE_2D, g_gl.noise);
  glActiveTexture(GL_TEXTURE0);
  glUniform1f(glGetUniformLocation(id, "enh_ground_class"), f.ground_class ? 1.f : 0.f);
  // (drawn like the tree's grass: its first cutout draw's settings, then solid)
  DrawMode mode;
  bool found = false;
  for (const auto& draw : tree.static_draws) {
    if (draw.mode.get_at_enable()) {
      mode = draw.mode;
      found = true;
      break;
    }
  }
  if (!found && !tree.static_draws.empty()) {
    mode = tree.static_draws[0].mode;
  }
  setup_tfrag_shader(render_state, mode, ShaderId::SHRUB_GRASS);
  glUniform1f(glGetUniformLocation(id, "alpha_min"), 0.f);
  glUniform1f(glGetUniformLocation(id, "alpha_max"), 10.f);
  glUniform2f(glGetUniformLocation(id, "enh_lod"), 0.f, 0.f);
  glUniform1f(glGetUniformLocation(id, "enh_foliage"), 1.f);
  glUniform1f(glGetUniformLocation(id, "enh_stone"), 0.f);
  glUniform1f(glGetUniformLocation(id, "enh_wet"), g_enhanced_wind.wet);
  glDisable(GL_BLEND);
  glDisable(GL_CULL_FACE);
  glDepthMask(GL_TRUE);
  glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glColorMaski(2, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);  // (the ground's albedo kept)
  float lawn[4] = {0.f, 0.f, 0.f, 0.f};
  if (is_lawn) {
    // (Jak 1's lawns: how bright over the floor, the same for blades whose floor isn't in view,
    // saturation, ceiling; by day the post shades the blades more than the flat floor, by night it
    // doesn't. The day as the game's palettes have it, 6-7 to 18-19)
    static const EnhancedTune k_day("grass.lawn", {0.9f, 0.85f, 0.82f, 0.75f});
    static const EnhancedTune k_night("grass.lawn_night", {0.9f, 0.6f, 0.82f, 0.7f});
    float hour;
    {
      std::lock_guard<std::mutex> lock(g_enhanced_scene.mutex);
      hour = g_enhanced_scene.hour;
    }
    const float day = std::clamp(std::min(hour - 6.f, 19.f - hour), 0.f, 1.f);
    for (int c = 0; c < 4; c++) {
      lawn[c] = k_night[c] + (k_day[c] - k_night[c]) * day;
    }
  }
  glUniform4fv(glGetUniformLocation(id, "enh_lawn"), 1, lawn);

  glBindVertexArray(g_gl.vao);
  glBindBuffer(GL_ARRAY_BUFFER, g_gl.vbo);
  glBufferData(GL_ARRAY_BUFFER, g_gl.all.size() * sizeof(math::Vector4f), g_gl.all.data(),
               GL_STREAM_DRAW);
  glDisable(GL_PRIMITIVE_RESTART);
  // (tests, live: grass.test_lods: a mask of the levels drawn, 7 all; grass.test_discard 1: the
  // blades' vertices only, nothing rasterized: the span's time is then the vertex work alone)
  static const EnhancedTune k_test_lods("grass.test_lods", 7.f);
  static const EnhancedTune k_test_discard("grass.test_discard", 0.f);
  const int lod_mask = (int)(float)k_test_lods;
  const bool discard = k_test_discard > 0.5f;
  if (discard) {
    glEnable(GL_RASTERIZER_DISCARD);
  }
  size_t offset = 0;
  const GLint blades_loc = glGetUniformLocation(id, "enh_blades");
  const GLint segs_loc = glGetUniformLocation(id, "enh_segs");
  const auto& segs = is_lawn ? kLawnSegs : kSegs;
  for (int lod = 0; lod < 3; lod++) {
    glUniform1i(segs_loc, segs[lod]);
    for (int step = 0; step < kCountSteps; step++) {
      const size_t count = g_gl.tiles[lod][step].size();
      if (!count) {
        continue;
      }
      if (!(lod_mask & (1 << lod))) {
        offset += count;
        continue;
      }
      const int blades = kCounts[lod][step];
      glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(math::Vector4f),
                            (void*)(offset * sizeof(math::Vector4f)));
      glVertexAttribDivisor(0, blades);
      glUniform1i(blades_loc, blades);
      glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 2 * segs[lod] + 1, count * blades);
      prof.add_draw_call();
      prof.add_tri(count * blades * (2 * segs[lod] - 1));
      span.count(count * blades);
      offset += count;
    }
  }
  if (discard) {
    glDisable(GL_RASTERIZER_DISCARD);
  }
  glEnable(GL_PRIMITIVE_RESTART);
  glBindVertexArray(0);
}
}  // namespace

void enhanced_draw_grass(const tfrag3::ShrubTree& tree,
                         const TfragRenderSettings& settings,
                         SharedRenderState* render_state,
                         ScopedProfilerNode& prof) {
  if (g_enhanced_grass <= 0.f) {
    return;
  }
  // (test: grass.test_off 1 draws no dense grass, for its cost on/off in one run)
  static const EnhancedTune k_test_off("grass.test_off", 0.f);
  if (k_test_off > 0.5f) {
    return;
  }
  if (tree.enh_grass && !g_enhanced_menu.blank_world) {
    auto f = std::static_pointer_cast<const GrassField>(tree.enh_grass);
    draw_field(f, f->tod, f->base_rgb, tree, settings, render_state, prof);
    // the ground-class fields (grass.ground: 0 off, else their density, times the zones'). On:
    // forest only in Jak 3 (no grassy floor texture in Haven, Spargus or the desert); at 640x360
    // uncapped 176 -> 169 fps, capped 60 either way
    static const EnhancedTune k_ground("grass.ground", 1.f);
    // (late: after the level's blended tfrag, whose layers over the floor (the forest's pale
    // olive) the blades' color copy has to see; drawn now they'd also hide those layers' patches)
    static const EnhancedTune k_late("grass.ground_late", 1.f);
    // (Jak 1's lawns are extra plants like its tufts: the menu's Vegetation, none on Classic and
    // Performance, half of them on Moderate)
    const float ground = render_state->version == GameVersion::Jak3 ? (float)k_ground
                                                                    : k_ground * 0.5f * g_enhanced_vegetation;
    if (ground > 0.f) {
      for (const auto& g : f->ground) {
        if (k_late > 0.f) {
          if (g_late_frame != render_state->frame_idx) {
            g_late.clear();
            g_late_frame = render_state->frame_idx;
          }
          LateField l{g, g->tod, {g->base_rgb[0], g->base_rgb[1], g->base_rgb[2]}, &tree, settings, ground, 0};
          // (the tree's time of day texture, bound now: the flush binds it again)
          GLint tod_tex = 0;
          glActiveTexture(GL_TEXTURE10);
          glGetIntegerv(GL_TEXTURE_BINDING_1D, &tod_tex);
          glActiveTexture(GL_TEXTURE0);
          l.tod_tex = (GLuint)tod_tex;
          g_late.push_back(std::move(l));
        } else {
          draw_field(g, g->tod, g->base_rgb, tree, settings, render_state, prof, ground);
        }
      }
    }
  }
  // (the orphan fields this tree hosts; the brush's fields: drawn with the first tree drawn this
  // frame, lit by its time of day colors)
  std::vector<std::pair<std::shared_ptr<GrassField>, Host>> orphans;
  {
    std::lock_guard<std::mutex> lock(g_orphan_mutex);
    const auto& all = zones();
    for (const auto& [zi, field] : g_orphans) {
      if (zi < all.size() && all[zi].user) {
        auto& last = g_user_drawn[zi];
        if (last == render_state->frame_idx) {
          continue;
        }
        last = render_state->frame_idx;
        Host h;
        h.tree = &tree;
        // (not just any vertex's colors: a shrub's first one can be in the dark under a rock, and
        // the grass would come out black. One of the tree's bright ones)
        static std::map<const tfrag3::ShrubTree*, std::pair<int, std::array<float, 3>>> lit;
        auto found = lit.find(&tree);
        if (found == lit.end()) {
          const auto& verts = tree.unpacked.vertices;
          std::vector<std::pair<float, size_t>> order;
          const size_t stride = std::max<size_t>(1, verts.size() / 4096);
          for (size_t v = 0; v < verts.size(); v += stride) {
            const auto* c = verts[v].rgba_base;
            order.emplace_back(0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2], v);
          }
          std::pair<int, std::array<float, 3>> pick = {0, {0.5f, 0.5f, 0.5f}};
          if (!order.empty()) {
            std::sort(order.begin(), order.end());
            const auto& vert = verts[order[order.size() * 3 / 4].second];
            pick.first = vert.color_index;
            for (int c = 0; c < 3; c++) {
              pick.second[c] = vert.rgba_base[c] / 255.f;
            }
          }
          found = lit.emplace(&tree, pick).first;
        }
        h.tod = found->second.first;
        for (int c = 0; c < 3; c++) {
          h.base_rgb[c] = found->second.second[c];
        }
        orphans.emplace_back(field, h);
        continue;
      }
      auto it = g_hosts.find(zi);
      if (it != g_hosts.end() && it->second.tree == &tree) {
        orphans.emplace_back(field, it->second);
      }
    }
  }
  for (const auto& [field, host] : orphans) {
    draw_field(field, host.tod, host.base_rgb, tree, settings, render_state, prof);
  }
}

void enhanced_flush_ground_grass(SharedRenderState* render_state, ScopedProfilerNode& prof) {
  if (g_late.empty()) {
    return;
  }
  if (g_late_frame != render_state->frame_idx) {
    g_late.clear();
    return;
  }
  // (a fresh copy of the frame: this level's blended layers are in it now)
  g_scene.frame = ~0ull;
  // (Jak 1's lawns: the blades write their normals too, or the floor's relief showed through them)
  const bool lawns = render_state->version != GameVersion::Jak3;
  std::unique_ptr<EnhancedNormalTarget> normals;
  if (lawns) {
    normals = std::make_unique<EnhancedNormalTarget>();
  }
  for (const auto& l : g_late) {
    glActiveTexture(GL_TEXTURE10);
    glBindTexture(GL_TEXTURE_1D, l.tod_tex);
    glActiveTexture(GL_TEXTURE0);
    draw_field(l.field, l.tod, l.base_rgb, *l.tree, l.settings, render_state, prof, l.density_mul);
  }
  g_late.clear();
  if (lawns) {
    // (the albedo's mask, off for the blades: what's drawn next may not set it)
    normals.reset();
    glColorMaski(2, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  }
  glBindVertexArray(0);
}