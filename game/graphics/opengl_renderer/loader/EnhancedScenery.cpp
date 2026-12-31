#include "EnhancedScenery.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <future>
#include <map>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include "common/log/log.h"
#include "common/util/FileUtil.h"
#include "common/util/gltf_util.h"
#include "common/util/json_util.h"
#include "common/versions/versions.h"

#include "game/graphics/enhanced_state.h"
#include "game/graphics/opengl_renderer/BucketRenderer.h"
#include "game/graphics/opengl_renderer/EnhancedGpuSpan.h"
#include "game/graphics/opengl_renderer/EnhancedPost.h"
#include "game/graphics/opengl_renderer/EnhancedTune.h"
#include "game/graphics/opengl_renderer/loader/EnhancedTerrain.h"
#include "game/graphics/opengl_renderer/loader/EnhancedVegetation.h"
#include "game/graphics/pipelines/opengl.h"
#include "game/runtime.h"

#include "third-party/meshoptimizer/meshoptimizer.h"
#include "third-party/stb_image/stb_image.h"

float g_enhanced_scenery_dist = [] {
  const char* env = std::getenv("JAK_ENHANCED_SCENERY");
  return env ? std::clamp((float)std::atof(env), 0.f, 200.f) : 60.f;
}();
float g_enhanced_scenery_scale = 1.f;

namespace {

constexpr float kMeter = 4096.f;
constexpr int kFarLods = 1;  // far versions per model, each drawn over one more detailed distance
constexpr float kImpReach = 500.f;  // m: the impostors (past the far versions) reach this far
// m: a tree's model with a far picture never turns back into the game's own tree while it can be made
// out. Over the crossfade both show, each through the other's holes: not seen on a rock, on a tree of
// another shape a doubled, stippled one (there are at most some hundreds: a quad each)
constexpr float kTreeReach = 1500.f;
constexpr float kTiltedReach = 250.f;  // m: how far a tilted copy keeps its far version
constexpr float kThinKeep = 0.5f;  // the share of impostors left at kImpReach (thinned from half way)
constexpr int kImpGrid = 12;  // impostor atlas: views per side (tools/blender/grass_variants.py)
constexpr float kFarReach = 1.f + kFarLods;  // so they reach this many times the detailed distance
constexpr int kImp = kFarLods + 1;  // the version that's the impostor
constexpr int kCoarse = kImp + 1;   // the coarse version (Mesh::coarse) of a tilted copy, far out
constexpr float kCoarseShare = 0.15f;  // its triangles: this share of the last far version's
constexpr float kPlacedReach = 400.f;  // m: how far the objects placed by hand are drawn
constexpr float kPlacedSize = 4.f;  // m: placed objects wider than this keep each version for longer

using Vec3 = math::Vector3f;

u32 pack_normal(const Vec3& n) {
  auto c = [](float f) { return (u32)(std::lround(std::clamp(f, -1.f, 1.f) * 511.f) & 0x3ff); };
  return c(n.x()) | (c(n.y()) << 10) | (c(n.z()) << 20);
}

// a detailed model: CPU side from the loader thread, GL side made on first draw
struct Mesh {
  struct Vertex {
    float x, y, z;  // game units
    float s, t;
    u32 normal;  // GL_INT_2_10_10_10_REV
    float wind = -1.f;  // how much the wind sways it (COLOR_0's gray, 0..1); -1: none given (by height)
  };
  std::string file;
  bool ok = false;
  std::vector<Vertex> verts;
  std::vector<u32> indices;
  int tex_w = 0, tex_h = 0;
  std::vector<u8> rgba;
  Vec3 lo, hi;  // bounds, game units
  Vec3 avg;      // its texture's average color (opaque texels), 0..1
  float foot_y = 0;  // where it meets the ground: the bottom of its middle, not of drooping tips
  u64 tex_key = 0;   // the texture's content (models sharing it share one GL texture)
  bool cutout = false;  // its texture has holes (blades, leaves): swayed by the wind, pushed aside
  bool has_wind = false;  // its vertices carry their own wind weight (a tree: the leaves, not the trunk)
  int far_lod = -1;     // its far version (<file>_lod1.glb, fewer faces), drawn past the detailed distance
  // a much simpler version made here from its last far version (make_coarse): for the tilted copies
  // past where an upright one is a picture (theirs would show the part the ground hides)
  int coarse = -1;
  // its impostor (<file>_imp.png): pictures of it from kImpGrid^2 directions, drawn past them all
  // (<file>_imp16.png, if there: 16 x 16 of them, a tree's, which is still big on screen where
  // its pictures take over; imp_views 0: by the picture's size, an older import's 8 x 8)
  int imp_w = 0, imp_h = 0, imp_views = 0;
  std::vector<u8> imp_rgba, imp_nrm;  // the pictures, their normals (<file>_nrm.png, may be missing)
  GLuint imp_tex = 0, imp_nrm_tex = 0;
  GLuint vao = 0, vbo = 0, ibo = 0, tex = 0;
};

// 64 bytes per copy: the model-to-world matrix's columns, the time of day color in col0.w
struct GpuInstance {
  float col[4][4];
};

// a level's rock texture, kept for the models that stand in for its rocks
struct RockTexture {
  int w = 0, h = 0;
  std::vector<u32> data;  // (empty once on the GPU)
  GLuint tex = 0;
};

// all the copies of one proto drawn with one of its models
struct Batch {
  int mesh = -1;
  DrawMode mode;
  bool foliage = false;
  bool sways = false;  // a tree's model, by its own wind weights (as the placed ones)
  // a tree's model with a far picture: drawn out to kTreeReach, its protos and wind instances hidden
  // that far, whatever the level's other models have
  bool far_imp = false;
  bool stone = false;  // a stone's model: tagged rock for the post pass (its detail and light)
  int proto = -1;      // TIE: its proto, which the game can hide (else -1)
  float base_rgb[3] = {0.5f, 0.5f, 0.5f};
  float tint[3] = {1, 1, 1};  // the model's texture brought to the proto's colors
  // Jak 1's rocks: the proto's own texture over the model (shrub.frag's enh_rock), which keeps the
  // model's cracks and hollows only
  std::shared_ptr<RockTexture> rock;
  std::vector<GpuInstance> instances;
  std::vector<math::Vector4f> spheres;  // culling: center, radius (game units)
  std::vector<u8> tiers;                // the vegetation density they show at (0 = always)
};

struct SceneryTree {
  std::vector<Batch> batches;
  bool impostors = false;  // every model has one: the game's protos only past kImpReach
};

// the scenery trees loaded: their stones collide as the placed objects (enhanced_collide_tris);
// counted again as one comes or goes
std::mutex g_trees_mutex;
std::vector<std::weak_ptr<SceneryTree>> g_trees;
u64 g_trees_version = 0;

void register_tree(const std::shared_ptr<SceneryTree>& t) {
  std::lock_guard<std::mutex> lock(g_trees_mutex);
  g_trees.erase(std::remove_if(g_trees.begin(), g_trees.end(), [](const auto& w) { return w.expired(); }),
                g_trees.end());
  g_trees.push_back(t);
  g_trees_version++;
}

// (a level gone: its trees with it)
u64 trees_version() {
  std::lock_guard<std::mutex> lock(g_trees_mutex);
  const size_t before = g_trees.size();
  g_trees.erase(std::remove_if(g_trees.begin(), g_trees.end(), [](const auto& w) { return w.expired(); }),
                g_trees.end());
  if (g_trees.size() != before) {
    g_trees_version++;
  }
  return g_trees_version;
}

// the crush map (update_crush)
struct Crush {
  static constexpr int kCells = 128;
  static constexpr float kCell = 0.5f;  // m: so 64 m across
  std::vector<float> rgb;
  int ox = 0, oz = 0;  // its corner, in cells
  bool on = false;
  double last = 0;
  GLuint tex = 0;
};

struct Library {
  std::mutex mutex;
  bool loaded_config = false;
  std::unordered_map<std::string, std::vector<int>> protos;  // proto name -> meshes
  // protos whose models get their own colors: the average they're brought to (rgb)
  std::unordered_map<std::string, std::array<float, 3>> own_colors;
  // whole trees ("with"): a proto whose model also stands for its parts, the other protos' copies
  // within the radius (m) of a copy of it
  struct With {
    std::vector<std::string> parts;
    float radius = 8.f;
  };
  std::unordered_map<std::string, With> with;
  std::unordered_set<std::string> part_names;  // every proto that's a part of one
  bool wind_listed = false, wind_parts = false;  // any "wind:<texture>" with models, as a part
  std::vector<Mesh> meshes;
  std::unordered_map<u64, GLuint> textures;  // by the texture's content
  std::unordered_map<std::string, std::shared_ptr<RockTexture>> rock_textures;  // by name
  GLuint instance_vbo = 0;
  // the copies drawn, per batch, per version (the model, its far versions, its impostor)
  std::vector<std::array<std::vector<GpuInstance>, kCoarse + 1>> copies;
  GLuint imp_vao = 0, imp_vbo = 0;  // the impostors' quad
  Crush crush;
};

Library& library() {
  static Library lib;
  return lib;
}

fs::path scenery_dir() {
  return file_util::get_jak_project_dir() / "custom_assets" /
         game_version_names[g_game_version] / "scenery";
}

// the editor's own kits (Tripo models for placing by hand): outside the repo, never in a release
fs::path editor_kit_dir() {
  return file_util::get_jak_project_dir() / "local" / "editor-kit" /
         game_version_names[g_game_version] / "scenery";
}

// a model file (or its _lod/_imp/_nrm): the shipped replacements first, then the editor's kits
fs::path scenery_file(const std::string& name) {
  auto shipped = scenery_dir() / name;
  if (fs::exists(shipped)) {
    return shipped;
  }
  auto kit = editor_kit_dir() / name;
  return fs::exists(kit) ? kit : shipped;
}

// a primitive's COLOR_0 as one value a vertex (its red: the wind weight, written gray by
// scripts/enhanced/desert_props.py), empty when it has none or it doesn't fit
std::vector<float> color0_gray(const tinygltf::Model& model,
                               const std::map<std::string, int>& attributes,
                               size_t count) {
  std::vector<float> out;
  const auto it = attributes.find("COLOR_0");
  if (it == attributes.end() || it->second < 0) {
    return out;
  }
  const auto& acc = model.accessors[it->second];
  if (acc.bufferView < 0 || acc.count != count ||
      (acc.type != TINYGLTF_TYPE_VEC3 && acc.type != TINYGLTF_TYPE_VEC4)) {
    return out;
  }
  const auto& view = model.bufferViews[acc.bufferView];
  const auto& buf = model.buffers[view.buffer];
  const int comps = acc.type == TINYGLTF_TYPE_VEC4 ? 4 : 3;
  const int size = acc.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT            ? 4
                   : acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT ? 2
                   : acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE  ? 1
                                                                                 : 0;
  if (!size) {
    return out;
  }
  const size_t stride = view.byteStride ? view.byteStride : (size_t)comps * size;
  const size_t start = view.byteOffset + acc.byteOffset;
  if (start + stride * (count - 1) + (size_t)comps * size > buf.data.size()) {
    return out;
  }
  out.resize(count);
  for (size_t i = 0; i < count; i++) {
    const u8* p = buf.data.data() + start + stride * i;
    float v;
    if (size == 4) {
      memcpy(&v, p, 4);
    } else if (size == 2) {
      u16 s;
      memcpy(&s, p, 2);
      v = s / 65535.f;
    } else {
      v = p[0] / 255.f;
    }
    out[i] = std::clamp(v, 0.f, 1.f);
  }
  return out;
}

// every triangle of every node, in the glb's own meters turned into game units
bool load_mesh(Mesh& mesh) {
  tinygltf::TinyGLTF loader;
  tinygltf::Model model;
  std::string err, warn;
  auto path = scenery_file(mesh.file).string();
  if (!loader.LoadBinaryFromFile(&model, &err, &warn, path)) {
    lg::warn("[enhanced] scenery: can't read {}: {}", path, err);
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
      u32 base = mesh.verts.size();
      auto ex = gltf_util::gltf_vertices(model, prim.attributes, n.w_T_node, false, true, "");
      const auto wind = color0_gray(model, prim.attributes, ex.vtx.size());
      mesh.has_wind |= !wind.empty();
      for (size_t i = 0; i < ex.vtx.size(); i++) {
        const auto& v = ex.vtx[i];
        Vec3 nrm = i < ex.normals.size() ? ex.normals[i] : Vec3(0, 1, 0);
        float len = nrm.length();
        mesh.verts.push_back({v.x, v.y, v.z, v.s, v.t, pack_normal(len > 0 ? nrm / len : nrm),
                              wind.empty() ? -1.f : wind[i]});
      }
      auto inds = gltf_util::gltf_index_buffer(model, prim.indices, base);
      mesh.indices.insert(mesh.indices.end(), inds.begin(), inds.end());
      // the base color texture of the first material that has one
      if (mesh.rgba.empty() && prim.material >= 0) {
        const auto& mat = model.materials[prim.material];
        int ti = mat.pbrMetallicRoughness.baseColorTexture.index;
        if (ti >= 0 && model.textures[ti].source >= 0) {
          const auto& img = model.images[model.textures[ti].source];
          if (img.bits == 8 && (img.component == 3 || img.component == 4) && !img.image.empty()) {
            mesh.tex_w = img.width;
            mesh.tex_h = img.height;
            mesh.rgba.resize((size_t)img.width * img.height * 4);
            for (size_t p = 0; p < (size_t)img.width * img.height; p++) {
              for (int c = 0; c < 4; c++) {
                mesh.rgba[p * 4 + c] = c < img.component ? img.image[p * img.component + c] : 255;
              }
            }
          }
        }
      }
    }
  }
  if (mesh.verts.empty() || mesh.indices.empty()) {
    lg::warn("[enhanced] scenery: {} has no triangles", path);
    return false;
  }
  if (mesh.rgba.empty()) {
    mesh.tex_w = mesh.tex_h = 1;
    mesh.rgba = {200, 200, 200, 255};
  }
  // halved down to 2048 at most (a tuft is never that big on screen; Tripo's are 4096)
  while (std::max(mesh.tex_w, mesh.tex_h) > 2048 && mesh.tex_w % 2 == 0 && mesh.tex_h % 2 == 0) {
    int w = mesh.tex_w / 2, h = mesh.tex_h / 2;
    std::vector<u8> half((size_t)w * h * 4);
    for (int y = 0; y < h; y++) {
      for (int x = 0; x < w; x++) {
        for (int c = 0; c < 4; c++) {
          auto at = [&](int dx, int dy) {
            return (u32)mesh.rgba[((size_t)(2 * y + dy) * mesh.tex_w + 2 * x + dx) * 4 + c];
          };
          half[((size_t)y * w + x) * 4 + c] = (u8)((at(0, 0) + at(1, 0) + at(0, 1) + at(1, 1) + 2) / 4);
        }
      }
    }
    mesh.rgba = std::move(half);
    mesh.tex_w = w;
    mesh.tex_h = h;
  }
  // the variants of one tuft carry the same texture: a key to share one GL texture among them
  {
    u64 h = 1469598103934665603ull ^ ((u64)mesh.tex_w << 32 | (u32)mesh.tex_h);
    for (size_t p = 0; p < mesh.rgba.size(); p += 61) {
      h = (h ^ mesh.rgba[p]) * 1099511628211ull;
    }
    mesh.tex_key = h;
  }
  for (size_t p = 3; p < mesh.rgba.size() && !mesh.cutout; p += 4) {
    mesh.cutout = mesh.rgba[p] < 128;
  }
  // (Tripo's grass and bushes are modeled blades on an opaque texture: foliage all the same, or
  // they stood stiff in the wind and under Jak's feet, and were lit as rock)
  {
    const auto& file = mesh.file;
    if (file.find("grass") != std::string::npos ||
        (file.find("bush") != std::string::npos && file.find("cactus") == std::string::npos)) {
      mesh.cutout = true;
    }
  }
  {
    double sum[3] = {0, 0, 0}, n = 0;
    for (size_t p = 0; p < mesh.rgba.size(); p += 4) {
      if (mesh.rgba[p + 3] > 128) {
        for (int c = 0; c < 3; c++) {
          sum[c] += mesh.rgba[p + c];
        }
        n++;
      }
    }
    n = std::max(n, 1.0);
    mesh.avg = Vec3(sum[0] / n / 255.0, sum[1] / n / 255.0, sum[2] / n / 255.0);
  }
  mesh.lo = Vec3(1e30f, 1e30f, 1e30f);
  mesh.hi = Vec3(-1e30f, -1e30f, -1e30f);
  for (const auto& v : mesh.verts) {
    mesh.lo = Vec3(std::min(mesh.lo.x(), v.x), std::min(mesh.lo.y(), v.y), std::min(mesh.lo.z(), v.z));
    mesh.hi = Vec3(std::max(mesh.hi.x(), v.x), std::max(mesh.hi.y(), v.y), std::max(mesh.hi.z(), v.z));
  }
  {
    // the lowest point near its axis (the inner third of its width); a tuft's blades bend down at
    // the sides below where it stands
    float cx = (mesh.lo.x() + mesh.hi.x()) * 0.5f, cz = (mesh.lo.z() + mesh.hi.z()) * 0.5f;
    float r = std::max(mesh.hi.x() - mesh.lo.x(), mesh.hi.z() - mesh.lo.z()) * 0.5f / 3.f;
    mesh.foot_y = 1e30f;
    for (const auto& v : mesh.verts) {
      if (std::hypot(v.x - cx, v.z - cz) < r) {
        mesh.foot_y = std::min(mesh.foot_y, v.y);
      }
    }
    if (mesh.foot_y > mesh.hi.y()) {
      mesh.foot_y = mesh.lo.y();
    }
  }
  lg::info("[enhanced] scenery: {} ({} triangles, {}x{} texture)", mesh.file,
           mesh.indices.size() / 3, mesh.tex_w, mesh.tex_h);
  return true;
}

// its impostor, if it has one (<file>_imp.png, <file>_nrm.png; or _imp16.png, _nrm16.png: more
// and bigger pictures, scripts/enhanced/impostor_rebake.py --grid 16 --cell 128)
void load_impostor(Mesh& mesh) {
  const auto stem = fs::path(mesh.file).stem().string();
  std::string tail = "16";
  auto imp_path = scenery_file(stem + "_imp16.png");
  if (mesh.ok && fs::exists(imp_path)) {
    mesh.imp_views = 16;
  } else {
    tail.clear();
    imp_path = scenery_file(stem + "_imp.png");
  }
  if (!mesh.ok || !fs::exists(imp_path)) {
    return;
  }
  int w = 0, h = 0;
  u8* px = stbi_load(imp_path.string().c_str(), &w, &h, nullptr, 4);
  if (!px) {
    return;
  }
  mesh.imp_w = w;
  mesh.imp_h = h;
  mesh.imp_rgba.assign(px, px + (size_t)w * h * 4);
  stbi_image_free(px);
  auto nrm_path = scenery_file(stem + "_nrm" + tail + ".png");
  int nw = 0, nh = 0;
  u8* npx = fs::exists(nrm_path) ? stbi_load(nrm_path.string().c_str(), &nw, &nh, nullptr, 4) : nullptr;
  if (npx && nw == w && nh == h) {
    mesh.imp_nrm.assign(npx, npx + (size_t)w * h * 4);
  }
  if (npx) {
    stbi_image_free(npx);
  }
}

// its far versions, nearest first: <file>_lod1.glb, _lod2.glb ...
std::vector<Mesh> load_far_versions(const std::string& file) {
  std::vector<Mesh> out;
  for (int k = 1; k <= kFarLods; k++) {
    auto far_file = fmt::format("{}_lod{}.glb", fs::path(file).stem().string(), k);
    if (!fs::exists(scenery_file(far_file))) {
      break;
    }
    Mesh lod;
    lod.file = far_file;
    lod.ok = load_mesh(lod);
    if (!lod.ok) {
      break;
    }
    out.push_back(std::move(lod));
  }
  return out;
}

// a much simpler version of a far version, kCoarseShare of its triangles (same vertices and
// texture: the GL texture is shared by tex_key, so the source is made first)
Mesh make_coarse(const Mesh& src) {
  Mesh c;
  c.file = src.file + " (coarse)";
  const size_t target = std::max<size_t>(
      (size_t)(src.indices.size() / 3 * kCoarseShare) * 3, std::min<size_t>(src.indices.size(), 60 * 3));
  std::vector<u32> out(src.indices.size());
  float err = 0.f;
  size_t n = meshopt_simplify(out.data(), src.indices.data(), src.indices.size(), &src.verts[0].x,
                              src.verts.size(), sizeof(Mesh::Vertex), target, 0.1f,
                              meshopt_SimplifyPrune, &err);
  if (n > target * 2 || n < 3) {
    n = meshopt_simplifySloppy(out.data(), src.indices.data(), src.indices.size(), &src.verts[0].x,
                               src.verts.size(), sizeof(Mesh::Vertex), target, 1.f, &err);
  }
  if (n < 3) {
    return c;
  }
  out.resize(n);
  // (only the vertices it still uses)
  std::vector<u32> remap(src.verts.size(), ~0u);
  c.indices.reserve(out.size());
  for (u32 i : out) {
    if (remap[i] == ~0u) {
      remap[i] = (u32)c.verts.size();
      c.verts.push_back(src.verts[i]);
    }
    c.indices.push_back(remap[i]);
  }
  c.tex_w = src.tex_w;
  c.tex_h = src.tex_h;
  c.lo = src.lo;
  c.hi = src.hi;
  c.avg = src.avg;
  c.foot_y = src.foot_y;
  c.tex_key = src.tex_key;
  c.cutout = src.cutout;
  c.ok = true;
  return c;
}

// the time-of-day color of a TIE copy's vertices nearest their average: any single vertex is on the lit
// or on the shaded side of a trunk, so of three palms side by side one was glaring and one black
template <typename Groups, typename Firsts>
// (from, to: only the vertices in that share of the height between lo and hi)
float average_color(const tfrag3::TieTree& tree,
                    const Groups& copy_groups,
                    const Firsts& group_first,
                    float lo = 0.f,
                    float hi = 0.f,
                    float from = 0.f,
                    float to = 1.f) {
  const auto& idx = tree.packed_vertices.color_indices;
  std::array<double, 32> avg{};
  auto each = [&](auto&& fn) {
    for (u32 g : copy_groups) {
      for (u32 v = group_first[g]; v < group_first[g + 1] && v < idx.size(); v++) {
        if (hi > lo) {
          const float at = (tree.unpacked.vertices[v].y - lo) / (hi - lo);
          if (at < from || at > to) {
            continue;
          }
        }
        if (idx[v] < tree.colors.color_count) {
          fn(idx[v]);
        }
      }
    }
  };
  size_t n = 0;
  each([&](u32 c) {
    for (int k = 0; k < 32; k++) {
      avg[k] += tree.colors.read(c, k / 4, k % 4);
    }
    n++;
  });
  if (!n) {
    return 0.f;
  }
  double best = 1e30;
  u32 best_color = 0;
  each([&](u32 c) {
    double d = 0;
    for (int k = 0; k < 32; k++) {
      const double e = tree.colors.read(c, k / 4, k % 4) - avg[k] / n;
      d += e * e;
    }
    if (d < best) {
      best = d;
      best_color = c;
    }
  });
  return (float)best_color;
}

// scenery.json, once (the loader thread holds the library's lock)
void load_config(Library& lib) {
  if (lib.loaded_config) {
    return;
  }
  lib.loaded_config = true;
  std::unordered_map<std::string, int> by_file;
  // (scenery.json, then a test's own list over it: JAK_ENHANCED_SCENERY_EXTRA, a file of the same
  // form, e.g. to try trees with the editor's kit models, which never ship)
  std::vector<fs::path> paths = {scenery_dir() / "scenery.json"};
  if (const char* extra = std::getenv("JAK_ENHANCED_SCENERY_EXTRA")) {
    fs::path p(extra);
    paths.push_back(p.is_absolute() ? p : file_util::get_jak_project_dir() / p);
  }
  for (const auto& path : paths) {
  if (!fs::exists(path)) {
    continue;
  }
  try {
    auto j = parse_commented_json(file_util::read_text_file(path), path.string());
    for (auto& [proto, files] : j.items()) {
      if (proto == "own_colors") {
        for (const auto& [p, rgb] : files.items()) {
          lib.own_colors[p] = {rgb[0].get<float>(), rgb[1].get<float>(), rgb[2].get<float>()};
        }
        continue;
      }
      if (proto == "with") {
        // "with": {"<proto>": {"parts": ["<proto>", "wind:<texture>", ...], "radius": 8}}
        for (const auto& [p, w] : files.items()) {
          Library::With entry;
          entry.radius = w.value("radius", entry.radius);
          for (const auto& n : w.at("parts")) {
            entry.parts.push_back(n.get<std::string>());
            lib.part_names.insert(entry.parts.back());
            lib.wind_parts = lib.wind_parts || entry.parts.back().rfind("wind:", 0) == 0;
          }
          lib.with[p] = std::move(entry);
        }
        continue;
      }
      lib.wind_listed = lib.wind_listed || proto.rfind("wind:", 0) == 0;
      if (files.empty()) {
        lib.protos.erase(proto);  // (a test's list: back to the game's own)
      }
      for (const auto& f : files) {
        auto file = f.get<std::string>();
        auto it = by_file.find(file);
        if (it == by_file.end()) {
          Mesh mesh;
          mesh.file = file;
          mesh.ok = load_mesh(mesh);
          it = by_file.emplace(file, (int)lib.meshes.size()).first;
          lib.meshes.push_back(std::move(mesh));
          load_impostor(lib.meshes[it->second]);
          // its far versions, a chain
          if (lib.meshes[it->second].ok) {
            int prev = it->second;
            for (auto& lod : load_far_versions(file)) {
              lib.meshes[prev].far_lod = (int)lib.meshes.size();
              prev = (int)lib.meshes.size();
              lib.meshes.push_back(std::move(lod));
            }
            // (a stone's: blades and leaves are cutouts, a coarse one would lose them)
            if (!lib.meshes[prev].cutout && !lib.meshes[prev].indices.empty()) {
              auto c = make_coarse(lib.meshes[prev]);
              if (c.ok) {
                lib.meshes[it->second].coarse = (int)lib.meshes.size();
                lg::info("[enhanced] scenery: {}: coarse version {} triangles (from {})", file,
                         c.indices.size() / 3, lib.meshes[prev].indices.size() / 3);
                lib.meshes.push_back(std::move(c));
              }
            }
          }
        }
        if (lib.meshes[it->second].ok) {
          lib.protos[proto].push_back(it->second);
        }
      }
    }
  } catch (const std::exception& e) {
    lg::warn("[enhanced] scenery: bad {}: {}", path.string(), e.what());
  }
  }
}

// a proto's name without the ".mb" the levels give it
std::string proto_key(const std::string& proto) {
  std::string name = proto;
  if (name.size() > 3 && name.compare(name.size() - 3, 3, ".mb") == 0) {
    name.resize(name.size() - 3);
  }
  return name;
}

// the models listed for a proto
const std::vector<int>* models_for(const Library& lib, const std::string& proto) {
  auto it = lib.protos.find(proto_key(proto));
  return it == lib.protos.end() ? nullptr : &it->second;
}

float hash01(u32 a, u32 b, u32 c) {
  u32 h = a * 0x9E3779B1u ^ (b + 0x7F4A7C15u) * 0x85EBCA77u ^ (c + 0x165667B1u) * 0xC2B2AE3Du;
  h ^= h >> 15;
  h *= 0x2C1B3C6Du;
  h ^= h >> 12;
  return (h & 0xffffff) / float(0x1000000);
}

// 3x3 matrix by columns, plus a translation
struct Affine {
  Vec3 c[3];
  Vec3 t;
  Vec3 apply(const Vec3& v) const { return c[0] * v.x() + c[1] * v.y() + c[2] * v.z() + t; }
  Vec3 turn(const Vec3& v) const { return c[0] * v.x() + c[1] * v.y() + c[2] * v.z(); }
  // this after o (this * o)
  Affine after(const Affine& o) const {
    return {{turn(o.c[0]), turn(o.c[1]), turn(o.c[2])}, apply(o.t)};
  }
};

// scale s, turn yaw about +y (as EnhancedVegetation's place()), then move by t
Affine yaw_scale(float yaw, float s, const Vec3& t) {
  float c = std::cos(yaw), n = std::sin(yaw);
  // place(): x' = c x + n z, z' = -n x + c z
  return {{Vec3(c, 0, -n) * s, Vec3(0, 1, 0) * s, Vec3(n, 0, c) * s}, t};
}

// the average color of a level texture where it isn't cut out (alpha up to 128 on these)
Vec3 texture_average(const tfrag3::Texture& tex) {
  double sum[3] = {0, 0, 0}, n = 0;
  for (u32 px : tex.data) {
    if ((px >> 24) > 48) {
      for (int c = 0; c < 3; c++) {
        sum[c] += (px >> (8 * c)) & 0xff;
      }
      n++;
    }
  }
  n = std::max(n, 1.0);
  return Vec3(sum[0] / n / 255.0, sum[1] / n / 255.0, sum[2] / n / 255.0);
}

void prepare_tree(tfrag3::ShrubTree& tree,
                  const std::vector<tfrag3::Texture>& textures,
                  u32 tree_idx,
                  Library& lib,
                  int* replaced) {
  const auto& groups = tree.packed_vertices.instance_groups;
  auto& verts = tree.unpacked.vertices;

  // which listed proto each draw is (by its name), and which groups (instances) they touch
  std::vector<int> group_proto(groups.size(), -1);
  std::vector<u32> group_first(groups.size() + 1, 0);
  for (u32 g = 0; g < groups.size(); g++) {
    group_first[g + 1] = group_first[g] + groups[g].end_vert - groups[g].start_vert;
  }
  const u32 original_verts = group_first.back();
  std::unordered_map<u32, size_t> first_draw_of_proto;
  for (size_t d = 0; d < tree.static_draws.size(); d++) {
    const auto& draw = tree.static_draws[d];
    if (draw.enh_tier != 0 || draw.proto_idx >= tree.proto_names.size() ||
        !models_for(lib, tree.proto_names[draw.proto_idx])) {
      continue;
    }
    first_draw_of_proto.emplace(draw.proto_idx, d);
    for (u32 k = draw.first_index_index; k < draw.first_index_index + draw.num_indices; k++) {
      u32 v = tree.indices[k];
      if (v == UINT32_MAX || v >= original_verts) {
        continue;
      }
      u32 g = std::upper_bound(group_first.begin(), group_first.end(), v) - group_first.begin() - 1;
      group_proto[g] = draw.proto_idx;
    }
  }
  if (first_draw_of_proto.empty()) {
    return;
  }

  auto data = std::make_shared<SceneryTree>();
  std::unordered_map<u64, size_t> batch_of;  // (proto, mesh) -> batch
  // the copy's model fitted into its proto (proto's local space): the foot on the foot, as tall
  auto bounds = [&](u32 g, Vec3& lo, Vec3& hi) {
    const auto& grp = groups[g];
    lo = Vec3(1e30f, 1e30f, 1e30f);
    hi = Vec3(-1e30f, -1e30f, -1e30f);
    for (u32 v = grp.start_vert; v < grp.end_vert; v++) {
      const auto& pv = tree.packed_vertices.vertices[v];
      lo = Vec3(std::min(lo.x(), pv.x), std::min(lo.y(), pv.y), std::min(lo.z(), pv.z));
      hi = Vec3(std::max(hi.x(), pv.x), std::max(hi.y(), pv.y), std::max(hi.z(), pv.z));
    }
  };
  // width over height: a proto's, a model's (above its foot)
  auto proto_aspect = [&](u32 g) {
    Vec3 lo, hi;
    bounds(g, lo, hi);
    return std::max(std::max(hi.x() - lo.x(), hi.z() - lo.z()), 1.f) / std::max(hi.y() - lo.y(), 1.f);
  };
  auto mesh_aspect = [](const Mesh& mesh) {
    return std::max(std::max(mesh.hi.x() - mesh.lo.x(), mesh.hi.z() - mesh.lo.z()), 1.f) /
           std::max(mesh.hi.y() - mesh.foot_y, 1.f);
  };
  auto fit = [&](u32 g, const Mesh& mesh, float yaw) {
    Vec3 lo, hi;
    bounds(g, lo, hi);
    Vec3 msize = mesh.hi - mesh.lo;
    msize = Vec3(msize.x(), mesh.hi.y() - mesh.foot_y, msize.z());
    float h = std::max(hi.y() - lo.y(), 1.f);
    float w = std::max(std::max(hi.x() - lo.x(), hi.z() - lo.z()), 1.f);
    float s = h / std::max(msize.y(), 1.f);
    // (not much wider than the proto: a flat model fitted by height would sprawl)
    s = std::min(s, 1.6f * w / std::max(std::max(msize.x(), msize.z()), 1.f));
    // (sunk a tenth of its height, as the game sinks its own: no gap on a slope or a bump)
    Vec3 mfoot((mesh.lo.x() + mesh.hi.x()) * 0.5f, mesh.foot_y + 0.1f * msize.y(),
               (mesh.lo.z() + mesh.hi.z()) * 0.5f);
    Vec3 pfoot((lo.x() + hi.x()) * 0.5f, lo.y(), (lo.z() + hi.z()) * 0.5f);
    Affine f = yaw_scale(yaw, s, Vec3(0, 0, 0));
    f.t = pfoot - f.turn(mfoot);
    return f;
  };
  auto add = [&](u32 g, const Affine& place, u8 tier, u32 seed) {
    u32 proto = group_proto[g];
    const auto& meshes = *models_for(lib, tree.proto_names[proto]);
    // a model about as wide for its height as the proto (a bush of tufts where the proto spreads,
    // one tuft where it's narrow: no swelling when it takes over), at random among the close ones
    const float pa = proto_aspect(g);
    float wsum = 0;
    std::vector<float> wts(meshes.size());
    for (size_t i = 0; i < meshes.size(); i++) {
      float d = std::log(mesh_aspect(lib.meshes[meshes[i]]) / pa);
      wts[i] = std::exp(-d * d / 0.08f) + 1e-4f;
      wsum += wts[i];
    }
    float pick = hash01(tree_idx, seed, 1) * wsum;
    int m = meshes.back();
    for (size_t i = 0; i < meshes.size(); i++) {
      pick -= wts[i];
      if (pick <= 0) {
        m = meshes[i];
        break;
      }
    }
    const auto& mesh = lib.meshes[m];
    Affine full = place.after(fit(g, mesh, 6.2831853f * hash01(tree_idx, seed, 2)));
    u64 key = ((u64)proto << 32) | (u32)m;
    auto it = batch_of.find(key);
    if (it == batch_of.end()) {
      Batch b;
      b.mesh = m;
      const auto& draw = tree.static_draws[first_draw_of_proto.at(proto)];
      b.mode = draw.mode;
      // (a solid model, a stone, stays put even standing in for an alpha-tested proto)
      b.foliage = draw.mode.get_at_enable() && mesh.cutout;
      {
        const auto name = proto_key(tree.proto_names[proto]);
        b.stone = !mesh.cutout && (name.find("pebble") != std::string::npos ||
                                   name.find("rock") != std::string::npos ||
                                   name.find("stone") != std::string::npos);
      }
      // the proto's own vertex color (baked light), averaged
      const auto& grp = groups[g];
      float sum[3] = {0, 0, 0};
      for (u32 v = grp.start_vert; v < grp.end_vert; v++) {
        for (int c = 0; c < 3; c++) {
          sum[c] += tree.packed_vertices.vertices[v].rgba[c];
        }
      }
      for (int c = 0; c < 3; c++) {
        b.base_rgb[c] = sum[c] / std::max(1u, grp.end_vert - grp.start_vert) / 255.f;
      }
      // the model's colors toward the proto's texture (a straw-pale grass stays straw-pale),
      // unless it keeps its own (stones: the game's are dull grey-green)
      auto own = lib.own_colors.find(proto_key(tree.proto_names[proto]));
      if (own != lib.own_colors.end()) {
        for (int c = 0; c < 3; c++) {
          b.tint[c] = std::clamp(own->second[c] / std::max(mesh.avg[c], 0.02f), 0.2f, 2.5f);
        }
        // (and the baked light's brightness only: its grey-green hue turned them grey)
        const float lum = 0.3f * b.base_rgb[0] + 0.59f * b.base_rgb[1] + 0.11f * b.base_rgb[2];
        for (int c = 0; c < 3; c++) {
          b.base_rgb[c] = lum;
        }
      } else if (draw.tree_tex_id < textures.size()) {
        Vec3 want = texture_average(textures[draw.tree_tex_id]);
        for (int c = 0; c < 3; c++) {
          b.tint[c] = std::clamp(want[c] / std::max(mesh.avg[c], 0.02f), 0.4f, 2.5f);
        }
      }
      it = batch_of.emplace(key, data->batches.size()).first;
      data->batches.push_back(std::move(b));
    }
    auto& b = data->batches[it->second];
    GpuInstance inst;
    for (int c = 0; c < 3; c++) {
      inst.col[c][0] = full.c[c].x();
      inst.col[c][1] = full.c[c].y();
      inst.col[c][2] = full.c[c].z();
      inst.col[c][3] = 0;
    }
    inst.col[0][3] = groups[g].color_index;
    inst.col[3][0] = full.t.x();
    inst.col[3][1] = full.t.y();
    inst.col[3][2] = full.t.z();
    inst.col[3][3] = 1;
    b.instances.push_back(inst);
    Vec3 center = full.apply((mesh.lo + mesh.hi) * 0.5f);
    float scale = std::max({full.c[0].length(), full.c[1].length(), full.c[2].length()});
    b.spheres.emplace_back(center.x(), center.y(), center.z(),
                           scale * (mesh.hi - mesh.lo).length() * 0.5f);
    b.tiers.push_back(tier);
    (*replaced)++;
  };

  // the level's own copies
  for (u32 g = 0; g < groups.size(); g++) {
    if (group_proto[g] < 0) {
      continue;
    }
    const auto& m = tree.packed_vertices.matrices[groups[g].matrix_idx];
    Affine place{{Vec3(m[0].x(), m[0].y(), m[0].z()), Vec3(m[1].x(), m[1].y(), m[1].z()),
                  Vec3(m[2].x(), m[2].y(), m[2].z())},
                 Vec3(m[3].x(), m[3].y(), m[3].z())};
    add(g, place, 0, g);
    for (u32 v = group_first[g]; v < group_first[g + 1]; v++) {
      verts[v].pad2 = 1;
    }
  }
  // and the vegetation's copies of them: turned and scaled around the source's foot, set down
  for (size_t k = 0; k < tree.enh_copies.size(); k++) {
    const auto& cp = tree.enh_copies[k];
    if (cp.src_first >= original_verts) {
      continue;
    }
    u32 g = std::upper_bound(group_first.begin(), group_first.end(), cp.src_first) -
            group_first.begin() - 1;
    if (group_proto[g] < 0 || group_first[g] != cp.src_first) {
      continue;
    }
    const auto& m = tree.packed_vertices.matrices[groups[g].matrix_idx];
    Affine src{{Vec3(m[0].x(), m[0].y(), m[0].z()), Vec3(m[1].x(), m[1].y(), m[1].z()),
                Vec3(m[2].x(), m[2].y(), m[2].z())},
               Vec3(m[3].x(), m[3].y(), m[3].z())};
    Affine move = yaw_scale(cp.yaw, cp.scale, Vec3(cp.x, cp.y, cp.z));
    move.t = move.t - move.turn(Vec3(cp.cx, cp.base, cp.cz));
    add(g, move.after(src), cp.tier, groups.size() + k);
    for (u32 v = cp.offset; v < cp.offset + (cp.src_end - cp.src_first) && v < verts.size(); v++) {
      verts[v].pad2 = 1;
    }
  }
  data->impostors = !data->batches.empty();
  for (const auto& b : data->batches) {
    // (a model already drawn has its pictures on the GPU only, as a level coming in later finds it)
    const auto& mesh = lib.meshes[b.mesh];
    data->impostors = data->impostors && (!mesh.imp_rgba.empty() || mesh.imp_tex);
  }
  register_tree(data);
  tree.enh_scenery = data;
}

// The same for a TIE tree: crates, barrels, lamps, small rocks. Each copy of a proto has a matrix of
// its own, its strips cut into several matrix groups; which proto they are comes from the draws.
// Not for: protos with an environment map or in the water (other shaders, that don't know the
// crossfade).
// The protos in the wind (tie-wind instances, their draws apart from static_draws) have no name in
// the levels, only their textures: they're listed as "wind:<texture>". A proto listed under "with" brings
// its parts: a palm is a trunk, a head and leaves, each its own proto, a forest tree has its
// foliage in the wind and its trunk not. The parts' copies that reach a copy of it through touching
// boxes are hidden with it, and the model stands upright on its foot, as tall as them all.
void prepare_tie_tree(tfrag3::TieTree& tree,
                      const std::vector<tfrag3::Texture>& textures,
                      u32 tree_idx,
                      Library& lib,
                      int* replaced) {
  const auto& groups = tree.packed_vertices.matrix_groups;
  auto& verts = tree.unpacked.vertices;
  std::vector<u32> group_first(groups.size() + 1, 0);
  for (u32 g = 0; g < groups.size(); g++) {
    group_first[g + 1] = group_first[g] + groups[g].end_vert - groups[g].start_vert;
  }

  // the protos that matter: with models, or a part of one that has
  const size_t np = tree.proto_names.size();
  std::vector<char> listed(np, 0), part(np, 0);
  for (size_t p = 0; p < np; p++) {
    listed[p] = models_for(lib, tree.proto_names[p]) != nullptr;
    part[p] = lib.part_names.count(proto_key(tree.proto_names[p])) > 0;
  }
  std::vector<s32> group_proto(groups.size(), -1);
  std::unordered_map<u32, const tfrag3::StripDraw*> normal_draw;  // the first one of each proto
  std::vector<char> other_shader(np, 0);
  const auto& indices = tree.unpacked.indices;
  for (int c = 0; c < tfrag3::kNumTieCategories; c++) {
    const auto category = (tfrag3::TieCategory)c;
    for (u32 d = tree.category_draw_indices[c]; d < tree.category_draw_indices[c + 1]; d++) {
      const auto& draw = tree.static_draws[d];
      size_t at = draw.unpacked.idx_of_first_idx_in_full_buffer;
      for (const auto& vis : draw.vis_groups) {
        const u32 proto = vis.tie_proto_idx;
        if (proto < np && (listed[proto] || part[proto])) {
          if (category == tfrag3::TieCategory::NORMAL) {
            normal_draw.emplace(proto, &draw);
          } else if (category != tfrag3::TieCategory::TRANS) {
            other_shader[proto] = 1;
          }
          for (size_t k = at; k < at + vis.num_inds && k < indices.size(); k++) {
            if (indices[k] != UINT32_MAX && indices[k] < group_first.back()) {
              u32 g = std::upper_bound(group_first.begin(), group_first.end(), indices[k]) -
                      group_first.begin() - 1;
              group_proto[g] = proto;
            }
          }
        }
        at += vis.num_inds;
      }
    }
  }
  for (u32 p = 0; p < np; p++) {
    if ((listed[p] || part[p]) && other_shader[p]) {
      lg::warn("[enhanced] scenery: {} has an environment map or is in the water: not replaced",
               tree.proto_names[p]);
    }
  }

  // the copies: a static proto's, or a wind instance
  struct Piece {
    bool wind = false;
    std::string key;        // its name in scenery.json
    u32 proto = 0;          // static: its proto
    s32 matrix_idx = -1;    // static: its matrix
    u32 instance = 0;       // wind: its instance
    std::vector<u32> groups;  // static: its matrix groups
    Vec3 lo = Vec3(1e30f, 1e30f, 1e30f), hi = Vec3(-1e30f, -1e30f, -1e30f);    // proto's own space
    Vec3 wlo = Vec3(1e30f, 1e30f, 1e30f), whi = Vec3(-1e30f, -1e30f, -1e30f);  // the world's
    u16 color = 0;          // a time of day color of it
    DrawMode mode;          // its (first) draw's settings and texture
    s32 tex = -1;
    bool has_models = false;
    int anchor = -1;        // a part: the piece it's hidden with
    bool parts = false;     // an anchor with parts found: the model in the place of them all
  };
  auto grow = [](Vec3& lo, Vec3& hi, float x, float y, float z) {
    lo = Vec3(std::min(lo.x(), x), std::min(lo.y(), y), std::min(lo.z(), z));
    hi = Vec3(std::max(hi.x(), x), std::max(hi.y(), y), std::max(hi.z(), z));
  };
  std::vector<Piece> pieces;
  {
    std::map<s32, size_t> by_matrix;
    for (u32 g = 0; g < groups.size(); g++) {
      const s32 proto = group_proto[g];
      if (proto < 0 || groups[g].matrix_idx < 0 || other_shader[proto] ||
          (listed[proto] && !normal_draw.count(proto))) {
        continue;
      }
      auto it = by_matrix.find(groups[g].matrix_idx);
      if (it == by_matrix.end()) {
        it = by_matrix.emplace(groups[g].matrix_idx, pieces.size()).first;
        Piece p;
        p.key = proto_key(tree.proto_names[proto]);
        p.proto = proto;
        p.matrix_idx = groups[g].matrix_idx;
        p.has_models = listed[proto];
        p.color = tree.packed_vertices.color_indices.at(group_first[g]);
        if (normal_draw.count(proto)) {
          p.mode = normal_draw.at(proto)->mode;
          p.tex = normal_draw.at(proto)->tree_tex_id;
        }
        pieces.push_back(std::move(p));
      }
      auto& p = pieces[it->second];
      p.groups.push_back(g);
      for (u32 v = groups[g].start_vert; v < groups[g].end_vert; v++) {
        const auto& pv = tree.packed_vertices.vertices[v];
        grow(p.lo, p.hi, pv.x, pv.y, pv.z);
      }
      // (unpacked: in the world already)
      for (u32 v = group_first[g]; v < group_first[g + 1] && v < verts.size(); v++) {
        grow(p.wlo, p.whi, verts[v].x, verts[v].y, verts[v].z);
      }
    }
  }
  if (!tree.wind_instance_info.empty() && (lib.wind_listed || lib.wind_parts)) {
    // (a wind instance is in one draw per texture: it goes by the first of them with models, else
    // the first that's a part)
    std::unordered_map<u32, size_t> by_instance;
    for (const auto& draw : tree.instanced_wind_draws) {
      std::string key;
      if (draw.tree_tex_id >= 0 && (size_t)draw.tree_tex_id < textures.size()) {
        key = "wind:" + textures[draw.tree_tex_id].debug_name;
      }
      const bool models = !key.empty() && models_for(lib, key) != nullptr;
      const bool is_part = !key.empty() && lib.part_names.count(key) > 0;
      size_t at = 0;
      for (const auto& grp : draw.instance_groups) {
        const size_t from = at;
        at += grp.num;
        if (grp.instance_idx >= tree.wind_instance_info.size()) {
          continue;
        }
        auto it = by_instance.find(grp.instance_idx);
        if (it == by_instance.end()) {
          it = by_instance.emplace(grp.instance_idx, pieces.size()).first;
          Piece p;
          p.wind = true;
          p.instance = grp.instance_idx;
          pieces.push_back(std::move(p));
        }
        auto& p = pieces[it->second];
        if ((models && !p.has_models) || (is_part && p.key.empty())) {
          p.key = key;
          p.has_models = models;
          p.mode = draw.mode;
          p.tex = draw.tree_tex_id;
        }
        bool first = p.lo.x() > p.hi.x();
        for (size_t k = from; k < at && k < draw.vertex_index_stream.size(); k++) {
          const u32 v = draw.vertex_index_stream[k];
          if (v != UINT32_MAX && v < verts.size()) {
            grow(p.lo, p.hi, verts[v].x, verts[v].y, verts[v].z);
            if (first) {
              p.color = verts[v].color_index;
              first = false;
            }
          }
        }
      }
    }
    for (auto& p : pieces) {
      if (!p.wind || p.lo.x() > p.hi.x()) {
        continue;
      }
      const auto& mat = tree.wind_instance_info[p.instance].matrix;
      for (int c = 0; c < 8; c++) {
        const float x = (c & 1) ? p.hi.x() : p.lo.x(), y = (c & 2) ? p.hi.y() : p.lo.y(),
                    z = (c & 4) ? p.hi.z() : p.lo.z();
        grow(p.wlo, p.whi, mat[0].x() * x + mat[1].x() * y + mat[2].x() * z + mat[3].x(),
             mat[0].y() * x + mat[1].y() * y + mat[2].y() * z + mat[3].y(),
             mat[0].z() * x + mat[1].z() * y + mat[2].z() * z + mat[3].z());
      }
    }
  }
  pieces.erase(std::remove_if(pieces.begin(), pieces.end(),
                              [](const Piece& p) { return p.key.empty() || p.lo.x() > p.hi.x(); }),
               pieces.end());

  // the parts, each to the tree it's a part of: the copies of a proto listed with models and
  // "with" are the trees, and a part belongs to the one it reaches through touching boxes (a palm:
  // its trunk, the head on the trunk, the leaves on the head; 26 m up and 12 m to the side of the
  // trunk's middle in the oasis, so not by distance from it), within the radius of the trunk seen
  // from above. Level by level from all the trees at once, so a leaf goes to the palm whose head
  // it's on, not to the neighbor it brushes; the others stay the game's
  {
    std::vector<size_t> front;
    for (size_t i = 0; i < pieces.size(); i++) {
      if (pieces[i].has_models && lib.with.count(pieces[i].key)) {
        front.push_back(i);
      }
    }
    auto tree_of = [&](size_t i) { return pieces[i].has_models ? i : (size_t)pieces[i].anchor; };
    auto middle = [&](const Piece& p) { return (p.wlo + p.whi) * 0.5f; };
    const float gap = 0.5f * kMeter;
    while (!front.empty()) {
      std::vector<std::pair<size_t, size_t>> found;  // a part, the piece it was reached from
      for (size_t i = 0; i < pieces.size(); i++) {
        auto& p = pieces[i];
        if (p.has_models || p.anchor >= 0) {
          continue;
        }
        const Vec3 pm = middle(p);
        float best = 1e30f;
        size_t from = 0;
        for (size_t f : front) {
          const auto& q = pieces[f];
          const auto& a = pieces[tree_of(f)];
          const auto& w = lib.with.at(a.key);
          if (p.wlo.x() > q.whi.x() + gap || q.wlo.x() > p.whi.x() + gap || p.wlo.y() > q.whi.y() + gap ||
              q.wlo.y() > p.whi.y() + gap || p.wlo.z() > q.whi.z() + gap || q.wlo.z() > p.whi.z() + gap ||
              std::find(w.parts.begin(), w.parts.end(), p.key) == w.parts.end()) {
            continue;
          }
          const Vec3 am = middle(a);
          if (std::hypot(pm.x() - am.x(), pm.z() - am.z()) > w.radius * kMeter) {
            continue;
          }
          const float d = (pm - middle(q)).length();
          if (d < best) {
            best = d;
            from = f;
          }
        }
        if (best < 1e30f) {
          found.emplace_back(i, from);
        }
      }
      front.clear();
      for (const auto& [i, from] : found) {
        pieces[i].anchor = (int)tree_of(from);
        front.push_back(i);
      }
    }
  }
  // (an anchor's place: all of its parts' too. The parts first, each into its anchor's box)
  std::vector<std::pair<Vec3, Vec3>> whole(pieces.size());
  for (size_t i = 0; i < pieces.size(); i++) {
    whole[i] = {pieces[i].wlo, pieces[i].whi};
  }
  int hidden_parts = 0;
  for (auto& p : pieces) {
    if (p.anchor >= 0) {
      auto& [lo, hi] = whole[p.anchor];
      grow(lo, hi, p.wlo.x(), p.wlo.y(), p.wlo.z());
      grow(lo, hi, p.whi.x(), p.whi.y(), p.whi.z());
      pieces[p.anchor].parts = true;
      hidden_parts++;
    }
  }
  bool any = false;
  for (const auto& p : pieces) {
    any = any || p.has_models;
  }
  if (!any) {
    return;
  }

  auto data = std::make_shared<SceneryTree>();
  tree.enh_wind_replaced.assign(tree.wind_instance_info.size(), math::Vector4f(0, 0, 0, 0));
  tree.enh_wind_far.assign(tree.wind_instance_info.size(), 0);
  std::map<std::pair<std::string, int>, size_t> batch_of;  // (proto, mesh) -> batch
  std::vector<math::Vector4f> piece_sphere(pieces.size(), math::Vector4f(0, 0, 0, 0));
  std::vector<int> piece_batch(pieces.size(), -1);
  int wind_replaced = 0;
  for (size_t pi = 0; pi < pieces.size(); pi++) {
    const auto& copy = pieces[pi];
    if (!copy.has_models) {
      continue;
    }
    const auto& meshes = *models_for(lib, copy.key);
    const u32 id = copy.wind ? (0x80000000u | copy.instance) : (u32)copy.matrix_idx;
    const int m = meshes[std::min<size_t>(hash01(tree_idx, id, 1) * meshes.size(), meshes.size() - 1)];
    const auto& mesh = lib.meshes[m];
    const bool whole_tree = lib.with.count(copy.key) > 0;
    auto it = batch_of.find({copy.key, m});
    if (it == batch_of.end()) {
      Batch b;
      b.mesh = m;
      b.proto = copy.wind ? -1 : (int)copy.proto;
      b.mode = copy.mode;
      b.foliage = copy.mode.get_at_enable() && mesh.cutout;
      if (whole_tree || copy.wind) {
        // (a tree, as the placed ones (enhanced_draw_placed): its leaves cut out whatever the
        // trunk's or the wind instance's own draw was, swayed by the model's wind weights)
        b.foliage = mesh.cutout;
        b.sways = mesh.cutout || mesh.has_wind;
        b.far_imp = !mesh.imp_rgba.empty() || mesh.imp_tex;
        // (the draw's settings are the game's foliage's: blended over what's behind it, which left
        // the model's trunk see-through. Its own: opaque, in the depth buffer, cut out if it has holes)
        b.mode.disable_ab();
        b.mode.enable_depth_write();
        b.mode.enable_zt();
        b.mode.set_depth_test(GsTest::ZTest::GEQUAL);
        b.mode.disable_decal();
        b.mode.set_at(mesh.cutout);
        if (mesh.cutout) {
          b.mode.set_alpha_test(DrawMode::AlphaTest::GEQUAL);
          b.mode.set_alpha_fail(GsTest::AlphaFail::KEEP);
          b.mode.set_aref(0x26);
        }
      }
      b.stone = !mesh.cutout && !b.sways &&
                (copy.key.find("pebble") != std::string::npos ||
                 copy.key.find("rock") != std::string::npos ||
                 copy.key.find("stone") != std::string::npos);
      // TIE has no baked light of its own: time of day x 2, which is shrub_inst's x 4 x this
      // (a model in the place of several protos keeps its own colors: brought to its trunk's
      // texture, a tree's leaves would turn brown)
      auto own = lib.own_colors.find(copy.key);
      if (own != lib.own_colors.end()) {
        for (int c = 0; c < 3; c++) {
          b.tint[c] = std::clamp(own->second[c] / std::max(mesh.avg[c], 0.02f), 0.2f, 2.5f);
        }
      } else if (!whole_tree && copy.tex >= 0 && (size_t)copy.tex < textures.size()) {
        Vec3 want = texture_average(textures[copy.tex]);
        for (int c = 0; c < 3; c++) {
          b.tint[c] = std::clamp(want[c] / std::max(mesh.avg[c], 0.02f), 0.4f, 2.5f);
        }
      }
      if (g_game_version == GameVersion::Jak1 && b.stone && !whole_tree && copy.tex >= 0 &&
          (size_t)copy.tex < textures.size() && !textures[copy.tex].data.empty()) {
        const auto& t = textures[copy.tex];
        auto& rock = lib.rock_textures[t.debug_name];
        if (!rock) {
          rock = std::make_shared<RockTexture>();
          rock->w = t.w;
          rock->h = t.h;
          rock->data = t.data;
        }
        b.rock = rock;
      }
      it = batch_of.emplace(std::make_pair(copy.key, m), data->batches.size()).first;
      data->batches.push_back(std::move(b));
    }

    Vec3 msize = mesh.hi - mesh.lo;
    msize = Vec3(msize.x(), mesh.hi.y() - mesh.foot_y, msize.z());
    Vec3 mfoot((mesh.lo.x() + mesh.hi.x()) * 0.5f, mesh.foot_y, (mesh.lo.z() + mesh.hi.z()) * 0.5f);
    const auto& mat = copy.wind ? tree.wind_instance_info[copy.instance].matrix
                                : tree.packed_vertices.matrices[copy.matrix_idx];
    Affine full;
    if (whole_tree) {
      // upright in the place of them all: as tall as they reach, turned as the copy is, its foot
      // where the copy's own is (the middle of its lowest vertices: a leaning palm's box has its
      // middle meters from where the palm stands)
      const auto& [lo, hi] = whole[pi];
      Vec3 foot((copy.wlo.x() + copy.whi.x()) * 0.5f, copy.wlo.y(), (copy.wlo.z() + copy.whi.z()) * 0.5f);
      if (!copy.wind) {
        const float low =
            copy.wlo.y() + std::max((copy.whi.y() - copy.wlo.y()) * 0.04f, 0.25f * kMeter);
        double sx = 0, sz = 0;
        int n = 0;
        for (u32 g : copy.groups) {
          for (u32 v = group_first[g]; v < group_first[g + 1] && v < verts.size(); v++) {
            if (verts[v].y <= low) {
              sx += verts[v].x;
              sz += verts[v].z;
              n++;
            }
          }
        }
        if (n) {
          foot = Vec3(sx / n, copy.wlo.y(), sz / n);
        }
      }
      float h = std::max(hi.y() - foot.y(), 1.f);
      float w = std::max(std::max(hi.x() - lo.x(), hi.z() - lo.z()), 1.f);
      float s = std::min(h / std::max(msize.y(), 1.f),
                         1.6f * w / std::max(std::max(msize.x(), msize.z()), 1.f));
      full = yaw_scale(std::atan2(-mat[0].z(), mat[0].x()), s, Vec3(0, 0, 0));
      full.t = foot - full.turn(mfoot);
    } else {
      // into the proto's place as it is, the foot on its foot, as tall (not turned at random, not
      // sunk, unlike a plant: a crate has a front and stands on its bottom)
      float h = std::max(copy.hi.y() - copy.lo.y(), 1.f);
      float w = std::max(std::max(copy.hi.x() - copy.lo.x(), copy.hi.z() - copy.lo.z()), 1.f);
      float s = std::min(h / std::max(msize.y(), 1.f),
                         1.6f * w / std::max(std::max(msize.x(), msize.z()), 1.f));
      Vec3 pfoot((copy.lo.x() + copy.hi.x()) * 0.5f, copy.lo.y(), (copy.lo.z() + copy.hi.z()) * 0.5f);
      Affine fit = yaw_scale(0.f, s, Vec3(0, 0, 0));
      fit.t = pfoot - fit.turn(mfoot);
      Affine place{{Vec3(mat[0].x(), mat[0].y(), mat[0].z()), Vec3(mat[1].x(), mat[1].y(), mat[1].z()),
                    Vec3(mat[2].x(), mat[2].y(), mat[2].z())},
                   Vec3(mat[3].x(), mat[3].y(), mat[3].z())};
      full = place.after(fit);
    }

    auto& b = data->batches[it->second];
    GpuInstance inst;
    for (int c = 0; c < 3; c++) {
      inst.col[c][0] = full.c[c].x();
      inst.col[c][1] = full.c[c].y();
      inst.col[c][2] = full.c[c].z();
      inst.col[c][3] = 0;
    }
    inst.col[0][3] = whole_tree && !copy.wind
                         ? average_color(tree, copy.groups, group_first)
                         : (float)copy.color;
    inst.col[3][0] = full.t.x();
    inst.col[3][1] = full.t.y();
    inst.col[3][2] = full.t.z();
    inst.col[3][3] = 1;
    if (b.rock) {
      // (a rock's baked light goes from dark at its foot to bright at its top: one of each, blended
      // by height in shrub_inst.vert. col[3][3]: the top's + 2, 1 = none)
      inst.col[0][3] = average_color(tree, copy.groups, group_first, copy.wlo.y(), copy.whi.y(), 0.f, 0.3f);
      inst.col[3][3] =
          2.f + average_color(tree, copy.groups, group_first, copy.wlo.y(), copy.whi.y(), 0.7f, 1.f);
    }
    b.instances.push_back(inst);
    Vec3 center = full.apply((mesh.lo + mesh.hi) * 0.5f);
    float scale = std::max({full.c[0].length(), full.c[1].length(), full.c[2].length()});
    piece_sphere[pi] = math::Vector4f(center.x(), center.y(), center.z(),
                                      scale * (mesh.hi - mesh.lo).length() * 0.5f);
    b.spheres.push_back(piece_sphere[pi]);
    b.tiers.push_back(0);
    piece_batch[pi] = (int)it->second;
    (*replaced)++;
    wind_replaced += copy.wind;
  }

  // the game's own go where the model is drawn. A static proto's vertices fade out: flagged in the
  // normal's 2 unused bits (normal_in.w in tfrag3.vert), which nothing else reads. A wind instance
  // isn't drawn within the model's reach (Tie3::render_tree_wind): kept for that, the sphere of the
  // model that stands in for it (a trunk's, if it's a part) and which reach that one has
  int wind_hidden = 0;
  for (size_t pi = 0; pi < pieces.size(); pi++) {
    const auto& p = pieces[pi];
    const int owner = p.has_models ? (int)pi : p.anchor;
    if (owner < 0) {
      continue;
    }
    const bool far_imp = piece_batch[owner] >= 0 && data->batches[piece_batch[owner]].far_imp;
    if (p.wind) {
      tree.enh_wind_replaced[p.instance] = piece_sphere[owner];
      tree.enh_wind_far[p.instance] = far_imp;
      wind_hidden++;
    } else {
      // (01: back past the level's models' reach, 11: past a tree's, kTreeReach)
      const u32 flag = far_imp ? 3u : 1u;
      for (u32 g : p.groups) {
        for (u32 v = group_first[g]; v < group_first[g + 1] && v < verts.size(); v++) {
          verts[v].nor = (verts[v].nor & 0x3fffffffu) | (flag << 30);
        }
      }
    }
  }
  if (wind_replaced || hidden_parts) {
    lg::info("[enhanced] scenery: TIE tree {}: {} wind instances get a model, {} parts hidden with their tree "
             "({} of them in the wind)",
             tree_idx, wind_replaced, hidden_parts, wind_hidden - wind_replaced);
  }
  data->impostors = !data->batches.empty();
  for (const auto& b : data->batches) {
    // (a model already drawn has its pictures on the GPU only, as a level coming in later finds it)
    const auto& mesh = lib.meshes[b.mesh];
    data->impostors = data->impostors && (!mesh.imp_rgba.empty() || mesh.imp_tex);
  }
  register_tree(data);
  tree.enh_scenery = data;
}

void upload_cutout(const std::vector<u8>& rgba, int w, int h, bool keep_color = false, int grid = 0);

// its atlas's pictures per side (a model imported earlier has 8 x 8 of 128 pixels)
int imp_grid(const Mesh& mesh) {
  if (mesh.imp_views > 0) {
    return mesh.imp_views;
  }
  return mesh.imp_w % 128 == 0 ? 8 : kImpGrid;
}

void make_gl(Mesh& mesh, Library& lib) {
  if (!lib.instance_vbo) {
    glGenBuffers(1, &lib.instance_vbo);
  }
  glGenVertexArrays(1, &mesh.vao);
  glBindVertexArray(mesh.vao);
  glGenBuffers(1, &mesh.vbo);
  glBindBuffer(GL_ARRAY_BUFFER, mesh.vbo);
  glBufferData(GL_ARRAY_BUFFER, mesh.verts.size() * sizeof(Mesh::Vertex), mesh.verts.data(),
               GL_STATIC_DRAW);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Mesh::Vertex),
                        (void*)offsetof(Mesh::Vertex, x));
  glEnableVertexAttribArray(1);
  glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Mesh::Vertex),
                        (void*)offsetof(Mesh::Vertex, s));
  glEnableVertexAttribArray(2);
  glVertexAttribPointer(2, 4, GL_INT_2_10_10_10_REV, GL_TRUE, sizeof(Mesh::Vertex),
                        (void*)offsetof(Mesh::Vertex, normal));
  glEnableVertexAttribArray(7);
  glVertexAttribPointer(7, 1, GL_FLOAT, GL_FALSE, sizeof(Mesh::Vertex),
                        (void*)offsetof(Mesh::Vertex, wind));
  glBindBuffer(GL_ARRAY_BUFFER, lib.instance_vbo);
  for (int c = 0; c < 4; c++) {
    glEnableVertexAttribArray(3 + c);
    glVertexAttribPointer(3 + c, 4, GL_FLOAT, GL_FALSE, sizeof(GpuInstance),
                          (void*)(sizeof(float) * 4 * c));
    glVertexAttribDivisor(3 + c, 1);
  }
  glGenBuffers(1, &mesh.ibo);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh.ibo);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, mesh.indices.size() * sizeof(u32), mesh.indices.data(),
               GL_STATIC_DRAW);
  glBindVertexArray(0);

  auto shared = lib.textures.find(mesh.tex_key);
  if (shared != lib.textures.end()) {
    mesh.tex = shared->second;
    mesh.rgba = {};
    return;
  }
  glGenTextures(1, &mesh.tex);
  lib.textures.emplace(mesh.tex_key, mesh.tex);
  glBindTexture(GL_TEXTURE_2D, mesh.tex);
  upload_cutout(mesh.rgba, mesh.tex_w, mesh.tex_h);
  mesh.rgba = {};  // (on the GPU now)
}

// A cutout texture with its mipmaps made here: each level's alpha scaled so as much of it passes
// the cutout as of the full size one. Plain averaging lets thin blades fade below the cutout a
// few levels down, so far grass thins out and vanishes (Castano, "Computing alpha mipmaps").
// keep_color (an impostor's pictures, black around what's in them): each level's colors averaged by
// their alpha and spread over the empty texels next to them, or thin things go black far away.
// (grid: an atlas of grid x grid pictures, each keeps its own coverage: the thin views of an edge-on
// rock can't hold theirs at a small mip, and a scale for the whole atlas would swell all the others)
void upload_cutout(const std::vector<u8>& rgba, int w, int h, bool keep_color, int grid) {
  auto bleed = [&](std::vector<u8>& px, int pw, int ph) {
    for (int pass = 0; pass < 2; pass++) {
      const std::vector<u8> from = px;
      for (int y = 0; y < ph; y++) {
        for (int x = 0; x < pw; x++) {
          u8* p = &px[((size_t)y * pw + x) * 4];
          if (p[3] != 0 || (p[0] | p[1] | p[2]) != 0) {
            continue;
          }
          u32 sum[3] = {0, 0, 0}, n = 0;
          for (int dy = -1; dy <= 1; dy++) {
            for (int dx = -1; dx <= 1; dx++) {
              int sx = x + dx, sy = y + dy;
              if (sx < 0 || sy < 0 || sx >= pw || sy >= ph) {
                continue;
              }
              const u8* q = &from[((size_t)sy * pw + sx) * 4];
              if (q[3] != 0 || (q[0] | q[1] | q[2]) != 0) {
                sum[0] += q[0];
                sum[1] += q[1];
                sum[2] += q[2];
                n++;
              }
            }
          }
          if (n > 0) {
            p[0] = (u8)(sum[0] / n);
            p[1] = (u8)(sum[1] / n);
            p[2] = (u8)(sum[2] / n);
          }
        }
      }
    }
  };
  constexpr float kCut = 0.5f;  // (about where the shrubs' alpha test cuts the texture's alpha)
  auto coverage = [&](const std::vector<u8>& px, float scale) {
    size_t n = 0;
    for (size_t p = 3; p < px.size(); p += 4) {
      n += px[p] * scale > kCut * 255.f;
    }
    return (float)n / std::max<size_t>(px.size() / 4, 1);
  };
  const float want = coverage(rgba, 1.f);
  std::vector<float> cell_share((size_t)grid * grid, 0.f);
  for (int y = 0; grid > 0 && y < h; y++) {
    for (int x = 0; x < w; x++) {
      cell_share[(size_t)(y * grid / h) * grid + x * grid / w] +=
          rgba[((size_t)y * w + x) * 4 + 3] > kCut * 255.f ? 1.f : 0.f;
    }
  }
  for (auto& s : cell_share) {
    s /= (float)w * h / (grid * grid);
  }
  std::vector<u8> level = rgba, next;
  if (keep_color) {
    bleed(level, w, h);
  }
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, level.data());
  int level_w = w, level_h = h;
  // the box filter runs on the unscaled levels; only what's uploaded gets its alpha scaled
  for (int mip = 1; level_w > 1 || level_h > 1; mip++) {
    int nw = std::max(level_w / 2, 1), nh = std::max(level_h / 2, 1);
    next.assign((size_t)nw * nh * 4, 0);
    for (int y = 0; y < nh; y++) {
      for (int x = 0; x < nw; x++) {
        for (int c = 0; c < 4; c++) {
          u32 sum = 0;
          for (int dy = 0; dy < 2; dy++) {
            for (int dx = 0; dx < 2; dx++) {
              int sx = std::min(2 * x + dx, level_w - 1), sy = std::min(2 * y + dy, level_h - 1);
              sum += level[((size_t)sy * level_w + sx) * 4 + c];
            }
          }
          next[((size_t)y * nw + x) * 4 + c] = (u8)((sum + 2) / 4);
        }
        if (keep_color) {
          u32 weight = 0, sum[3] = {0, 0, 0};
          for (int dy = 0; dy < 2; dy++) {
            for (int dx = 0; dx < 2; dx++) {
              int sx = std::min(2 * x + dx, level_w - 1), sy = std::min(2 * y + dy, level_h - 1);
              const u8* q = &level[((size_t)sy * level_w + sx) * 4];
              weight += q[3];
              for (int c = 0; c < 3; c++) {
                sum[c] += q[c] * (u32)q[3];
              }
            }
          }
          if (weight > 0) {
            for (int c = 0; c < 3; c++) {
              next[((size_t)y * nw + x) * 4 + c] = (u8)(sum[c] / weight);
            }
          }
        }
      }
    }
    level.swap(next);
    level_w = nw;
    level_h = nh;
    if (keep_color) {
      bleed(level, level_w, level_h);
    }
    std::vector<u8> scaled = level;
    if (grid > 0) {
      // each picture: the alpha scale that leaves its share of pixels above the cut
      std::vector<u32> hist((size_t)grid * grid * 256, 0);
      for (int y = 0; y < level_h; y++) {
        for (int x = 0; x < level_w; x++) {
          const size_t cell = (size_t)(y * grid / level_h) * grid + x * grid / level_w;
          hist[cell * 256 + level[((size_t)y * level_w + x) * 4 + 3]]++;
        }
      }
      std::vector<float> scale((size_t)grid * grid, 1.f);
      for (size_t cell = 0; cell < scale.size(); cell++) {
        const float n = cell_share[cell] * level_w * level_h / (grid * grid);
        float seen = 0.f;
        for (int a = 255; n > 0.f && a > 0; a--) {
          seen += hist[cell * 256 + a];
          if (seen >= n) {
            scale[cell] = std::min((kCut * 255.f + 1.f) / a, 8.f);
            break;
          }
        }
      }
      for (int y = 0; y < level_h; y++) {
        for (int x = 0; x < level_w; x++) {
          u8& a = scaled[((size_t)y * level_w + x) * 4 + 3];
          a = (u8)std::min(
              255.f, a * scale[(size_t)(y * grid / level_h) * grid + x * grid / level_w] + 0.5f);
        }
      }
    } else {
      // the alpha scale that keeps the coverage (bisection: coverage grows with the scale)
      float lo = 0.f, hi = 8.f;
      for (int it = 0; it < 12; it++) {
        float mid = 0.5f * (lo + hi);
        (coverage(level, mid) < want ? lo : hi) = mid;
      }
      for (size_t p = 3; p < scaled.size(); p += 4) {
        scaled[p] = (u8)std::min(255.f, scaled[p] * hi + 0.5f);
      }
    }
    glTexImage2D(GL_TEXTURE_2D, mip, GL_RGBA, level_w, level_h, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 scaled.data());
  }
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
}

// The crush map: a square of ground around Jak where whoever walks or drives through the grass
// leaves it lying, bent away from their path, rising back over a few seconds. Each cell holds the
// bend (direction x amount) and the height it was made at (m; grass far above or below isn't
// touched). Follows Jak a cell at a time; updated once a frame.
void update_crush(Library& lib) {
  auto& c = lib.crush;
  constexpr int N = Crush::kCells;
  const float cell = Crush::kCell * kMeter;
  using clock = std::chrono::steady_clock;
  const double now = std::chrono::duration<double>(clock::now().time_since_epoch()).count();
  if (now - c.last < 0.004) {
    return;  // (once a frame: every shrub tree draws)
  }
  const float dt = c.last > 0 ? (float)std::min(now - c.last, 0.1) : 0.f;
  c.last = now;
  const auto& pl = g_enhanced_player;
  if (!pl.valid || !g_enhanced_wind.push) {
    c.on = false;
    return;
  }
  if (c.rgb.empty()) {
    c.rgb.assign(N * N * 3, 0.f);
  }
  // follow Jak: the corner snapped to whole cells, the grid moved along
  int ox = (int)std::floor(pl.pos[0] / cell) - N / 2, oz = (int)std::floor(pl.pos[2] / cell) - N / 2;
  if (!c.on || ox != c.ox || oz != c.oz) {
    std::vector<float> moved(N * N * 3, 0.f);
    if (c.on) {
      for (int z = 0; z < N; z++) {
        for (int x = 0; x < N; x++) {
          int sx = x + ox - c.ox, sz = z + oz - c.oz;
          if (sx >= 0 && sx < N && sz >= 0 && sz < N) {
            for (int k = 0; k < 3; k++) {
              moved[(z * N + x) * 3 + k] = c.rgb[(sz * N + sx) * 3 + k];
            }
          }
        }
      }
    }
    c.rgb.swap(moved);
    c.ox = ox;
    c.oz = oz;
    c.on = true;
  }
  // rising back
  const float keep = std::exp(-dt / 2.5f);
  for (int p = 0; p < N * N; p++) {
    c.rgb[p * 3] *= keep;
    c.rgb[p * 3 + 1] *= keep;
  }
  // pressed where someone is now: away from them, as hard as the live push
  auto stamp = [&](const float* pos, float radius) {
    int r = (int)std::ceil(radius / cell);
    int cx = (int)std::floor(pos[0] / cell) - ox, cz = (int)std::floor(pos[2] / cell) - oz;
    for (int z = std::max(cz - r, 0); z <= std::min(cz + r, N - 1); z++) {
      for (int x = std::max(cx - r, 0); x <= std::min(cx + r, N - 1); x++) {
        float dx = (ox + x + 0.5f) * cell - pos[0], dz = (oz + z + 0.5f) * cell - pos[2];
        float d = std::hypot(dx, dz);
        float t = std::clamp((d - radius * 0.25f) / (radius * 0.75f), 0.f, 1.f);
        float amount = 1.f - t * t * (3.f - 2.f * t);
        float* v = &c.rgb[(z * N + x) * 3];
        if (amount > std::hypot(v[0], v[1])) {
          v[0] = d > 1.f ? dx / d * amount : amount;
          v[1] = d > 1.f ? dz / d * amount : 0.f;
          v[2] = pos[1] / kMeter;
        }
      }
    }
  };
  stamp(pl.pos, g_enhanced_wind.push_radius * kMeter);
  const auto ps = enhanced_pushers_now();
  for (int i = 0; i < ps.count; i++) {
    stamp(ps.pos[i], ps.pos[i][3]);
  }
  if (!c.tex) {
    glGenTextures(1, &c.tex);
    glBindTexture(GL_TEXTURE_2D, c.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }
  glBindTexture(GL_TEXTURE_2D, c.tex);
  // (rows along z: the shader's v is z)
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB32F, N, N, 0, GL_RGB, GL_FLOAT, c.rgb.data());
}

// the impostor's atlas, and the quad all impostors share (its corners; the copies' columns from
// the instance buffer, as the models)
void make_imp_gl(Mesh& mesh, Library& lib) {
  if (!lib.imp_vao) {
    if (!lib.instance_vbo) {
      glGenBuffers(1, &lib.instance_vbo);
    }
    const float corners[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    glGenVertexArrays(1, &lib.imp_vao);
    glBindVertexArray(lib.imp_vao);
    glGenBuffers(1, &lib.imp_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, lib.imp_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
    glBindBuffer(GL_ARRAY_BUFFER, lib.instance_vbo);
    for (int c = 0; c < 4; c++) {
      glEnableVertexAttribArray(3 + c);
      glVertexAttribPointer(3 + c, 4, GL_FLOAT, GL_FALSE, sizeof(GpuInstance),
                            (void*)(sizeof(float) * 4 * c));
      glVertexAttribDivisor(3 + c, 1);
    }
    glBindVertexArray(0);
  }
  glGenTextures(1, &mesh.imp_tex);
  glBindTexture(GL_TEXTURE_2D, mesh.imp_tex);
  upload_cutout(mesh.imp_rgba, mesh.imp_w, mesh.imp_h, true, imp_grid(mesh));
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  if (!mesh.imp_nrm.empty()) {
    glGenTextures(1, &mesh.imp_nrm_tex);
    glBindTexture(GL_TEXTURE_2D, mesh.imp_nrm_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, mesh.imp_w, mesh.imp_h, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 mesh.imp_nrm.data());
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }
  mesh.imp_rgba = {};  // (on the GPU now)
  mesh.imp_nrm = {};
}

}  // namespace

void enhanced_prepare_scenery(tfrag3::Level& level, const std::string& name) {
  // JAK_ENHANCED_SCENERY_LIST: the level's shrub and TIE protos and how many draws or copies use
  // each (to pick which to replace in scenery.json)
  static const bool list = std::getenv("JAK_ENHANCED_SCENERY_LIST") != nullptr;
  if (list) {
    std::map<std::string, int> uses;
    for (const auto& tree : level.shrub_trees) {
      for (const auto& draw : tree.static_draws) {
        if (draw.proto_idx < tree.proto_names.size()) {
          uses[tree.proto_names[draw.proto_idx]]++;
        }
      }
    }
    for (const auto& [proto, n] : uses) {
      lg::info("[enhanced] scenery list: {}: {} ({} draws)", name, proto, n);
    }
    if (!level.tie_trees[0].empty()) {
      std::map<std::string, int> strips;
      for (const auto& tree : level.tie_trees[0]) {
        for (const auto& draw : tree.static_draws) {
          for (const auto& vis : draw.vis_groups) {
            if (vis.tie_proto_idx < tree.proto_names.size()) {
              strips[tree.proto_names[vis.tie_proto_idx]]++;
            }
          }
        }
      }
      for (const auto& [proto, n] : strips) {
        lg::info("[enhanced] scenery list: {}: {} (tie, {} groups)", name, proto, n);
      }
    }
  }
  if (level.shrub_trees.empty() && level.tie_trees[0].empty()) {
    return;
  }
  auto& lib = library();
  std::lock_guard<std::mutex> lock(lib.mutex);
  load_config(lib);
  if (lib.protos.empty()) {
    return;
  }
  int replaced = 0;
  for (u32 t = 0; t < level.shrub_trees.size(); t++) {
    prepare_tree(level.shrub_trees[t], level.textures, t, lib, &replaced);
  }
  // (the most detailed TIE only: Tie3 draws the others just with a debug setting, then plain)
  for (u32 t = 0; t < level.tie_trees[0].size(); t++) {
    prepare_tie_tree(level.tie_trees[0][t], level.textures, t, lib, &replaced);
  }
  if (replaced) {
    lg::info("[enhanced] scenery: {}: {} copies get a detailed model", name, replaced);
  }
}

namespace {
math::Vector2f scenery_fade(const std::shared_ptr<void>& scenery) {
  if (!scenery || g_enhanced_scenery_dist <= 0.f) {
    return math::Vector2f(0, 0);
  }
  // the game's protos only where the models end: with their far pictures (impostors) out to
  // kImpReach, where the protos are a few pixels; else the far versions' reach (dithered: the two
  // differ, up close it showed)
  const auto& data = *static_cast<const SceneryTree*>(scenery.get());
  float end = data.impostors ? kImpReach * kMeter
                             : g_enhanced_scenery_dist * g_enhanced_scenery_scale * kFarReach * kMeter;
  return math::Vector2f(end * 0.85f, end);
}

void draw_scenery(const std::shared_ptr<void>& scenery,
                  const std::vector<u8>* proto_vis,
                  const TfragRenderSettings& settings,
                  SharedRenderState* render_state,
                  ScopedProfilerNode& prof);
}  // namespace

math::Vector2f enhanced_scenery_fade(const tfrag3::ShrubTree& tree) {
  return scenery_fade(tree.enh_scenery);
}

math::Vector2f enhanced_scenery_fade(const tfrag3::TieTree& tree) {
  return scenery_fade(tree.enh_scenery);
}

math::Vector2f enhanced_scenery_fade_far(const tfrag3::TieTree& tree) {
  if (!tree.enh_scenery || g_enhanced_scenery_dist <= 0.f) {
    return math::Vector2f(0, 0);
  }
  return math::Vector2f(kTreeReach * kMeter * 0.85f, kTreeReach * kMeter);
}

void enhanced_draw_scenery(const tfrag3::ShrubTree& tree,
                           const TfragRenderSettings& settings,
                           SharedRenderState* render_state,
                           ScopedProfilerNode& prof) {
  draw_scenery(tree.enh_scenery, nullptr, settings, render_state, prof);
}

void enhanced_draw_scenery(const tfrag3::TieTree& tree,
                           const std::vector<u8>* proto_vis,
                           const TfragRenderSettings& settings,
                           SharedRenderState* render_state,
                           ScopedProfilerNode& prof) {
  draw_scenery(tree.enh_scenery, proto_vis, settings, render_state, prof);
}

namespace {
// the last version a model has: its impostor (if it may use it), else its last far version
int last_version(const Library& lib, int m, bool impostor = true) {
  const auto& mesh = lib.meshes[m];
  if (impostor && (!mesh.imp_rgba.empty() || mesh.imp_tex)) {
    return kImp;
  }
  int last = 0;
  for (int k = 0; k < kFarLods && lib.meshes[m].far_lod >= 0; k++) {
    m = lib.meshes[m].far_lod;
    last = k + 1;
  }
  return last;
}

void draw_scenery(const std::shared_ptr<void>& scenery,
                  const std::vector<u8>* proto_vis,
                  const TfragRenderSettings& settings,
                  SharedRenderState* render_state,
                  ScopedProfilerNode& prof) {
  // (test: scenery.test_dist overrides the menu's detailed distance, 0 = none drawn, for A/B costs
  // in one run)
  static const EnhancedTune k_test_dist("scenery.test_dist", -1.f);
  const float dist = k_test_dist >= 0.f ? (float)k_test_dist : g_enhanced_scenery_dist;
  if (!scenery || dist <= 0.f) {
    return;
  }
  auto& lib = library();
  std::unique_lock<std::mutex> lock(lib.mutex, std::try_to_lock);
  if (!lock.owns_lock()) {
    return;  // (the loader is reading a model for a level coming in: the game's protos for now)
  }
  const auto& data = *static_cast<const SceneryTree*>(scenery.get());
  // each version reaches one detailed distance further (the impostor: to kImpReach); a copy near
  // the end of its version's reach swaps to the next over the last part of it (both drawn,
  // complementary pixels: shrub.frag's enh_xfade)
  const float step = dist * g_enhanced_scenery_scale * kMeter;
  const float swap = step * 0.2f;
  static const EnhancedTune k_lod_size("scenery.lod_size", 2.f);  // m (0: every copy at step)
  static const EnhancedTune k_lod_min("scenery.lod_min", 0.3f);
  static const EnhancedTune k_tilt_reach("scenery.tilt_reach", kTiltedReach);  // m
  static const EnhancedTune k_tilt_size("scenery.tilt_size", 0.f);
  static const EnhancedTune k_coarse("scenery.coarse", 1.f);
  // (m of radius: bigger copies are never thinned out far away. A stone of a few pixels isn't
  // missed, a tree gone at 300 m is: its own proto is hidden out to the impostors' reach)
  static const EnhancedTune k_thin_size("scenery.thin_size", 4.f);
  const float tree_far_end = data.impostors ? kImpReach * kMeter : step * kFarReach;
  const auto& cam = settings.camera.trans;
  const auto tree_fade = scenery_fade(scenery);
  const math::Vector2f far_fade =
      tree_fade.y() > 0.f ? math::Vector2f(kTreeReach * kMeter * 0.85f, kTreeReach * kMeter)
                          : math::Vector2f(0, 0);
  using clock = std::chrono::steady_clock;
  static const auto start = clock::now();
  const float now = std::chrono::duration<float>(clock::now() - start).count();

  // the copies to draw: per batch, per version (the far versions, then the impostor last)
  lib.copies.resize(data.batches.size());
  bool any = false;
  size_t tilt_held = 0, coarse_held = 0;
  for (size_t bi = 0; bi < data.batches.size(); bi++) {
    const auto& b = data.batches[bi];
    const auto& mesh = lib.meshes[b.mesh];
    auto& out = lib.copies[bi];
    for (auto& c : out) {
      c.clear();
    }
    if (proto_vis && b.proto >= 0 && !(*proto_vis)[b.proto]) {
      continue;  // (the game has hidden this proto just now, as it's done with the level's own)
    }
    const int last = last_version(lib, b.mesh);
    const float far_end = b.far_imp ? kTreeReach * kMeter : tree_far_end;
    const float thin_from = std::max(far_end * 0.5f, (kFarLods + 1.5f) * step);
    for (size_t i = 0; i < b.instances.size(); i++) {
      const auto& s = b.spheres[i];
      float dx = s.x() - cam.x(), dy = s.y() - cam.y(), dz = s.z() - cam.z();
      float d2 = dx * dx + dy * dy + dz * dz;
      float reach = far_end + s.w();
      if (d2 > reach * reach || b.tiers[i] > g_enhanced_vegetation ||
          !sphere_in_view_ref(s, settings.camera.planes)) {
        continue;
      }
      float d = std::sqrt(d2);
      GpuInstance inst = b.instances[i];
      // a tilted copy stays a far version while it's more than a few pixels: its picture, a flat quad,
      // shows the part the ground hides on the model, and seen from below its own horizon there's
      // no picture at all
      // (small copies swap sooner: a version's reach scales with the copy's size, down to
      // scenery.lod_min of it below scenery.lod_size m of radius; a 0.65 m pebble heap of 3000
      // triangles was a few pixels at 60 m)
      float st = step, sw = swap, size = 1.f;
      if (k_lod_size > 0.f) {
        size = std::clamp(s.w() / (k_lod_size * kMeter), std::min((float)k_lod_min, 1.f), 1.f);
        st = step * size;
        sw = st * 0.2f;
      }
      // (scenery.tilt_size 1: a tilted copy's reach scales with its size as well)
      const float tilt_end = k_tilt_reach * kMeter * (k_tilt_size > 0.f ? size : 1.f);
      int last_here = last;
      bool coarse = false;
      if (last == kImp && d < tilt_end) {
        const auto& up = inst.col[1];
        const float up2 = up[0] * up[0] + up[1] * up[1] + up[2] * up[2];
        const float seen_y = (up[0] * (cam.x() - inst.col[3][0]) + up[1] * (cam.y() - inst.col[3][1]) +
                              up[2] * (cam.z() - inst.col[3][2])) / std::max(up2, 1e-6f);
        if (up[1] * up[1] < 0.989f * up2 || seen_y < (mesh.lo.y() + mesh.hi.y()) * 0.5f) {
          // (scenery.coarse 1: past its far version's reach a stone's coarse version, not that
          // far version out to the tilted reach: 1190 copies of 1000 triangles each landing at the
          // desert's east cliffs)
          // (a tree its far version: seen from the ground it's always from below its horizon, and a
          // coarse version's few big leaves swapped with the picture's in holes)
          coarse = b.far_imp || (k_coarse > 0.f && mesh.coarse >= 0);
          if (!coarse) {
            last_here = kFarLods;
          }
        }
      }
      // the slot a version goes to: a tilted copy's picture is its coarse version
      const int held = b.far_imp ? kFarLods : kCoarse;
      auto slot = [&](int v) { return coarse && v == kImp ? held : v; };
      int k = std::min((int)(d / st), last_here);
      if (last_here != last && d >= kImp * st) {
        tilt_held++;  // (a tilted copy kept a far version where it'd be a picture)
      }
      float into = d - (k + 1) * st + sw;  // how far into the swap to the next version
      const float coarse_band = tilt_end * 0.1f;
      if (k < last_here && into > 0.f) {
        float f = std::min(into / sw, 1.f);
        inst.col[1][3] = f;
        inst.col[2][3] = -1.f;
        out[slot(k)].push_back(inst);
        inst.col[2][3] = 1.f;
        out[slot(k + 1)].push_back(inst);
      } else if (coarse && k == kImp) {
        // (its coarse version, then over the end of the tilted reach to its picture)
        coarse_held++;
        float into_imp = d - (tilt_end - coarse_band);
        if (into_imp > 0.f) {
          inst.col[1][3] = std::min(into_imp / coarse_band, 1.f);
          inst.col[2][3] = -1.f;
          out[held].push_back(inst);
          inst.col[2][3] = 1.f;
          out[kImp].push_back(inst);
        } else {
          out[held].push_back(inst);
        }
      } else if (k == kImp && d > thin_from && s.w() < k_thin_size * kMeter) {
        // far out fewer copies (the ones a stable hash ranks last go first, fading out over a
        // band): a few pixels each, most of them are just cost there
        float keep = 1.f - (1.f - kThinKeep) * std::min((d - thin_from) / (far_end - thin_from), 1.f);
        float shown = std::clamp((keep - hash01((u32)bi, (u32)i, 7)) / 0.1f, 0.f, 1.f);
        if (shown <= 0.f) {
          continue;
        }
        if (shown < 1.f) {
          inst.col[1][3] = 1.f - shown;
          inst.col[2][3] = -1.f;
        }
        out[k].push_back(inst);
      } else {
        out[k].push_back(inst);
      }
      any = true;
    }
  }
  {
    // (test: scenery.test_skip, a mask of versions not drawn (1 the models, 2 their far versions,
    // 4 the impostors, 8 the coarse versions); scenery.test_log 1: the copies and triangles drawn
    // per version, every 5 s)
    static const EnhancedTune k_skip("scenery.test_skip", 0.f);
    static const EnhancedTune k_log("scenery.test_log", 0.f);
    const int skip = (int)k_skip;
    // (every 5 s, each tree drawn in that frame)
    static float log_at = -10.f;
    bool log_now = false;
    if (k_log > 0.f) {
      if (now - log_at > 5.f) {
        log_at = now;
      }
      log_now = now - log_at < 0.004f;
    }
    size_t n[kCoarse + 1] = {}, tris[kCoarse + 1] = {};
    for (size_t bi = 0; bi < data.batches.size(); bi++) {
      int m = data.batches[bi].mesh;  // (each version's mesh: the last far version stands in)
      const int cm = m >= 0 ? lib.meshes[m].coarse : -1;
      for (int k = 0; k <= kCoarse; k++) {
        auto& o = lib.copies[bi][k];
        if (log_now) {
          n[k] += o.size();
          if (k <= kFarLods && m >= 0) {
            tris[k] += o.size() * lib.meshes[m].indices.size() / 3;
          } else if (k == kCoarse && cm >= 0) {
            tris[k] += o.size() * lib.meshes[cm].indices.size() / 3;
          }
        }
        if (skip & (1 << k)) {
          o.clear();
        }
        if (k < kFarLods && m >= 0 && lib.meshes[m].far_lod >= 0) {
          m = lib.meshes[m].far_lod;
        }
      }
    }
    if (log_now) {
      lg::info(
          "[enhanced] scenery draw: {} batches, copies {} / {} / {} / coarse {}, triangles {}k / {}k / "
          "coarse {}k, tilted held {} / coarse {}",
          data.batches.size(), n[0], n[1], n[2], n[kCoarse], tris[0] / 1000, tris[1] / 1000,
          tris[kCoarse] / 1000, tilt_held, coarse_held);
      if (k_log > 1.f) {
        for (size_t bi = 0; bi < data.batches.size(); bi++) {
          const auto& b = data.batches[bi];
          const auto& mesh = lib.meshes[b.mesh];
          const int f = mesh.far_lod;
          // (and its nearest copy, m: where a level's models end)
          float near2 = 1e30f;
          for (const auto& s : b.spheres) {
            const float dx = s.x() - cam.x(), dy = s.y() - cam.y(), dz = s.z() - cam.z();
            near2 = std::min(near2, dx * dx + dy * dy + dz * dz);
          }
          lg::info("[enhanced] scenery batch {}: {}{} nearest {:.0f} m, tris {} / {}, radius {:.2f} m, "
                   "copies {} / {} / {}",
                   bi, mesh.file, b.far_imp ? " (far)" : "", std::sqrt(near2) / kMeter, mesh.indices.size() / 3,
                   f >= 0 ? lib.meshes[f].indices.size() / 3 : 0,
                   b.spheres.empty() ? 0.f : b.spheres[0].w() / kMeter, lib.copies[bi][0].size(),
                   lib.copies[bi][1].size(), lib.copies[bi][2].size());
        }
      }
    }
  }
  if (!any || !render_state->shaders[ShaderId::SHRUB_INST].okay() ||
      !render_state->shaders[ShaderId::SHRUB_IMP].okay()) {
    return;
  }
  static EnhancedGpuSpan span("scenery");
  EnhancedGpuSpan::Scope span_scope(span, render_state->frame_idx);

  // the models and their far versions
  bool setup = false;
  auto& sh = render_state->shaders[ShaderId::SHRUB_INST];
  for (size_t bi = 0; bi < data.batches.size(); bi++) {
    const auto& b = data.batches[bi];
    auto& mesh = lib.meshes[b.mesh];
    const auto& out = lib.copies[bi];
    // the model and its far versions (the last one stands in for any missing)
    // (and the coarse version, in its slot; none in the impostor's)
    std::array<Mesh*, kCoarse + 1> lods{};
    lods[0] = &mesh;
    bool some = !out[0].empty();
    for (int k = 1; k <= kFarLods; k++) {
      lods[k] = lods[k - 1]->far_lod >= 0 ? &lib.meshes[lods[k - 1]->far_lod] : lods[k - 1];
      some = some || !out[k].empty();
    }
    if (mesh.coarse >= 0 && !out[kCoarse].empty()) {
      lods[kCoarse] = &lib.meshes[mesh.coarse];
      some = true;
      if (!lods[kFarLods]->vao) {
        make_gl(*lods[kFarLods], lib);  // (first: the coarse version shares its texture)
      }
    }
    if (!some) {
      continue;
    }
    for (int k = 0; k <= kCoarse; k++) {
      if (lods[k] && !out[k].empty() && !lods[k]->vao) {
        make_gl(*lods[k], lib);
      }
    }
    if (!setup) {
      setup = true;
      first_tfrag_draw_setup(settings.camera, render_state, ShaderId::SHRUB_INST);
      glUniform1f(glGetUniformLocation(sh.id(), "enh_wet"), g_enhanced_wind.wet);
      glUniform1i(glGetUniformLocation(sh.id(), "tex_T10"), 10);
      // wind and the push of Jak and whoever is near him, as the shrubs
      glUniform1f(glGetUniformLocation(sh.id(), "enh_time"), now);
      const auto& pl = g_enhanced_player;
      glUniform4f(glGetUniformLocation(sh.id(), "enh_player"), pl.pos[0], pl.pos[1], pl.pos[2],
                  pl.valid && g_enhanced_wind.push ? g_enhanced_wind.push_radius * kMeter : 0.f);
      const auto ps = enhanced_pushers_now();
      int pushers = g_enhanced_wind.push ? ps.count : 0;
      glUniform1i(glGetUniformLocation(sh.id(), "enh_pusher_count"), pushers);
      if (pushers > 0) {
        glUniform4fv(glGetUniformLocation(sh.id(), "enh_pushers"), pushers, &ps.pos[0][0]);
      }
      // where the grass still lies
      update_crush(lib);
      const auto& cr = lib.crush;
      const float cell = Crush::kCell * kMeter;
      glUniform4f(glGetUniformLocation(sh.id(), "enh_crush"), cr.ox * cell, cr.oz * cell,
                  Crush::kCells * cell, cr.on && cr.tex ? 1.f : 0.f);
      glUniform1i(glGetUniformLocation(sh.id(), "tex_T2"), 2);
      glActiveTexture(GL_TEXTURE2);
      glBindTexture(GL_TEXTURE_2D, cr.tex);
      glActiveTexture(GL_TEXTURE0);
    }
    {
      // (where the game's own protos come back: per batch, a tree's far pictures reach further)
      const auto& fade = b.far_imp ? far_fade : tree_fade;
      glUniform2f(glGetUniformLocation(sh.id(), "enh_lod"), fade.x(), fade.y());
    }
    if (b.rock && !b.rock->tex) {
      auto& r = *b.rock;
      glGenTextures(1, &r.tex);
      glBindTexture(GL_TEXTURE_2D, r.tex);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, r.w, r.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, r.data.data());
      glGenerateMipmap(GL_TEXTURE_2D);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, 8.f);
      r.data = {};
    }
    glUniform1f(glGetUniformLocation(sh.id(), "enh_rock"), b.rock ? 1.f : 0.f);
    glUniform1i(glGetUniformLocation(sh.id(), "enh_rock_tex"), 3);
    if (b.rock) {
      glActiveTexture(GL_TEXTURE3);
      glBindTexture(GL_TEXTURE_2D, b.rock->tex);
      glActiveTexture(GL_TEXTURE0);
      const Vec3 mid = (mesh.lo + mesh.hi) * 0.5f, half = (mesh.hi - mesh.lo) * 0.5f;
      glUniform3f(glGetUniformLocation(sh.id(), "enh_box_mid"), mid.x(), mid.y(), mid.z());
      glUniform3f(glGetUniformLocation(sh.id(), "enh_box_half"), half.x(), half.y(), half.z());
    }
    // (a rock's color is the proto's texture itself)
    const float tint[3] = {b.rock ? 1.f : b.tint[0], b.rock ? 1.f : b.tint[1], b.rock ? 1.f : b.tint[2]};
    glUniform3f(glGetUniformLocation(sh.id(), "enh_base_rgb"), b.base_rgb[0] * tint[0],
                b.base_rgb[1] * tint[1], b.base_rgb[2] * tint[2]);
    glUniform3f(glGetUniformLocation(sh.id(), "enh_model_avg"), mesh.avg.x(), mesh.avg.y(),
                mesh.avg.z());
    glUniform2f(glGetUniformLocation(sh.id(), "enh_tip"), mesh.lo.y(),
                std::max(mesh.hi.y() - mesh.lo.y(), 1.f));
    glUniform1f(glGetUniformLocation(sh.id(), "enh_foliage"), b.foliage ? 1.f : 0.f);
    glUniform1f(glGetUniformLocation(sh.id(), "enh_stone"), b.stone ? 1.f : 0.f);
    glUniform1f(glGetUniformLocation(sh.id(), "enh_wind"),
                (b.foliage || b.sways) && g_enhanced_wind.enabled ? g_enhanced_wind.now() : 0.f);
    setup_tfrag_shader(render_state, b.mode, ShaderId::SHRUB_INST);

    glDisable(GL_PRIMITIVE_RESTART);
    glActiveTexture(GL_TEXTURE0);
    for (int k = 0; k <= kCoarse; k++) {
      const auto& copies = out[k];
      if (!lods[k] || copies.empty()) {
        continue;
      }
      const auto& m = *lods[k];
      glBindVertexArray(m.vao);
      glBindBuffer(GL_ARRAY_BUFFER, lib.instance_vbo);
      glBufferData(GL_ARRAY_BUFFER, copies.size() * sizeof(GpuInstance), copies.data(),
                   GL_STREAM_DRAW);
      glBindTexture(GL_TEXTURE_2D, m.tex);
      glDrawElementsInstanced(GL_TRIANGLES, m.indices.size(), GL_UNSIGNED_INT, nullptr,
                              copies.size());
      prof.add_draw_call();
      prof.add_tri(m.indices.size() / 3 * copies.size());
      span.count(m.indices.size() / 3 * copies.size());
    }
    glEnable(GL_PRIMITIVE_RESTART);
  }

  // the impostors: one quad a copy
  bool imp_setup = false;
  auto& ish = render_state->shaders[ShaderId::SHRUB_IMP];
  for (size_t bi = 0; bi < data.batches.size(); bi++) {
    const auto& b = data.batches[bi];
    auto& mesh = lib.meshes[b.mesh];
    const auto& copies = lib.copies[bi][kImp];
    if (copies.empty()) {
      continue;
    }
    if (!mesh.imp_tex) {
      make_imp_gl(mesh, lib);
    }
    if (!imp_setup) {
      imp_setup = true;
      first_tfrag_draw_setup(settings.camera, render_state, ShaderId::SHRUB_IMP);
      glUniform1f(glGetUniformLocation(ish.id(), "enh_wet"), g_enhanced_wind.wet);
      glUniform1i(glGetUniformLocation(ish.id(), "tex_T10"), 10);
      glUniform1f(glGetUniformLocation(ish.id(), "enh_time"), now);
      glUniform1i(glGetUniformLocation(ish.id(), "tex_T1"), 1);
    }
    {
      const auto& fade = b.far_imp ? far_fade : tree_fade;
      glUniform2f(glGetUniformLocation(ish.id(), "enh_lod"), fade.x(), fade.y());
    }
    glUniform3f(glGetUniformLocation(ish.id(), "enh_base_rgb"), b.base_rgb[0] * b.tint[0],
                b.base_rgb[1] * b.tint[1], b.base_rgb[2] * b.tint[2]);
    Vec3 center = (mesh.lo + mesh.hi) * 0.5f;
    glUniform4f(glGetUniformLocation(ish.id(), "enh_imp"), center.x(), center.y(), center.z(),
                (mesh.hi - mesh.lo).length() * 0.5f);
    glUniform1f(glGetUniformLocation(ish.id(), "enh_foliage"), b.foliage ? 1.f : 0.f);
    glUniform1f(glGetUniformLocation(ish.id(), "enh_stone"), b.stone ? 1.f : 0.f);
    glUniform2f(glGetUniformLocation(ish.id(), "enh_tip"), mesh.lo.y(),
                std::max(mesh.hi.y() - mesh.lo.y(), 1.f));
    glUniform1f(glGetUniformLocation(ish.id(), "enh_wind"),
                b.foliage && g_enhanced_wind.enabled ? g_enhanced_wind.now() : 0.f);
    glUniform1i(glGetUniformLocation(ish.id(), "enh_imp_normals"), mesh.imp_nrm_tex ? 1 : 0);
    glUniform1f(glGetUniformLocation(ish.id(), "enh_imp_grid"), (float)imp_grid(mesh));
    setup_tfrag_shader(render_state, b.mode, ShaderId::SHRUB_IMP);

    glBindVertexArray(lib.imp_vao);
    glBindBuffer(GL_ARRAY_BUFFER, lib.instance_vbo);
    glBufferData(GL_ARRAY_BUFFER, copies.size() * sizeof(GpuInstance), copies.data(),
                 GL_STREAM_DRAW);
    if (mesh.imp_nrm_tex) {
      glActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, mesh.imp_nrm_tex);
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, mesh.imp_tex);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, copies.size());
    prof.add_draw_call();
    prof.add_tri(2 * copies.size());
  }
  glBindVertexArray(0);
}
}  // namespace

GLuint enhanced_crush_map(float out[4]) {
  auto& lib = library();
  update_crush(lib);
  const auto& cr = lib.crush;
  const float cell = Crush::kCell * kMeter;
  out[0] = cr.ox * cell;
  out[1] = cr.oz * cell;
  out[2] = Crush::kCells * cell;
  out[3] = cr.on && cr.tex ? 1.f : 0.f;
  return cr.on ? cr.tex : 0;
}

namespace {
// the objects placed by hand (enhanced_set_placed), drawn by the first shrub tree near the camera
struct PlacedSet {
  std::vector<EnhancedPlaced> list;
  std::unordered_map<std::string, int> mesh_of;  // model -> its mesh in the library (-1: broken)
  // (the model, then its far versions)
  std::unordered_map<std::string, std::shared_future<std::shared_ptr<std::vector<Mesh>>>> loading;
  u64 drawn_frame = 0;
  u64 fade_from = 0;  // the frame they started being drawn again (placed.fade_in)
  // each object's light: the nearest vertex of the tree drawing it (its time of day color, its
  // baked light), worked out again when the tree or the place changes
  struct Lit {
    const tfrag3::ShrubTree* tree = nullptr;
    float pos[3] = {0, 0, 0};
    u16 tod = 0;
    float base = 0.5f;
  };
  std::vector<Lit> lit;
  // the trees' bounds (x, z, game units): whether one is near the camera
  std::unordered_map<const tfrag3::ShrubTree*, std::array<float, 4>> tree_bounds;
  // per mesh, per version, per look (tint and light): the copies
  struct Group {
    int mesh = -1;
    int version = 0;  // 0 the model, then its far versions, kImp its impostor
    float rgb[3] = {0.5f, 0.5f, 0.5f};
    std::vector<GpuInstance> copies;
  };
  std::vector<Group> groups;
};
PlacedSet g_placed;
std::mutex g_placed_mutex;  // the list (set by the editor, read by the renderer)

// the library's mesh for a model, loaded on a worker the first time it's asked for (the library
// locked): -1 while loading or broken
int placed_mesh(Library& lib, const std::string& model) {
  auto& p = g_placed;
  auto found = p.mesh_of.find(model);
  if (found != p.mesh_of.end()) {
    return found->second;
  }
  auto& job = p.loading[model];
  if (!job.valid()) {
    job = std::async(std::launch::async,
                     [model] {
                       auto chain = std::make_shared<std::vector<Mesh>>(1);
                       auto& mesh = chain->front();
                       mesh.file = model;
                       mesh.ok = load_mesh(mesh);
                       load_impostor(mesh);
                       if (mesh.ok) {
                         auto lods = load_far_versions(model);
                         std::move(lods.begin(), lods.end(), std::back_inserter(*chain));
                       }
                       return chain;
                     })
              .share();
    g_enhanced_level_ready.placed_loading = (int)p.loading.size();
  }
  if (job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
    return -1;
  }
  auto chain = job.get();
  int idx = -1;
  if (chain->front().ok) {
    idx = (int)lib.meshes.size();
    for (size_t k = 0; k < chain->size(); k++) {
      if (k + 1 < chain->size()) {
        (*chain)[k].far_lod = idx + (int)k + 1;
      }
      lib.meshes.push_back(std::move((*chain)[k]));
    }
  }
  p.mesh_of[model] = idx;
  p.loading.erase(model);
  g_enhanced_level_ready.placed_loading = (int)p.loading.size();
  return idx;
}
}  // namespace

std::string enhanced_scenery_file(const std::string& name) {
  return scenery_file(name).string();
}

std::vector<std::string> enhanced_scenery_models() {
  std::vector<std::string> out;
  std::error_code ec;
  for (const auto& dir : {scenery_dir(), editor_kit_dir()}) {
    for (const auto& e : fs::directory_iterator(dir, ec)) {
      const auto name = e.path().filename().string();
      if (e.path().extension() == ".glb" && name.find("_lod") == std::string::npos &&
          name.find("_col.glb") == std::string::npos) {
        out.push_back(name);
      }
    }
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

namespace {
u64 g_placed_version = 0;  // counts the lists set (the collision built again when it changes)

// the gameplay's clock, seconds
double play_time() {
  static const auto start = std::chrono::steady_clock::now();
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

// a moving object's place at time t: its offset (game units) and turn about the vertical (radians);
// still while editing (false)
bool placed_motion(const EnhancedPlaced& o, double t, float off[3], float* yaw) {
  off[0] = off[1] = off[2] = 0.f;
  *yaw = 0.f;
  if (!o.motion || g_enhanced_menu.editing()) {
    return false;
  }
  constexpr double kTau = 6.283185307179586;
  const double ph = kTau * t / std::max(o.period, 0.1f);
  switch (o.motion) {
    case kMotionMove: {
      const float s = (float)(0.5 - 0.5 * std::cos(ph));
      for (int k = 0; k < 3; k++) {
        off[k] = o.move[k] * s;
      }
      break;
    }
    case kMotionBob: {
      const float s = (float)std::sin(ph);
      for (int k = 0; k < 3; k++) {
        off[k] = o.move[k] * s;
      }
      break;
    }
    case kMotionSpin:
      *yaw = (float)std::fmod(ph, kTau);
      break;
    default:
      return false;
  }
  return true;
}

// a point of an object at rest where it is when moved (yaw about its foot, then the offset)
void moved_point(const float pos[3], const float off[3], float yaw, const float in[3], float out[3]) {
  const float x = in[0] - pos[0], z = in[2] - pos[2];
  const float c = std::cos(yaw), s = std::sin(yaw);
  out[0] = pos[0] + c * x + s * z + off[0];
  out[1] = in[1] + off[1];
  out[2] = pos[2] - s * x + c * z + off[2];
}

// the gameplay's own state: what's taken (back when), cooldowns, the checkpoint
struct PlayState {
  u64 version = ~0ull;
  std::unordered_map<size_t, double> hidden_until, cool_until;
  bool was_dead = false;
  bool have_put = false;  // the editor's "Put Jak Here", done when back in the game
  float put[3] = {0, 0, 0};
  bool have_checkpoint = false;
  float checkpoint[3] = {0, 0, 0};
  double last_t = 0;
};
PlayState g_play;
}

void enhanced_set_placed(const std::vector<EnhancedPlaced>& placed) {
  std::lock_guard<std::mutex> lock(g_placed_mutex);
  g_placed.list = placed;
  g_placed_version++;
}

bool enhanced_model_bounds(const std::string& model, float lo[3], float hi[3]) {
  auto& lib = library();
  std::unique_lock<std::mutex> lock(lib.mutex, std::try_to_lock);
  if (!lock.owns_lock()) {
    return false;
  }
  std::lock_guard<std::mutex> plock(g_placed_mutex);
  int m = placed_mesh(lib, model);
  if (m < 0) {
    return false;
  }
  const auto& mesh = lib.meshes[m];
  // (around its foot: the middle of its bottom)
  const float cx = (mesh.lo.x() + mesh.hi.x()) * 0.5f, cz = (mesh.lo.z() + mesh.hi.z()) * 0.5f;
  lo[0] = mesh.lo.x() - cx;
  lo[1] = mesh.lo.y() - mesh.foot_y;
  lo[2] = mesh.lo.z() - cz;
  hi[0] = mesh.hi.x() - cx;
  hi[1] = mesh.hi.y() - mesh.foot_y;
  hi[2] = mesh.hi.z() - cz;
  return true;
}

namespace {
// ---- the placed objects' collision: each model's shape (its triangles, fewer), the world's (all
// the solid objects' triangles where they stand), built again when the list changes
constexpr int kCollideTris = 300;            // a model's shape at most
constexpr float kCollideMinSize = 0.5f;      // m: smaller than this, not solid on its own (pebbles)
constexpr int kStoneTris = 40;               // a scenery stone's shape at most
constexpr bool kStonesSolid = false;         // the scenery's stones collide (build_collide_world)

struct CollideShape {
  bool ok = false;
  bool solid = false;  // on its own (collide -1): no see-through texture
  float size = 0.f;    // its biggest side, game units
  std::vector<Vec3> tris;  // around its foot, unscaled, three a triangle
};
std::unordered_map<int, CollideShape> g_shapes;  // by library mesh (the library locked)

struct CollideWorld {
  struct Obj {
    float lo[3], hi[3];  // (a moving one: all the places it goes)
    u32 first = 0, count = 0;
    EnhancedPlaced moving;  // its motion (motion 0: still)
  };
  std::vector<Obj> objs;
  std::vector<float> tris;   // 9 floats a triangle, game units
  std::vector<float> boxes;  // 6 a triangle: its bounds
  u64 version = ~0ull;
  bool pending = false;  // some models still loading: built again a little later
  std::chrono::steady_clock::time_point tried;
};
CollideWorld g_cworld;
std::mutex g_cworld_mutex;

const CollideShape& collide_shape(const Library& lib, int m, int max_tris = kCollideTris) {
  auto& s = g_shapes[m * 2 + (max_tris != kCollideTris)];
  if (s.ok) {
    return s;
  }
  s.ok = true;
  const auto& mesh = lib.meshes[m];
  const Vec3 foot((mesh.lo.x() + mesh.hi.x()) * 0.5f, mesh.foot_y, (mesh.lo.z() + mesh.hi.z()) * 0.5f);
  const Vec3 ext = mesh.hi - mesh.lo;
  s.size = std::max({ext.x(), ext.y(), ext.z()});
  s.solid = !mesh.cutout;
  // a simple stand-in for its shape, if there is one (<file>_col.glb, the same space: a tree's
  // trunk as a cylinder, a cart as a box), else its own triangles
  Mesh proxy;
  proxy.file = fs::path(mesh.file).stem().string() + "_col.glb";
  const bool use_proxy =
      max_tris == kCollideTris && fs::exists(scenery_file(proxy.file)) && load_mesh(proxy);
  if (use_proxy) {
    s.solid = true;
  }
  const Mesh& src = use_proxy ? proxy : mesh;
  // (its positions only, the same ones joined: then fewer triangles, the shape kept)
  std::vector<float> pos(src.verts.size() * 3);
  for (size_t i = 0; i < src.verts.size(); i++) {
    pos[i * 3] = src.verts[i].x - foot.x();
    pos[i * 3 + 1] = src.verts[i].y - foot.y();
    pos[i * 3 + 2] = src.verts[i].z - foot.z();
  }
  std::vector<u32> remap(src.verts.size());
  const size_t nv = meshopt_generateVertexRemap(remap.data(), src.indices.data(), src.indices.size(),
                                                pos.data(), src.verts.size(), sizeof(float) * 3);
  std::vector<float> wpos(nv * 3);
  meshopt_remapVertexBuffer(wpos.data(), pos.data(), src.verts.size(), sizeof(float) * 3, remap.data());
  std::vector<u32> idx(src.indices.size());
  meshopt_remapIndexBuffer(idx.data(), src.indices.data(), src.indices.size(), remap.data());
  if (idx.size() > (size_t)max_tris * 3) {
    std::vector<u32> out(idx.size());
    float err = 0.f;
    // (a coarse one may lose more of the shape: else the error's limit stopped it at 1000 triangles)
    const bool coarse = max_tris != kCollideTris;
    size_t n = meshopt_simplify(out.data(), idx.data(), idx.size(), wpos.data(), nv, sizeof(float) * 3,
                                max_tris * 3, coarse ? 0.2f : 0.05f, meshopt_SimplifyPrune, &err);
    if (n > (size_t)max_tris * 3 * 2 || n < 3) {
      n = meshopt_simplifySloppy(out.data(), idx.data(), idx.size(), wpos.data(), nv, sizeof(float) * 3,
                                 max_tris * 3, coarse ? 1.f : 0.05f, &err);
    }
    if (n >= 3) {
      out.resize(n);
      idx = std::move(out);
    }
  }
  auto at = [&](u32 i) { return Vec3(wpos[i * 3], wpos[i * 3 + 1], wpos[i * 3 + 2]); };
  // outward as the game's are, (v1 - v0) x (v2 - v0): the volume they close is positive that way
  double vol = 0;
  for (size_t t = 0; t + 2 < idx.size(); t += 3) {
    const Vec3 a = at(idx[t]), b = at(idx[t + 1]), c = at(idx[t + 2]);
    vol += (b - a).cross(c - a).dot(a);
  }
  const bool flip = vol < 0;
  for (size_t t = 0; t + 2 < idx.size(); t += 3) {
    s.tris.push_back(at(idx[t]));
    s.tris.push_back(at(idx[flip ? t + 2 : t + 1]));
    s.tris.push_back(at(idx[flip ? t + 1 : t + 2]));
  }
  lg::info("[enhanced] collision: {} ({} triangles{})", mesh.file, s.tris.size() / 3,
           max_tris != kCollideTris ? ", scenery" : "");
  return s;
}

// the world's collision built again from the list (both locks held)
void build_collide_world(Library& lib, CollideWorld& w) {
  w.objs.clear();
  w.tris.clear();
  w.boxes.clear();
  w.pending = false;
  for (const auto& o : g_placed.list) {
    if (o.collide == 0 || o.ghost) {
      continue;
    }
    const int m = placed_mesh(lib, o.model);
    if (m < 0) {
      w.pending |= g_placed.mesh_of.find(o.model) == g_placed.mesh_of.end();
      continue;
    }
    const auto& s = collide_shape(lib, m);
    const float scale = std::max({std::abs(o.scale[0]), std::abs(o.scale[1]), std::abs(o.scale[2])});
    if (o.collide < 0 && (!s.solid || s.size * scale < kCollideMinSize * kMeter)) {
      continue;
    }
    float cols[3][3];
    enhanced_placed_axes(o, cols);
    // (a mirroring scale turns the triangles inside out: back the right way)
    const float det = cols[0][0] * (cols[1][1] * cols[2][2] - cols[2][1] * cols[1][2]) -
                      cols[1][0] * (cols[0][1] * cols[2][2] - cols[2][1] * cols[0][2]) +
                      cols[2][0] * (cols[0][1] * cols[1][2] - cols[1][1] * cols[0][2]);
    CollideWorld::Obj obj;
    obj.first = (u32)(w.tris.size() / 9);
    for (int k = 0; k < 3; k++) {
      obj.lo[k] = 1e30f;
      obj.hi[k] = -1e30f;
    }
    for (size_t t = 0; t + 2 < s.tris.size(); t += 3) {
      float v[3][3];
      for (int j = 0; j < 3; j++) {
        const Vec3& l = s.tris[t + (det < 0 && j ? 3 - j : j)];
        for (int r = 0; r < 3; r++) {
          v[j][r] = o.pos[r] + cols[0][r] * l.x() + cols[1][r] * l.y() + cols[2][r] * l.z();
        }
      }
      float lo[3], hi[3];
      for (int r = 0; r < 3; r++) {
        lo[r] = std::min({v[0][r], v[1][r], v[2][r]});
        hi[r] = std::max({v[0][r], v[1][r], v[2][r]});
        obj.lo[r] = std::min(obj.lo[r], lo[r]);
        obj.hi[r] = std::max(obj.hi[r], hi[r]);
      }
      for (int j = 0; j < 3; j++) {
        w.tris.insert(w.tris.end(), v[j], v[j] + 3);
      }
      w.boxes.insert(w.boxes.end(), {lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]});
    }
    obj.count = (u32)(w.tris.size() / 9) - obj.first;
    if (o.motion) {
      // (its box over all the places it goes)
      obj.moving.motion = o.motion;
      std::copy(o.move, o.move + 3, obj.moving.move);
      std::copy(o.pos, o.pos + 3, obj.moving.pos);
      obj.moving.period = o.period;
      float reach = 0.f;
      if (o.motion == kMotionSpin) {
        for (int c = 0; c < 4; c++) {
          const float x = (c & 1 ? obj.hi[0] : obj.lo[0]) - o.pos[0], z = (c & 2 ? obj.hi[2] : obj.lo[2]) - o.pos[2];
          reach = std::max(reach, std::sqrt(x * x + z * z));
        }
        obj.lo[0] = o.pos[0] - reach;
        obj.hi[0] = o.pos[0] + reach;
        obj.lo[2] = o.pos[2] - reach;
        obj.hi[2] = o.pos[2] + reach;
      } else {
        for (int k = 0; k < 3; k++) {
          const float a = o.motion == kMotionBob ? -std::abs(o.move[k]) : std::min(0.f, o.move[k]);
          const float b = o.motion == kMotionBob ? std::abs(o.move[k]) : std::max(0.f, o.move[k]);
          obj.lo[k] += a;
          obj.hi[k] += b;
        }
      }
    }
    if (obj.count) {
      w.objs.push_back(obj);
    }
  }

  // the scenery's stones (the rocks and slabs in the game's protos' places: those had none), the
  // ones big enough to stand on or bump into
  std::lock_guard<std::mutex> tlock(g_trees_mutex);
  int stones = 0;
  // (off for now: the placed rocks and slabs are walked through, as the user wants)
  if (kStonesSolid)
  for (const auto& weak : g_trees) {
    const auto tree = weak.lock();
    if (!tree) {
      continue;
    }
    for (const auto& b : tree->batches) {
      if (!b.stone || b.mesh < 0 || !lib.meshes[b.mesh].ok) {
        continue;
      }
      const auto& mesh = lib.meshes[b.mesh];
      // (a scatter of pebbles and small stones: one coarse shape would be a blob over the gaps)
      if (mesh.file.find("pebble") != std::string::npos || mesh.file.find("scatter") != std::string::npos) {
        continue;
      }
      // (coarser than a placed one's: many stand together, all in the game's small collide cache)
      const auto& s = collide_shape(lib, b.mesh, kStoneTris);
      if (!s.solid) {
        continue;
      }
      // (the shape is around the model's foot, the copies place the model as it is)
      const Vec3 foot((mesh.lo.x() + mesh.hi.x()) * 0.5f, mesh.foot_y, (mesh.lo.z() + mesh.hi.z()) * 0.5f);
      for (const auto& inst : b.instances) {
        const auto& c = inst.col;
        float scale = 0.f;
        for (int k = 0; k < 3; k++) {
          scale = std::max(scale, std::sqrt(c[k][0] * c[k][0] + c[k][1] * c[k][1] + c[k][2] * c[k][2]));
        }
        if (s.size * scale < kCollideMinSize * kMeter) {
          continue;
        }
        CollideWorld::Obj obj;
        obj.first = (u32)(w.tris.size() / 9);
        for (int k = 0; k < 3; k++) {
          obj.lo[k] = 1e30f;
          obj.hi[k] = -1e30f;
        }
        for (size_t t = 0; t + 2 < s.tris.size(); t += 3) {
          float v[3][3];
          for (int j = 0; j < 3; j++) {
            const Vec3 l = s.tris[t + j] + foot;
            for (int r = 0; r < 3; r++) {
              v[j][r] = c[3][r] + c[0][r] * l.x() + c[1][r] * l.y() + c[2][r] * l.z();
            }
          }
          float lo[3], hi[3];
          for (int r = 0; r < 3; r++) {
            lo[r] = std::min({v[0][r], v[1][r], v[2][r]});
            hi[r] = std::max({v[0][r], v[1][r], v[2][r]});
            obj.lo[r] = std::min(obj.lo[r], lo[r]);
            obj.hi[r] = std::max(obj.hi[r], hi[r]);
          }
          for (int j = 0; j < 3; j++) {
            w.tris.insert(w.tris.end(), v[j], v[j] + 3);
          }
          w.boxes.insert(w.boxes.end(), {lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]});
        }
        obj.count = (u32)(w.tris.size() / 9) - obj.first;
        if (obj.count) {
          w.objs.push_back(obj);
          stones++;
        }
      }
    }
  }
  if (stones) {
    lg::info("[EnhancedScenery] {} stones solid", stones);
  }
}

// does a line (from p, by d) come within r of a box?
bool line_near_box(const float* p, const float* d, float r, const float* lo, const float* hi) {
  float t0 = 0.f, t1 = 1.f;
  for (int k = 0; k < 3; k++) {
    const float a = lo[k] - r, b = hi[k] + r;
    if (std::abs(d[k]) < 1e-6f) {
      if (p[k] < a || p[k] > b) {
        return false;
      }
      continue;
    }
    float u0 = (a - p[k]) / d[k], u1 = (b - p[k]) / d[k];
    if (u0 > u1) {
      std::swap(u0, u1);
    }
    t0 = std::max(t0, u0);
    t1 = std::min(t1, u1);
    if (t0 > t1) {
      return false;
    }
  }
  return true;
}
}  // namespace

int enhanced_collide_tris(const float* box, const float* seg, float* out, int stride, int max_tris) {
  // (the level's own ground first, with room left for the objects on it)
  const int ground = enhanced_terrain_collide(box, seg, out, stride, max_tris * 3 / 4);
  out += (size_t)ground * stride;
  const int max = max_tris - ground;
  auto& w = g_cworld;
  {
    // (built again when the list changed, or a little later while models still load; the library
    // busy: the old one this time)
    // (the placed list's changes and the scenery trees coming and going)
    const u64 trees = trees_version() << 40;
    u64 version;
    {
      std::lock_guard<std::mutex> plock(g_placed_mutex);
      version = g_placed_version + trees;
    }
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> clock(g_cworld_mutex);
    if (version != w.version || (w.pending && now - w.tried > std::chrono::milliseconds(250))) {
      auto& lib = library();
      std::unique_lock<std::mutex> lock(lib.mutex, std::try_to_lock);
      if (lock.owns_lock()) {
        std::lock_guard<std::mutex> plock(g_placed_mutex);
        w.version = g_placed_version + trees;
        w.tried = now;
        build_collide_world(lib, w);
      }
    }
  }
  std::lock_guard<std::mutex> clock(g_cworld_mutex);
  const float* lo = box;
  const float* hi = box + 4;
  int n = 0;
  for (const auto& o : w.objs) {
    if (o.hi[0] < lo[0] || o.lo[0] > hi[0] || o.hi[1] < lo[1] || o.lo[1] > hi[1] || o.hi[2] < lo[2] ||
        o.lo[2] > hi[2]) {
      continue;
    }
    if (seg && !line_near_box(seg, seg + 4, seg[3], o.lo, o.hi)) {
      continue;
    }
    float off[3], yaw;
    if (o.moving.motion && placed_motion(o.moving, play_time(), off, &yaw)) {
      // (moving: each triangle where it is now)
      for (u32 t = o.first; t < o.first + o.count && n < max; t++) {
        float v[3][3], b[6] = {1e30f, 1e30f, 1e30f, -1e30f, -1e30f, -1e30f};
        for (int j = 0; j < 3; j++) {
          moved_point(o.moving.pos, off, yaw, &w.tris[t * 9 + j * 3], v[j]);
          for (int r = 0; r < 3; r++) {
            b[r] = std::min(b[r], v[j][r]);
            b[r + 3] = std::max(b[r + 3], v[j][r]);
          }
        }
        if (b[3] < lo[0] || b[0] > hi[0] || b[4] < lo[1] || b[1] > hi[1] || b[5] < lo[2] || b[2] > hi[2] ||
            (seg && !line_near_box(seg, seg + 4, seg[3], b, b + 3))) {
          continue;
        }
        float* dst = out + (size_t)n * stride;
        for (int j = 0; j < 3; j++) {
          dst[j * 4] = v[j][0];
          dst[j * 4 + 1] = v[j][1];
          dst[j * 4 + 2] = v[j][2];
          dst[j * 4 + 3] = 1.f;
        }
        n++;
      }
      continue;
    }
    for (u32 t = o.first; t < o.first + o.count; t++) {
      const float* b = &w.boxes[t * 6];
      if (b[3] < lo[0] || b[0] > hi[0] || b[4] < lo[1] || b[1] > hi[1] || b[5] < lo[2] || b[2] > hi[2]) {
        continue;
      }
      if (seg && !line_near_box(seg, seg + 4, seg[3], b, b + 3)) {
        continue;
      }
      if (n >= max) {
        return ground + n;
      }
      float* dst = out + (size_t)n * stride;
      for (int j = 0; j < 3; j++) {
        dst[j * 4] = w.tris[t * 9 + j * 3];
        dst[j * 4 + 1] = w.tris[t * 9 + j * 3 + 1];
        dst[j * 4 + 2] = w.tris[t * 9 + j * 3 + 2];
        dst[j * 4 + 3] = 1.f;
      }
      n++;
    }
  }
  return ground + n;
}

void enhanced_put_jak(const float* pos) {
  std::lock_guard<std::mutex> plock(g_placed_mutex);
  g_play.have_put = true;
  std::copy(pos, pos + 3, g_play.put);
}

int enhanced_gameplay(float* io) {
  float* carry = io + 4;
  float* put = io + 8;
  carry[0] = carry[1] = carry[2] = 0.f;
  if (g_enhanced_menu.editing()) {
    return 0;
  }
  const double now = play_time();
  const float jak[3] = {io[0], io[1], io[2]};
  const int state = (int)io[3];
  const bool ground = state & 1, dead = state & 2;
  int event = 0;
  {
    // (the platform under him: how far its point under his feet went since the last frame)
    std::lock_guard<std::mutex> clock(g_cworld_mutex);
    if (ground && g_play.last_t > 0) {
      for (const auto& o : g_cworld.objs) {
        if (!o.moving.motion || jak[0] < o.lo[0] || jak[0] > o.hi[0] || jak[2] < o.lo[2] || jak[2] > o.hi[2] ||
            jak[1] < o.lo[1] - 0.5f * kMeter || jak[1] > o.hi[1] + 0.5f * kMeter) {
          continue;
        }
        float off0[3], yaw0, off1[3], yaw1;
        placed_motion(o.moving, g_play.last_t, off0, &yaw0);
        placed_motion(o.moving, now, off1, &yaw1);
        // (where his foot is on it at rest: back from where it was)
        const float* c = o.moving.pos;
        const float x = jak[0] - c[0] - off0[0], z = jak[2] - c[2] - off0[2];
        const float rest[3] = {c[0] + std::cos(-yaw0) * x + std::sin(-yaw0) * z, jak[1] - off0[1],
                               c[2] - std::sin(-yaw0) * x + std::cos(-yaw0) * z};
        // (it must be on it now: over its triangles, near their top)
        float lo_y = 1e30f, hi_y = -1e30f;
        bool over = false;
        for (u32 t = o.first; t < o.first + o.count && !over; t++) {
          const float* b = &g_cworld.boxes[t * 6];
          over = rest[0] >= b[0] - 0.2f * kMeter && rest[0] <= b[3] + 0.2f * kMeter && rest[2] >= b[2] - 0.2f * kMeter &&
                 rest[2] <= b[5] + 0.2f * kMeter && rest[1] >= b[1] - 0.3f * kMeter && rest[1] <= b[4] + 0.5f * kMeter;
          lo_y = std::min(lo_y, b[1]);
          hi_y = std::max(hi_y, b[4]);
        }
        if (!over) {
          continue;
        }
        float now_p[3];
        moved_point(c, off1, yaw1, rest, now_p);
        for (int k = 0; k < 3; k++) {
          carry[k] = now_p[k] - jak[k];
        }
        break;
      }
    }
  }
  std::lock_guard<std::mutex> plock(g_placed_mutex);
  auto& ps = g_play;
  if (ps.version != g_placed_version) {
    ps.version = g_placed_version;
    ps.hidden_until.clear();
    ps.cool_until.clear();
  }
  ps.last_t = now;
  if (ps.have_put) {
    ps.have_put = false;
    std::copy(ps.put, ps.put + 3, put);
    return 6;
  }
  // (back from dying: at the last checkpoint)
  if (ps.was_dead && !dead && ps.have_checkpoint) {
    std::copy(ps.checkpoint, ps.checkpoint + 3, put);
    event = 6;
  }
  ps.was_dead = dead;
  if (dead || event) {
    return event;
  }
  const auto& list = g_placed.list;
  for (size_t i = 0; i < list.size(); i++) {
    const auto& o = list[i];
    if (!o.action) {
      continue;
    }
    float off[3], yaw;
    placed_motion(o, now, off, &yaw);
    const float at[3] = {o.pos[0] + off[0], o.pos[1] + off[1] + 0.5f * kMeter, o.pos[2] + off[2]};
    const float dx = jak[0] - at[0], dy = jak[1] + 0.5f * kMeter - at[1], dz = jak[2] - at[2];
    const float reach = (o.action == kActionTeleport || o.action == kActionVent ? 1.6f : 1.2f) * kMeter *
                        std::max({o.scale[0], o.scale[2], 1.f});
    if (dx * dx + dz * dz > reach * reach || std::abs(dy) > 2.f * kMeter) {
      continue;
    }
    auto cool = ps.cool_until.find(i);
    if (cool != ps.cool_until.end() && cool->second > now) {
      continue;
    }
    auto hid = ps.hidden_until.find(i);
    if (hid != ps.hidden_until.end() && hid->second > now) {
      continue;
    }
    switch (o.action) {
      case kActionHealth:
      case kActionDarkEco:
      case kActionLightEco:
      case kActionAmmo:
        // (taken: back in half a minute)
        ps.hidden_until[i] = now + 30.0;
        return o.action;
      case kActionVent:
        ps.cool_until[i] = now + 0.5;
        return kActionDarkEco;
      case kActionCheckpoint:
        if (!ps.have_checkpoint || ps.checkpoint[0] != at[0] || ps.checkpoint[2] != at[2]) {
          lg::info("[enhanced] checkpoint");
        }
        ps.have_checkpoint = true;
        std::copy(at, at + 3, ps.checkpoint);
        ps.cool_until[i] = now + 1.0;
        break;
      case kActionTeleport:
        for (size_t j = 0; j < list.size(); j++) {
          if (j != i && list[j].action == kActionTeleport && list[j].link == o.link) {
            float off2[3], yaw2;
            placed_motion(list[j], now, off2, &yaw2);
            put[0] = list[j].pos[0] + off2[0];
            put[1] = list[j].pos[1] + off2[1] + 0.5f * kMeter;
            put[2] = list[j].pos[2] + off2[2];
            // (not straight back: both rest a while)
            ps.cool_until[i] = ps.cool_until[j] = now + 2.5;
            return 6;
          }
        }
        break;
      default:
        break;
    }
  }
  return 0;
}

void enhanced_draw_placed(const tfrag3::ShrubTree& tree,
                          const TfragRenderSettings& settings,
                          SharedRenderState* render_state,
                          ScopedProfilerNode& prof) {
  auto& p = g_placed;
  if (p.drawn_frame == render_state->frame_idx || tree.unpacked.vertices.empty() ||
      tree.static_draws.empty()) {
    return;
  }
  const auto& cam = settings.camera.trans;
  // (only a tree near the camera lights them: its time of day colors are the area's)
  auto tb = p.tree_bounds.find(&tree);
  if (tb == p.tree_bounds.end()) {
    std::array<float, 4> b = {1e30f, 1e30f, -1e30f, -1e30f};
    for (const auto& v : tree.unpacked.vertices) {
      b[0] = std::min(b[0], v.x);
      b[1] = std::min(b[1], v.z);
      b[2] = std::max(b[2], v.x);
      b[3] = std::max(b[3], v.z);
    }
    tb = p.tree_bounds.emplace(&tree, b).first;
  }
  const auto& b = tb->second;
  const float reach = 150.f * kMeter;
  if (!g_enhanced_menu.blank_world && (cam.x() < b[0] - reach || cam.x() > b[2] + reach ||
                                       cam.z() < b[1] - reach || cam.z() > b[3] + reach)) {
    return;
  }
  auto& lib = library();
  std::unique_lock<std::mutex> lock(lib.mutex, std::try_to_lock);
  if (!lock.owns_lock()) {
    return;
  }
  std::lock_guard<std::mutex> plock(g_placed_mutex);
  // they come in (first drawn, or back near a tree after half a second without) dithered over
  // placed.fade_in seconds, not whole (0: off); the level fade's gap (bg.fade_gap frames)
  static const EnhancedTune k_fade_in("placed.fade_in", 0.4f);
  static const EnhancedTune k_fade_gap("bg.fade_gap", 30.f);
  if (p.drawn_frame == 0 ||
      render_state->frame_idx > p.drawn_frame + (u64)std::max((float)k_fade_gap, 2.f)) {
    p.fade_from = render_state->frame_idx;
    if (k_fade_in > 0.f) {
      lg::info("[enhanced] placed objects fade in ({} frames away)",
               p.drawn_frame == 0 ? 0 : render_state->frame_idx - p.drawn_frame);
    }
  }
  const float fade_in =
      k_fade_in > 0.f
          ? std::clamp(float(render_state->frame_idx - p.fade_from) / (k_fade_in * 60.f), 0.f, 1.f)
          : 1.f;
  p.drawn_frame = render_state->frame_idx;
  if (p.list.empty()) {
    return;
  }
  p.lit.resize(p.list.size());

  // each object's copy, grouped by mesh, version and look. As the scenery's: each version reaches
  // one detailed distance further, a copy near the end of its reach swaps to the next (both drawn),
  // and far out fewer impostors. Bigger objects count as nearer: they still fill the screen
  const float step = (g_enhanced_scenery_dist > 0.f ? g_enhanced_scenery_dist : 60.f) *
                     g_enhanced_scenery_scale * kMeter;
  const float swap = step * 0.2f;
  const float thin_from = std::max(kPlacedReach * kMeter * 0.5f, (kFarLods + 1.5f) * step);
  // (the last placed.fade_edge of the reach: the copies left fade out, dithered, instead of
  // popping at the end of it; 0: cut there)
  static const EnhancedTune k_fade_edge("placed.fade_edge", 0.1f);
  const float edge_band = std::max((float)k_fade_edge, 0.f) * kPlacedReach * kMeter;
  for (auto& g : p.groups) {
    g.copies.clear();
  }
  bool any = false;
  const auto& verts = tree.unpacked.vertices;
  for (size_t i = 0; i < p.list.size(); i++) {
    const auto& o = p.list[i];
    int m = placed_mesh(lib, o.model);
    if (m < 0) {
      continue;
    }
    const auto& mesh = lib.meshes[m];
    Vec3 pos(o.pos[0], o.pos[1], o.pos[2]);
    float cols[3][3];
    enhanced_placed_axes(o, cols);
    // (gameplay: moved, turned; taken, not drawn until it's back)
    if (o.action && !g_enhanced_menu.editing()) {
      auto h = g_play.hidden_until.find(i);
      if (h != g_play.hidden_until.end() && h->second > play_time()) {
        continue;
      }
    }
    {
      float off[3], yaw;
      if (placed_motion(o, play_time(), off, &yaw)) {
        pos = pos + Vec3(off[0], off[1], off[2]);
        const float c = std::cos(yaw), s = std::sin(yaw);
        for (auto& col : cols) {
          const float x = col[0], z = col[2];
          col[0] = c * x + s * z;
          col[2] = -s * x + c * z;
        }
      }
    }
    Affine full = {{Vec3(cols[0][0], cols[0][1], cols[0][2]), Vec3(cols[1][0], cols[1][1], cols[1][2]),
                    Vec3(cols[2][0], cols[2][1], cols[2][2])},
                   Vec3(0, 0, 0)};
    const float s = std::max({std::abs(o.scale[0]), std::abs(o.scale[1]), std::abs(o.scale[2]), 0.01f});
    Vec3 center = pos + full.turn(Vec3((mesh.lo.x() + mesh.hi.x()) * 0.5f, (mesh.hi.y() + mesh.foot_y) * 0.5f,
                                       (mesh.lo.z() + mesh.hi.z()) * 0.5f) -
                                  Vec3((mesh.lo.x() + mesh.hi.x()) * 0.5f, mesh.foot_y,
                                       (mesh.lo.z() + mesh.hi.z()) * 0.5f));
    float radius = s * (mesh.hi - mesh.lo).length() * 0.5f;
    float dx = center.x() - cam.x(), dy = center.y() - cam.y(), dz = center.z() - cam.z();
    float far_end = kPlacedReach * kMeter + radius;
    float d2 = dx * dx + dy * dy + dz * dz;
    if (d2 > far_end * far_end ||
        !sphere_in_view_ref(math::Vector4f(center.x(), center.y(), center.z(), radius),
                            settings.camera.planes)) {
      continue;
    }
    auto& lt = p.lit[i];
    if (lt.tree != &tree || lt.pos[0] != o.pos[0] || lt.pos[1] != o.pos[1] || lt.pos[2] != o.pos[2]) {
      lt.tree = &tree;
      std::copy(o.pos, o.pos + 3, lt.pos);
      float best = 1e30f;
      for (size_t v = 0; v < verts.size(); v += 3) {
        float ex = verts[v].x - pos.x(), ez = verts[v].z - pos.z();
        float d = ex * ex + ez * ez;
        if (d < best) {
          best = d;
          lt.tod = verts[v].color_index;
          // (its brightness only: the bush's hue isn't the ground's)
          lt.base = (0.3f * verts[v].rgba_base[0] + 0.59f * verts[v].rgba_base[1] +
                     0.11f * verts[v].rgba_base[2]) /
                    255.f;
        }
      }
    }
    full.t = pos - full.turn(Vec3((mesh.lo.x() + mesh.hi.x()) * 0.5f, mesh.foot_y,
                                  (mesh.lo.z() + mesh.hi.z()) * 0.5f));
    GpuInstance inst;
    for (int c = 0; c < 3; c++) {
      inst.col[c][0] = full.c[c].x();
      inst.col[c][1] = full.c[c].y();
      inst.col[c][2] = full.c[c].z();
      inst.col[c][3] = 0;
    }
    inst.col[0][3] = lt.tod;
    inst.col[3][0] = full.t.x();
    inst.col[3][1] = full.t.y();
    inst.col[3][2] = full.t.z();
    inst.col[3][3] = 1;
    // (the look rounded, so near alike objects share a draw)
    float rgb[3];
    for (int c = 0; c < 3; c++) {
      rgb[c] = std::round(lt.base * o.tint[c] * 32.f) / 32.f;
    }
    auto add = [&](int version, const GpuInstance& copy) {
      PlacedSet::Group* group = nullptr;
      for (auto& g : p.groups) {
        if (g.mesh == m && g.version == version && g.rgb[0] == rgb[0] && g.rgb[1] == rgb[1] &&
            g.rgb[2] == rgb[2]) {
          group = &g;
          break;
        }
      }
      if (!group) {
        group = &p.groups.emplace_back();
        group->mesh = m;
        group->version = version;
        std::copy(rgb, rgb + 3, group->rgb);
      }
      group->copies.push_back(copy);
      any = true;
    };
    // (the impostor's pictures see it from above only: turned over or mirrored, it stays a model)
    const bool upright = full.c[1].y() > 0.7f * full.c[1].length() && o.scale[0] > 0.f &&
                         o.scale[1] > 0.f && o.scale[2] > 0.f;
    const int last = last_version(lib, m, upright);
    const float edge =
        edge_band > 0.f ? std::clamp((far_end - std::sqrt(d2)) / edge_band, 0.f, 1.f) : 1.f;
    const float d = std::sqrt(d2) * std::min(kPlacedSize * kMeter / std::max(radius, 1.f), 1.f);
    const int k = std::min((int)(d / step), last);
    const float into = d - (k + 1) * step + swap;  // how far into the swap to the next version
    if (k < last && into > 0.f) {
      inst.col[1][3] = std::min(into / swap, 1.f);
      inst.col[2][3] = -1.f;
      add(k, inst);
      inst.col[2][3] = 1.f;
      add(k + 1, inst);
    } else if (k == kImp && d > thin_from && !o.action) {
      const float keep = 1.f - (1.f - kThinKeep) * std::min((d - thin_from) / (kPlacedReach * kMeter - thin_from), 1.f);
      const float shown = edge * std::clamp(
          (keep - hash01((u32)(s64)o.pos[0], (u32)(s64)o.pos[2], 7)) / 0.1f, 0.f, 1.f);
      if (shown > 0.f) {
        if (shown < 1.f) {
          inst.col[1][3] = 1.f - shown;
          inst.col[2][3] = -1.f;
        }
        add(k, inst);
      }
    } else if (edge > 0.f) {
      if (edge < 1.f) {
        inst.col[1][3] = 1.f - edge;  // (the share of its pixels left out: shrub.frag's enh_xfade)
        inst.col[2][3] = -1.f;
      }
      add(k, inst);
    }
  }
  // (the looks no longer used)
  p.groups.erase(std::remove_if(p.groups.begin(), p.groups.end(),
                                [](const PlacedSet::Group& g) { return g.copies.empty(); }),
                 p.groups.end());
  if (!any || !render_state->shaders[ShaderId::SHRUB_INST].okay() ||
      !render_state->shaders[ShaderId::SHRUB_IMP].okay()) {
    return;
  }

  // the draw settings: a cutout one for blades and leaves, a solid one for stones
  DrawMode cut = tree.static_draws[0].mode, solid = tree.static_draws[0].mode;
  bool have_cut = false, have_solid = false;
  for (const auto& d : tree.static_draws) {
    if (d.mode.get_at_enable() && !have_cut) {
      cut = d.mode;
      have_cut = true;
    } else if (!d.mode.get_at_enable() && !have_solid) {
      solid = d.mode;
      have_solid = true;
    }
  }
  if (!have_solid) {
    solid.disable_at();
  }
  using clock = std::chrono::steady_clock;
  static const auto start = clock::now();
  const float now = std::chrono::duration<float>(clock::now() - start).count();
  auto& sh = render_state->shaders[ShaderId::SHRUB_INST];
  first_tfrag_draw_setup(settings.camera, render_state, ShaderId::SHRUB_INST);
  glUniform2f(glGetUniformLocation(sh.id(), "enh_lod"), 0.f, 0.f);
  // (their own fade, not the tree's level's: a level loading nearby doesn't dither them away)
  glUniform1f(glGetUniformLocation(sh.id(), "enh_fade_in"), fade_in);
  glUniform1f(glGetUniformLocation(sh.id(), "enh_wet"), g_enhanced_wind.wet);
  glUniform1i(glGetUniformLocation(sh.id(), "tex_T10"), 10);
  glUniform1f(glGetUniformLocation(sh.id(), "enh_time"), now);
  const auto& pl = g_enhanced_player;
  glUniform4f(glGetUniformLocation(sh.id(), "enh_player"), pl.pos[0], pl.pos[1], pl.pos[2],
              pl.valid && g_enhanced_wind.push ? g_enhanced_wind.push_radius * kMeter : 0.f);
  const auto ps = enhanced_pushers_now();
  int pushers = g_enhanced_wind.push ? ps.count : 0;
  glUniform1i(glGetUniformLocation(sh.id(), "enh_pusher_count"), pushers);
  if (pushers > 0) {
    glUniform4fv(glGetUniformLocation(sh.id(), "enh_pushers"), pushers, &ps.pos[0][0]);
  }
  update_crush(lib);
  const auto& cr = lib.crush;
  const float cell = Crush::kCell * kMeter;
  glUniform4f(glGetUniformLocation(sh.id(), "enh_crush"), cr.ox * cell, cr.oz * cell,
              Crush::kCells * cell, cr.on && cr.tex ? 1.f : 0.f);
  glUniform1i(glGetUniformLocation(sh.id(), "tex_T2"), 2);
  glActiveTexture(GL_TEXTURE2);
  glBindTexture(GL_TEXTURE_2D, cr.tex);
  glActiveTexture(GL_TEXTURE0);
  glDisable(GL_PRIMITIVE_RESTART);
  for (auto& g : p.groups) {
    if (g.version == kImp) {
      continue;
    }
    auto& mesh = lib.meshes[g.mesh];
    // the version to draw (the last one stands in for any missing)
    int drawn = g.mesh;
    for (int k = 0; k < g.version && lib.meshes[drawn].far_lod >= 0; k++) {
      drawn = lib.meshes[drawn].far_lod;
    }
    auto& version = lib.meshes[drawn];
    if (!version.vao) {
      make_gl(version, lib);
    }
    glUniform3f(glGetUniformLocation(sh.id(), "enh_base_rgb"), g.rgb[0], g.rgb[1], g.rgb[2]);
    glUniform3f(glGetUniformLocation(sh.id(), "enh_model_avg"), mesh.avg.x(), mesh.avg.y(),
                mesh.avg.z());
    glUniform2f(glGetUniformLocation(sh.id(), "enh_tip"), mesh.lo.y(),
                std::max(mesh.hi.y() - mesh.lo.y(), 1.f));
    // (a model with its own wind weights, a tree or a bush: swayed by them, not lit as rock)
    const bool sways = mesh.cutout || mesh.has_wind;
    glUniform1f(glGetUniformLocation(sh.id(), "enh_foliage"), mesh.cutout ? 1.f : 0.f);
    glUniform1f(glGetUniformLocation(sh.id(), "enh_stone"), sways ? 0.f : 1.f);
    glUniform1f(glGetUniformLocation(sh.id(), "enh_wind"),
                sways && g_enhanced_wind.enabled ? g_enhanced_wind.now() : 0.f);
    setup_tfrag_shader(render_state, mesh.cutout ? cut : solid, ShaderId::SHRUB_INST);
    glBindVertexArray(version.vao);
    glBindBuffer(GL_ARRAY_BUFFER, lib.instance_vbo);
    glBufferData(GL_ARRAY_BUFFER, g.copies.size() * sizeof(GpuInstance), g.copies.data(),
                 GL_STREAM_DRAW);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, version.tex);
    glDrawElementsInstanced(GL_TRIANGLES, version.indices.size(), GL_UNSIGNED_INT, nullptr,
                            g.copies.size());
    prof.add_draw_call();
    prof.add_tri(version.indices.size() / 3 * g.copies.size());
  }
  glEnable(GL_PRIMITIVE_RESTART);

  // the impostors: one quad a copy (always cut out, stones too: the pictures have holes)
  DrawMode imp_mode = cut;
  if (!have_cut) {
    imp_mode.enable_at();
    imp_mode.set_alpha_test(DrawMode::AlphaTest::GEQUAL);
    imp_mode.set_aref(38);
  }
  bool imp_setup = false;
  auto& ish = render_state->shaders[ShaderId::SHRUB_IMP];
  for (auto& g : p.groups) {
    if (g.version != kImp) {
      continue;
    }
    auto& mesh = lib.meshes[g.mesh];
    if (!mesh.imp_tex) {
      make_imp_gl(mesh, lib);
    }
    if (!imp_setup) {
      imp_setup = true;
      first_tfrag_draw_setup(settings.camera, render_state, ShaderId::SHRUB_IMP);
      glUniform2f(glGetUniformLocation(ish.id(), "enh_lod"), 0.f, 0.f);
      glUniform1f(glGetUniformLocation(ish.id(), "enh_fade_in"), fade_in);
      glUniform1f(glGetUniformLocation(ish.id(), "enh_wet"), g_enhanced_wind.wet);
      glUniform1i(glGetUniformLocation(ish.id(), "tex_T10"), 10);
      glUniform1f(glGetUniformLocation(ish.id(), "enh_time"), now);
      glUniform1i(glGetUniformLocation(ish.id(), "tex_T1"), 1);
    }
    glUniform3f(glGetUniformLocation(ish.id(), "enh_base_rgb"), g.rgb[0], g.rgb[1], g.rgb[2]);
    Vec3 center = (mesh.lo + mesh.hi) * 0.5f;
    glUniform4f(glGetUniformLocation(ish.id(), "enh_imp"), center.x(), center.y(), center.z(),
                (mesh.hi - mesh.lo).length() * 0.5f);
    glUniform1f(glGetUniformLocation(ish.id(), "enh_foliage"), mesh.cutout ? 1.f : 0.f);
    glUniform1f(glGetUniformLocation(ish.id(), "enh_stone"), mesh.cutout || mesh.has_wind ? 0.f : 1.f);
    glUniform2f(glGetUniformLocation(ish.id(), "enh_tip"), mesh.lo.y(),
                std::max(mesh.hi.y() - mesh.lo.y(), 1.f));
    glUniform1f(glGetUniformLocation(ish.id(), "enh_wind"),
                mesh.cutout && g_enhanced_wind.enabled ? g_enhanced_wind.now() : 0.f);
    glUniform1i(glGetUniformLocation(ish.id(), "enh_imp_normals"), mesh.imp_nrm_tex ? 1 : 0);
    glUniform1f(glGetUniformLocation(ish.id(), "enh_imp_grid"), (float)imp_grid(mesh));
    setup_tfrag_shader(render_state, imp_mode, ShaderId::SHRUB_IMP);

    glBindVertexArray(lib.imp_vao);
    glBindBuffer(GL_ARRAY_BUFFER, lib.instance_vbo);
    glBufferData(GL_ARRAY_BUFFER, g.copies.size() * sizeof(GpuInstance), g.copies.data(),
                 GL_STREAM_DRAW);
    if (mesh.imp_nrm_tex) {
      glActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, mesh.imp_nrm_tex);
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, mesh.imp_tex);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, g.copies.size());
    prof.add_draw_call();
    prof.add_tri(2 * g.copies.size());
  }
  glBindVertexArray(0);
}

namespace {
// the placed objects in the sun's shadow map: each one's far version (fewer faces) in world space,
// all in one buffer, made again when the list changes or a model finishes loading
struct PlacedShadow {
  u64 version = ~0ull;
  bool pending = false;
  GLuint vbo = 0, ibo = 0;
  int count = 0;
};
PlacedShadow g_pshadow;

void build_placed_shadow(Library& lib) {
  auto& sh = g_pshadow;
  sh.version = g_placed_version;
  sh.pending = false;
  std::vector<float> pos;
  std::vector<u32> idx;
  for (const auto& o : g_placed.list) {
    const int m = placed_mesh(lib, o.model);
    if (m < 0) {
      sh.pending |= g_placed.mesh_of.find(o.model) == g_placed.mesh_of.end();
      continue;
    }
    const auto& base = lib.meshes[m];
    const auto& mesh = base.far_lod >= 0 ? lib.meshes[base.far_lod] : base;
    float cols[3][3];
    enhanced_placed_axes(o, cols);
    const float fx = (base.lo.x() + base.hi.x()) * 0.5f, fy = base.foot_y,
                fz = (base.lo.z() + base.hi.z()) * 0.5f;
    const u32 first = (u32)(pos.size() / 3);
    for (const auto& v : mesh.verts) {
      const float x = v.x - fx, y = v.y - fy, z = v.z - fz;
      for (int r = 0; r < 3; r++) {
        pos.push_back(o.pos[r] + cols[0][r] * x + cols[1][r] * y + cols[2][r] * z);
      }
    }
    for (u32 i : mesh.indices) {
      idx.push_back(first + i);
    }
  }
  if (!sh.vbo) {
    glGenBuffers(1, &sh.vbo);
    glGenBuffers(1, &sh.ibo);
  }
  glBindBuffer(GL_ARRAY_BUFFER, sh.vbo);
  glBufferData(GL_ARRAY_BUFFER, pos.size() * sizeof(float), pos.data(), GL_STATIC_DRAW);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sh.ibo);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx.size() * sizeof(u32), idx.data(), GL_STATIC_DRAW);
  sh.count = (int)idx.size();
}
}  // namespace

bool enhanced_placed_shadow_draw() {
  auto& sh = g_pshadow;
  if (sh.version != g_placed_version || sh.pending) {
    auto& lib = library();
    std::unique_lock<std::mutex> lock(lib.mutex, std::try_to_lock);
    if (lock.owns_lock()) {
      std::lock_guard<std::mutex> plock(g_placed_mutex);
      build_placed_shadow(lib);
    }
  }
  if (!sh.count) {
    return false;
  }
  glBindBuffer(GL_ARRAY_BUFFER, sh.vbo);
  glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
  glDisableVertexAttribArray(1);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sh.ibo);
  glDrawElements(GL_TRIANGLES, sh.count, GL_UNSIGNED_INT, nullptr);
  return true;
}
