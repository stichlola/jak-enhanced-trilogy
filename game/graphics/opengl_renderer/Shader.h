#pragma once

#include <string>
#include <vector>

#include "common/common_types.h"
#include "common/versions/versions.h"

class Shader {
 public:
  static constexpr char shader_folder[] = "game/graphics/opengl_renderer/shaders/";
  // `folder`: its .vert/.frag from there instead of the game's shaders (test switch
  // JAK_ENHANCED_COMPOSITE_REF)
  Shader(const std::string& shader_name, GameVersion version, const std::string& folder = "");
  Shader() = default;
  void activate() const;
  bool okay() const { return m_is_okay; }
  const std::string& name() const { return m_name; }
  u64 id() const { return m_program; }
  // Enhanced TAA: NDC offset added to gl_Position (only for the 3D world's shaders)
  void set_jitter(float x, float y) const;
  // Enhanced dev loop: the fragment file the shader is built from (shrub_inst and shrub_grass
  // share shrub.frag)
  static std::string frag_file(const std::string& shader_name);
  // its `uniform ... tune_<name> = ...;` take "shaders.tune_<name>" from the tuning file
  // (EnhancedTune.h), sent again only when the file changed (activate)
  void apply_tuning() const;
  // the uniform values it holds now go to `fresh` (a reloaded copy); false (and a log line) when
  // one sits at another location there, which a renderer that looked it up once would miss
  bool hand_uniforms_to(const Shader& fresh, bool require_same_locations) const;
  // Enhanced: a slim variant built from another shader's files (enh_clouds from enh_composite)
  // takes the values its uniforms have in `src` now; the matching list is made once per program
  // pair. Leaves this program bound.
  void copy_uniforms_from(const Shader& src) const;
  // ...and what only a test turns on, left out of it (constants, 0): enh_composite_dry and _wet
  const std::vector<std::string>& test_only() const { return m_test_only; }
  static std::string vert_file(const std::string& shader_name);

 private:
  struct CopiedUniform {
    int src_loc = -1;
    int dst_loc = -1;
    unsigned type = 0;
  };
  mutable std::vector<CopiedUniform> m_copy;
  mutable u64 m_copy_src = 0, m_copy_dst = 0;
  std::vector<std::string> m_test_only;
  struct TuneUniform {
    int loc = -1;
    unsigned type = 0;
    int n = 1;  // components
    float def[4] = {0, 0, 0, 0};
    std::string key;
  };
  std::vector<TuneUniform> m_tune;
  mutable int m_tune_gen = -1;
  std::string m_name;
  u64 m_frag_shader = 0;
  u64 m_vert_shader = 0;
  u64 m_program = 0;
  bool m_is_okay = false;
  bool m_jitters = false;
  int m_jitter_loc = -1;
};

// note: update the constructor in Shader.cpp
enum class ShaderId {
  SOLID_COLOR = 0,
  DIRECT_BASIC = 1,
  DIRECT_BASIC_TEXTURED = 2,
  DEBUG_RED = 3,
  SKY = 4,
  SKY_BLEND = 5,
  TFRAG3 = 6,
  TFRAG3_NO_TEX = 7,
  SPRITE = 8,
  SPRITE3 = 9,
  DIRECT2 = 10,
  EYE = 11,
  GENERIC = 12,
  OCEAN_TEXTURE = 13,
  OCEAN_TEXTURE_MIPMAP = 14,
  OCEAN_COMMON = 15,
  SHADOW = 16,
  SHRUB = 17,
  COLLISION = 18,
  MERC2 = 19,
  SPRITE_DISTORT = 20,
  SPRITE_DISTORT_INSTANCED = 21,
  POST_PROCESSING = 22,
  DEPTH_CUE = 23,
  EMERC = 24,
  GLOW_PROBE = 25,
  GLOW_PROBE_READ = 26,
  GLOW_PROBE_READ_DEBUG = 27,
  GLOW_PROBE_DOWNSAMPLE = 28,
  GLOW_DRAW = 29,
  ETIE_BASE = 30,
  ETIE = 31,
  SHADOW2 = 32,
  DIRECT_BASIC_TEXTURED_MULTI_UNIT = 33,
  TEX_ANIM = 34,
  GLOW_DEPTH_COPY = 35,
  GLOW_PROBE_ON_GRID = 36,
  HFRAG = 37,
  HFRAG_MONTAGE = 38,
  PLAIN_TEXTURE = 39,
  TIE_WIND = 40,
  SIMPLE_TEXTURE = 41,
  SLOW_TIME = 42,
  OCEAN_ENVMAP = 43,
  OCEAN_ENVMAP_HAZE = 44,
  ENH_BLOOM_DOWN = 45,
  ENH_BLOOM_UP = 46,
  ENH_COMPOSITE = 47,
  ENH_SSAO = 48,
  ENH_SSAO_BLUR = 49,
  ENH_SHAFTS = 50,
  ENH_GI = 51,
  ENH_GI_BLUR = 52,
  ENH_TAA = 53,
  ENH_VOLUME = 54,
  ENH_SHADOW = 55,
  ENH_SHADOW_MERC = 56,
  SHRUB_INST = 57,  // Enhanced: detailed scenery (EnhancedScenery)
  SHRUB_IMP = 58,   // Enhanced: its far pictures (impostors)
  SHRUB_GRASS = 59, // Enhanced: dense grass fields (EnhancedGrass)
  ENH_TERRAIN = 60, // Enhanced: a private level's own ground (EnhancedTerrain)
  ENH_CLOUDS = 61,  // Enhanced: enh_composite with only its cloud march (ENH_CLOUD_ONLY)
  ENH_CLOUD_RAYS = 62,  // Enhanced: enh_composite with only the rays through the clouds (ENH_RAYS_ONLY)
  ENH_SUN_HALF = 63,  // Enhanced: enh_composite with only the world's sun shadow looks (ENH_SUN_HALF_ONLY)
  ENH_MOTION = 64,    // Enhanced: the characters' motion vectors for the TAA
  ENH_HIZ = 65,     // Enhanced: the depth pyramid (post.hiz)
  ENH_SKY_MAP = 66, // Enhanced: the open sky straight up, traced (post.sky_map)
  ENH_PROBES = 67,  // Enhanced: light probes around the camera, traced (post.probes)
  ENH_COMPOSITE_DRY = 68,  // Enhanced: enh_composite without the water's surface (ENH_NO_WATER)
  ENH_COMPOSITE_WET = 69,  // Enhanced: enh_composite with only the water's surface (ENH_WET_ONLY)
  ENH_LAMPS = 70,  // Enhanced: the lamps' light for the Performance preset (lights.lite)
  ENH_SHALLOWS = 71,  // Enhanced: the sea bed seen through the shallows (EnhancedSeabed)
  ENH_SNOW = 72,  // Enhanced: snow with a thickness (EnhancedSnow)
  MAX_SHADERS
};

class ShaderLibrary {
 public:
  ShaderLibrary(GameVersion version);
  Shader& operator[](ShaderId id) { return m_shaders[(int)id]; }
  Shader& at(ShaderId id) { return m_shaders[(int)id]; }
  void set_jitter(float x, float y);
  // Enhanced: test switch JAK_ENHANCED_SHADER_RELOAD=1 compiles the enh_* shaders again when
  // their files are saved (checked 4 times a second; a shader that fails keeps the old one);
  // JAK_ENHANCED_SHADER_RELOAD=all every shader (the game's own too: their uniform values are
  // carried over, and one whose uniforms moved keeps the old program, the log says "restart").
  // F5 (with the switch on) or the REPL's (pc-enhanced-getenv "JAK_ENHANCED_DO_RELOAD_SHADERS"
  // "" 0) rebuild them at once, switch or not. Called once a frame (EnhancedPost::begin_frame).
  void hot_reload();
  // Enhanced: every shader its post pass needs was built. False: EnhancedPost keeps itself off and
  // the game draws its own picture (a driver's limit no longer stops the game at start)
  bool enhanced_ok() const { return m_enhanced_ok; }

 private:
  void check_enhanced();
  bool m_enhanced_ok = true;
  Shader m_shaders[(int)ShaderId::MAX_SHADERS];
  GameVersion m_version;
};
