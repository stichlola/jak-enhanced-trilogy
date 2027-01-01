#pragma once

#include <algorithm>
#include <array>
#include <future>
#include <memory>
#include <unordered_map>
#include <vector>

#include "game/graphics/opengl_renderer/BucketRenderer.h"
#include "game/graphics/opengl_renderer/EnhancedGlowLights.h"
#include "game/graphics/opengl_renderer/EnhancedParticles.h"

struct EnhancedRtLevel;

// GL names held by statics inside functions. A game switch boots the next game in this process, in a
// graphics context of its own, where the old names mean nothing or something else: ~EnhancedPost
// zeroes them all, and each is made again at its next use. (static const bool kept = per_context(x);)
bool enhanced_per_context(GLuint& name);

/*!
 * The game's projection, saved by the background renderers each frame (make_new_cam_mat), so post
 * effects can rebuild view-space positions from the depth buffer:
 * ndc_z = depth_a + depth_b / view_z, ndc_x = fx * view_x / view_z, ndc_y = fy * view_y / view_z
 * (fy before the shaders' SCISSOR_ADJUST * HEIGHT_SCALE).
 */
struct EnhancedCamera {
  float depth_a = 0.f;
  float depth_b = 0.f;
  float fx = 1.f;
  float fy = 1.f;
  float rot[3][3] = {};  // world -> view: view[col] = sum over row of world[row] * rot[row][col]
  float trans[3] = {};   // camera position, world
  bool valid = false;
};
extern EnhancedCamera g_enhanced_camera;

// a light placed by hand (lights.json; the Enhanced menu, the in-game editor): world position and
// radius (game units), color, how bright, whether it flickers like a fire, whether it's lit at
// night only, whether it's drawn as a point of light (off: the light alone, where the scene has
// its lamp)
struct EnhancedLight {
  std::string note;
  float pos[3] = {};
  float radius = 8.f * 4096.f;
  float color[3] = {1.f, 0.7f, 0.4f};
  float intensity = 1.f;
  bool flicker = false;
  bool night = true;
  bool bulb = true;
};
// this game's lights placed by hand; set them (and save lights.json)
std::vector<EnhancedLight> enhanced_lights();
void enhanced_set_lights(const std::vector<EnhancedLight>& lights, bool save);
// a private level is on: its lights are its own, lights.json keeps the main world's
extern bool g_enhanced_lights_private;

// Enhanced: the game's framebuffer has a second color target for the level geometry's world
// normals (computed at load, see compute_vertex_normals). fbo = that framebuffer (0 = none).
struct EnhancedNormals {
  GLuint fbo = 0;
  GLuint tex = 0;  // the target itself, to read in a pass that draws elsewhere (0: multisampled)
  bool enabled = true;
  bool albedo = false;  // also the third target: the level's albedo (lights.albedo, M1)
};
extern EnhancedNormals g_enhanced_normals;

// While alive, the background renderers' draws into the game's framebuffer also write their
// normals (the draw mode decides per draw: opaque, depth-writing draws only).
class EnhancedNormalTarget {
 public:
  EnhancedNormalTarget();
  ~EnhancedNormalTarget();
  bool on() const { return m_on; }

 private:
  bool m_on = false;
  bool m_inner = false;  // made while another is on: that one turns the targets off
  static bool s_any_on;
};

// Enhanced character shading (merc2): rim light and highlights from the key light.
struct EnhancedMerc {
  bool enabled = true;
  float rim = 0.45f;
  float spec = 0.35f;
  float wet = 0.f;  // rain on the characters: darker, glossier (set by the post pass's weather)
};
extern EnhancedMerc g_enhanced_merc;

// Enhanced wind on grass and leaves (shrub.vert).
struct EnhancedWind {
  bool enabled = true;
  float strength = 1.0f;
  float gust = 1.0f;         // the weather's, each frame: a calm evening sways little, a storm a lot
  float now() const { return strength * gust; }
  bool push = true;          // grass bends away from Jak
  float push_radius = 1.3f;  // meters
  float wet = 0.f;           // how soaked grass and leaves look (the weather, each frame)
};
extern EnhancedWind g_enhanced_wind;

// Enhanced: the characters (merc) drawn this frame, kept for the sun shadow map. Merc2 copies its
// bones (camera space) and opaque draws here as it flushes; the shadow pass replays them.
struct EnhancedCasters {
  struct Draw {
    GLuint vertices = 0;
    GLuint indices = 0;
    u32 first_index = 0;
    u32 index_count = 0;
    u32 first_bone = 0;  // in bone vectors (vec4)
    GLuint tex = 0;      // 0: no alpha test
    bool strip = true;
  };
  bool capture = false;  // set at the start of a frame when the shadow map wants them
  // the shadow map drew them (this frame, or the last one for the game's buckets): the game's own
  // character shadows (Shadow2) and the screen-space sun shadows are left out, a second, wrong one
  bool cast = false;
  // ...but with a low sun the game's own short shadow stays too (the map's is a long band away from
  // the feet, and the character floats): tuning shadow.game_chars_below_deg
  bool keep_game = false;
  // ...never at night (tuning shadow.game_chars_night): the game's shadow there falls along a low
  // light far from the moon's and stretches into a soft silhouette 1.5-2x the character (Haven port
  // 22h: the "giant Daxter"), stacked on the moon map's own
  bool hide_game = false;
  u32 alignment = 1;   // bone vectors per uniform buffer offset alignment
  std::vector<float> bones;  // 4 floats per bone vector
  std::vector<Draw> draws;
  // each model drawn (its draws share its first_bone): found again next frame by name and place, its
  // bones then give the TAA where each of its pixels was (EnhancedPost::do_motion)
  struct Instance {
    u64 hash = 0;
    u32 first_bone = 0;  // in bone vectors, as Draw's
    u32 bone_count = 0;
    const char* name = "";  // the model's (the level keeps it while drawn; log only)
  };
  std::vector<Instance> instances;
  // copies of the vertex buffers the game modifies per model (blerc faces, mod vertices): Merc2
  // reuses its own ones within the frame, before the shadow pass replays the draws
  struct ModCopy {
    GLuint buffer = 0;
    GLint size = 0;
  };
  std::vector<ModCopy> mod_copies;
  size_t next_mod_copy = 0;
};
extern EnhancedCasters g_enhanced_casters;

/*!
 * Jak Enhanced Trilogy post-processing, run on the finished game frame before it goes to the window:
 * screen-space ambient occlusion from the depth buffer, a light depth of field on the far
 * distance, god rays toward the sun, a soft bloom (bright pass + dual-filter blur chain), color grading, vignette and a light
 * contrast-adaptive sharpen. Set JAK_ENHANCED=0 in the environment to start with it off (vanilla
 * look); the settings can be changed live in the "Renderer Debug" window.
 */
class EnhancedPost {
 public:
  struct Settings {
    bool enabled = true;
    bool ssao = true;
    float ssao_radius = 1.4f;      // meters
    float ssao_intensity = 1.4f;
    float ssao_max_distance = 250.f;  // meters, faded out beyond
    bool sun_shadows = true;          // screen-space shadows toward the sun, in the same pass
    bool shadow_map = true;           // real sun shadows: the levels drawn from the sun
    bool shadow_casters = true;       // characters and wind-blown trees in it too
    float shadow_strength = 0.35f;    // how much light a shadow takes off sunlit surfaces
    float shadow_range = 80.f;        // meters: half the side of the square around the camera
    float sun_shadow_strength = 0.45f;
    float sun_shadow_length = 3.0f;   // meters marched toward the sun
    bool ssao_debug = false;       // show the occlusion alone
    bool dof = true;
    float dof_start = 160.f;  // meters: sharp until here (the town across a harbour stays sharp)
    float dof_end = 700.f;   // meters: full blur from here
    float dof_radius = 1.6f;  // pixels at 1080p, scaled with the resolution
    bool shafts = true;  // god rays: the bright sky smeared toward the sun on screen
    float shafts_strength = 0.6f;
    float shafts_threshold = 0.4f;
    bool fxaa = true;
    bool taa = true;          // temporal anti-aliasing (FXAA is skipped while it runs)
    float taa_history = 0.93f;  // history weight when still (fast motion: taa_history_fast)
    float taa_history_fast = 0.75f;
    float haze_strength = 0.0009f;  // heat shimmer over the far ground (uv)
    bool volume = true;            // volumetric mist lit by the sun, with light shafts
    float mist_density = 0.006f;   // per meter, at the ground (the heavy fog's; times fog.heavy.volume)
    float mist_height = 4.0f;      // meters: density falls by e every this much higher
    float mist_distance = 120.f;   // meters marched
    float mist_ground = 1.5f;      // meters: where the ground is assumed below the camera
    float mist_noise = 0.7f;       // drifting patches
    float mist_sun = 1.5f;         // sunlight in the mist
    float mist_aniso = 0.5f;       // forward scattering (brighter looking toward the sun)
    float motion_blur = 0.3f;      // camera motion blur, as a fraction of the frame's motion
    bool water_reflections = true;
    float water_reflection_strength = 0.6f;
    float water_deep[3] = {0.035f, 0.17f, 0.2f};
    float water_shallow[3] = {0.16f, 0.42f, 0.4f};
    float water_unify = 1.0f;
    float water_swell = 1.0f;       // open-sea swell
    float water_refraction = 0.012f;  // shallow water bends what is under it
    float water_caustics = 0.8f;    // caustics on the shallow sea bed
    float water_glint = 1.0f;
    float relight = 1.0f;  // sun shading from depth normals
    bool lights = true;     // the glows (lamps, torches, shots) light their surroundings
    float light_shadow = 0.85f;  // dynamic lights' screen-space shadows (0 = none)
    float blast = 1.0f;     // explosions: flash and shockwave (0 = the game's alone)
    float wake = 1.0f;      // rings on the water where Jak swims or rides
    float prints = 1.0f;    // footprints and ruts in the sand
    float dark_nights = 1.0f;  // nights dark where no light reaches (0 = the game's own)
    bool cloud_shadows = true;  // the clouds shade the ground in drifting patches
    float lens_flare = 0.6f;    // the sun in the lens: ghosts and a halo (0 = off)
    // Jak's lantern: on foot in the desert at night a Wastelander's oil lantern Daxter holds up on
    // his shoulder (Damas's people cross the sands by night with them); off in vehicles
    bool desert_lamp = true;
    bool lantern_intro_done = false;  // the first desert night with the lantern has been shown
    float light_spill = 1.0f;   // at night what shines lights the surfaces around it
    float lit_smoke = 0.8f; // the dynamic lights brighten and tint the smoke and dust near them
    bool far_view = true;   // no occlusion culling from the game's precomputed visibility
    float relief = 1.0f;    // the textures' shading read as small bumps under the sun
    float materials = 1.0f; // metal and glossy surfaces (by texture name): reflections, highlights
    // reflections on water, metal and glass traced through the levels' geometry where the
    // screen-space ones miss (0 off, 1 on, 2 traced only, 3 the traced color alone on the water)
    int ray_traced = 0;  // off by default for now: still has artifacts
    // ambient occlusion traced through the levels' geometry (short rays from every pixel)
    // Off, opt-in. Cost (post.rt_ao_temporal, 1 ray a pixel a frame accumulated): +0.06 ms at
    // 640x360 in the open wascity-start courtyard, +0.5 ms in the Hip Hog (ceilings and benches
    // inside the 3 m rays); the old 6 rays +0.26 ms outside. No visible win in either place: the
    // screen-space AO already gives the same corners, and a roof is farther than 3 m. Occlusion by
    // what is far (sky visibility under roofs) belongs to probes (tech-rt-probe-gi), not per pixel.
    bool rt_ao = false;
    float rt_ao_length = 3.0f;     // meters
    float rt_ao_strength = 1.0f;
    float rt_ao_distance = 80.f;   // meters from the camera
    bool glow_lights = true;  // glowing surfaces (lava, eco, crystals, neon) light around them
    bool fire = true;       // fires: their light flickers, hot air wobbles over them, embers rise
    float fire_haze = 0.012f;    // how far the hot air bends what's behind it (flame sizes)
    float fire_embers = 1.0f;
    bool geometry_normals = true;  // the levels' own normals (else rebuilt from depth)
    bool normal_debug = false;     // show the normals the post pass uses
    float light_strength = 1.0f;
    float light_reach = 6.0f;  // light radius as a multiple of the glow's size
    float lamp_strength = 0.75f;  // the levels' lamps (light spheres)
    float lamp_reach = 1.0f;     // their radius as a multiple of the game's
    bool gi = true;         // one-bounce screen-space indirect light
    float gi_strength = 1.5f;
    float gi_radius = 3.0f;  // meters
    bool bloom = true;
    float bloom_threshold = 0.82f;  // luminance where the bright pass starts
    float bloom_knee = 0.12f;       // soft ramp above the threshold
    float bloom_strength = 0.22f;
    float bloom_radius = 1.0f;      // tent filter scale on the way up
    float saturation = 1.06f;
    float contrast = 0.10f;  // 0 = linear, 1 = full S-curve
    float warmth = 0.0f;     // shifts toward warm highlights / cool shadows
    float vignette = 0.18f;
    float eye_adapt = 1.f;         // the eye's adaptation to dark and bright (0 = off)
    float char_detail = 1.f;       // the characters' relief, materials and live eyes (0 = off)
    float parallax = 1.f;          // real relief on rock and walls near the camera (0 = off, 1 = as made)
    bool pbr = true;               // true PBR: the HD textures' normal and roughness maps, GGX (EnhancedPbr.h)
    bool sand_detail = true;       // the sand's tileable detail material: grains, small ripples (EnhancedDetail.h)
  bool wall_notile = true;       // walls that repeat break their repeats up, near the camera
    float fx_detail = 1.f;         // richer smoke, fire, explosions, shots and scorch marks (0 = off)
    float hit_chroma = 1.f;        // colors split on a hit and as Dark Jak (0 = off)
    float dawn_fog = 1.f;          // the morning's low fog (0 = off)
    // Enhanced's own fog (Jak 3, II; FogMode in EnhancedPostInternal.h): 0 with the weather (the light
    // one often, the heavy one a rare spell), 1 off, 2 always light, 3 always heavy
    int fog_mode = 0;
    float cloud_rays = 1.f;        // the low sun's rays through the gaps in the clouds (0 = off)
    float lens_drops = 0.5f;       // raindrops on the lens in a downpour (0 = off)
    float sharpen = 0.25f;
    bool area_grading = true;      // a color grade per area (Haven, desert, forest...), day and night
    bool soft_shadows = true;      // sun shadows sharp at the contact, softer further from the caster
    // the costliest passes (mist volume, indirect light, god rays, soft shadows) set aside while the
    // graphics card can't keep 60 fps, back when there is room again
    bool auto_quality = true;
    // variable rate shading in the composite: flat, plain parts of the picture shaded once per
    // 2x2 (or 4x4) pixels; off = every pixel shaded (post.vrs 0 turns it off too)
    // (off by default from 2026-12-07 to 12-22: coarse blocks on Haven's paving. The TAA rebuilds
    // the coarse tiles now, post.vrs_recon in EnhancedPostScene.cpp, and they are gone. Saved as
    // "vrs_taa", so the "vrs_on": false every older version wrote doesn't keep it off)
    bool vrs = true;
    float shadow_softness = 0.02f;  // penumbra per meter between caster and receiver
    bool clouds = true;            // a drifting cloud layer in the sky, lit by the sun
    float cloud_amount = 1.0f;
    int weather = 1;               // a preset id (kWeatherPresets in EnhancedPostInternal.h): 1
                                   // automatic (by area, comes and goes), 21 custom (weather_mix),
                                   // 22 windy; the menu shows them in kWeatherMenuOrder
    // the custom weather, mixed by hand: rain, thunderstorm, fog, ground mist, snow, dust, clouds,
    // the sun out after the rain, wet ground (< 0: as wet as it rains), wind (0..1.5)
    std::array<float, 10> weather_mix = {0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.3f, 0.f, -1.f, 0.15f};
    int photo_filter = 0;          // photo mode's filter (kPhotoFilters in EnhancedPost.cpp)
    float photo_vignette = 0.f;    // photo mode's extra vignette
    int season = 0;                // the changing weather's season: 0 by the calendar, 1-4 spring..winter
    float vivid = 0.f;             // vivid colors: saturated greens and blues, warm sun, deep sky
    // the player's brightness (menu "Brightness"; all neutral = the Enhanced look, pixel for pixel):
    // exposure by day, at dawn/dusk and by night, a toe lift of the darks, a moon fill by night
    float bright_day = 1.f;
    float bright_dusk = 1.f;
    float bright_night = 1.f;
    float shadow_lift = 0.f;       // 0..1: the darks raised, black kept black
    float night_vis = 0.f;         // 0..1: by night, a cool fill in the darks so silhouettes read
    float rain_strength = 1.0f;
    float dust_strength = 1.0f;
    bool cine_dof = true;          // depth of field in cutscenes, focused on what's in the middle
    float cine_aperture = 1.0f;
    float blast_sparks = 1.0f;     // explosions throw sparks and leave hot air (0 = off)
    float snow_cover = 0.6f;       // how white the snow can make the ground (0 = it never lies)
    int snow_depth = 2;            // how much can pile up: none, a little, medium, a lot, very much
    bool sandover_snow = false;    // the changing weather snows on Sandover now and then (Jak 1)
    bool snow_stays = false;       // it lies whatever the weather, all of it
    float motes = 1.0f;            // out in the wild: fireflies at night, seeds and pollen by day (0 = off)
    float ambience = 0.7f;         // the ambient sounds' volume: rain, dripping, wind, crickets (0 = off)
  };
  // the menu's brightness presets: day, dawn/dusk, night, shadow lift, night visibility (0 = neutral)
  struct BrightnessPreset {
    const char* name;
    float day, dusk, night, lift, night_vis;
  };
  static constexpr int kBrightnessPresets = 4;
  static constexpr BrightnessPreset kBrightness[kBrightnessPresets] = {
      {"Enhanced original", 1.f, 1.f, 1.f, 0.f, 0.f},
      {"Balanced", 1.05f, 1.12f, 1.3f, 0.2f, 0.25f},
      {"More visible", 1.12f, 1.25f, 1.7f, 0.4f, 0.5f},
      {"Readable nights", 1.f, 1.05f, 1.5f, 0.f, 0.6f},
  };
  static void apply_brightness(Settings& s, int preset) {
    const auto& p = kBrightness[preset < 0 ? 0 : preset >= kBrightnessPresets ? kBrightnessPresets - 1 : preset];
    s.bright_day = p.day;
    s.bright_dusk = p.dusk;
    s.bright_night = p.night;
    s.shadow_lift = p.lift;
    s.night_vis = p.night_vis;
  }

  EnhancedPost();
  ~EnhancedPost();
  EnhancedPost(const EnhancedPost&) = delete;
  EnhancedPost& operator=(const EnhancedPost&) = delete;

  /*!
   * Build the occlusion (from scene_fbo's depth) and bloom (from scene_tex) textures for a w x h
   * frame. Call before activate_composite().
   */
  void prepare(GLuint scene_tex,
               GLuint scene_fbo,
               int w,
               int h,
               GLuint screen_vao,
               SharedRenderState* render_state,
               ScopedProfilerNode& prof);

  /*!
   * Activate the composite shader and bind its textures, in place of the plain post_processing
   * shader. The caller sets color_mult / color_add and draws the screen quad.
   */
  Shader& activate_composite(SharedRenderState* render_state, int w, int h);

  bool active() const { return m_settings.enabled; }
  // one of its shaders didn't build on this driver (Shader.cpp): it stays off, whatever the menu says
  bool shaders_failed() const { return m_shaders_failed; }

  /*!
   * At the start of a frame: the sub-pixel jitter of the 3D world's shaders for this frame (a
   * Halton 2,3 sequence of 8), zero when the temporal anti-aliasing is off.
   */
  void begin_frame(ShaderLibrary& shaders, int w, int h);

  /*!
   * Run every effect on the 3D scene in render_fbo (w x h) and draw the result back into it.
   * Called between the 3D buckets and the HUD, so the HUD stays untouched.
   */
  /*!
   * Around the near ocean bucket: the scene's depth before it, and a copy of that which the ocean
   * draws its surface's depth into, for the reflections.
   */
  void begin_ocean(GLuint render_fbo, int w, int h, SharedRenderState* render_state);
  // right after the mid/far ocean (drawn over the sky, with depth): where the depth is still the
  // same at the end of the frame, the far sea shows
  void capture_far_ocean(GLuint render_fbo, int w, int h);
  void end_ocean(SharedRenderState* render_state, GLuint screen_vao = 0);
  // the light effects (Jak 3): the scene copied right before the sprite buckets (which = 0) and
  // right after them (1). Their difference is what the sprites, glows and generic shots added: the
  // composite keeps it out of the day's grade and adds it back after it, with a gain
  void capture_fx(GLuint render_fbo, int w, int h, int which);
  // around a warp bucket's draws when they're only level discs: a swimmer's ripple mesh kept out of
  // the water (begin_warp false: nothing to do, no end_warp)
  bool begin_warp(GLuint render_fbo, int w, int h);
  void end_warp(GLuint render_fbo, int w, int h);
  // the game's sky as drawn, before the levels (Jak 3: after the far ocean)
  void capture_sky(GLuint render_fbo, int w, int h);

  void apply_to_scene(GLuint render_fbo,
                      int w,
                      int h,
                      GLuint screen_vao,
                      SharedRenderState* render_state,
                      ScopedProfilerNode& prof);
  void draw_debug_window();
  // whether the background draws everything in view (not only what the game's coarse
  // precomputed visibility lists for the camera's spot)
  bool far_view() const { return m_settings.enabled && m_settings.far_view; }
  // the in-game menu (\ key): the main switches, time of day, quick travel
  void draw_menu();
  // photo mode's controls, a few seconds after it comes on
  void draw_photo_hint();
  // the trilogy's start menu (JAK_ENHANCED_START_MENU): the three games as cards, play or
  // continue
  void draw_start_menu();

 private:
  static constexpr int kLevels = 6;
  struct Level {
    GLuint fbo = 0;
    GLuint tex = 0;
    int w = 0;
    int h = 0;
  };

  void resize(int w, int h);
  void free_levels();
  void free_ssao();
  void do_ssao(GLuint src_fbo,
               int w,
               int h,
               GLuint screen_vao,
               SharedRenderState* render_state,
               ScopedProfilerNode& prof);

  Settings m_settings;
  // the menu's choices, kept in enhanced-settings.json in the game's settings folder
  int m_population = 2;  // 0..3, see enhanced-population-count in the game
  std::string m_saved_settings;
  std::string menu_settings_json() const;
  void apply_menu_settings(const std::string& text);
  void apply_preset(int preset);
  void save_menu_settings();
  std::array<Level, kLevels> m_levels;
  int m_w = 0;
  int m_h = 0;
  GLuint m_black_tex = 0;
  GLuint m_black_array = 0;  // the same for an array's sampler (4 layers)
  // the small plants' feet around the camera seen from above, for the lawns' shade at their foot
  // (EnhancedVegetation's feet, splatted on a worker): rg = shade, shade x floor height (m),
  // kFeetN x 0.5 m cells around m_feet_mid (game units)
  void update_feet_map();
  static constexpr int kFeetN = 256;
  static constexpr float kFeetCell = 0.5f;  // m
  GLuint m_feet_tex = 0;
  bool m_feet_valid = false;
  float m_feet_mid[2] = {0.f, 0.f};
  float m_feet_job_mid[2] = {0.f, 0.f};
  u64 m_feet_version = 0;
  int m_feet_tier = -1;
  std::future<std::vector<float>> m_feet_job;
  GLuint m_rock_tex = 0;  // rock_detail.png: a tiling rock picture over rock surfaces
  float m_rock_avg = 0.5f;
  // ground_detail.png, a tiling picture of rocky ground (stone, gravel), and the sand's
  // sand_fine/coarse/crust.png, as the layers of one array
  GLuint m_ground_array = 0;
  bool m_have_ground = false, m_have_sand = false;
  float m_ground_avg[4][3] = {{0.5f, 0.5f, 0.5f}};
  bool m_rock_loaded = false;
  int m_terrain_version = 0;  // g_enhanced_terrain.version read last
  // the start menu's portraits, the games set up, the one picked
  GLuint m_start_tex[3] = {0, 0, 0};
  GLuint m_start_text[4] = {0, 0, 0, 0};  // the lettering: the title, the three names
  float m_start_text_w[4] = {1, 1, 1, 1};
  float m_start_text_h[4] = {1, 1, 1, 1};
  // the dividers (start_menu_bars.py): the liana's strands, the dark and light eco sprite sheets
  GLuint m_start_bar[3] = {0, 0, 0};
  GLuint m_start_leaves = 0;  // the liana's leaves, popped open band by band as it grows
  int m_start_div_style[2] = {-1, -1};  // what each of the two gaps shows now (a game, or -1)
  float m_start_div_anim[2] = {0.f, 0.f};  // how far it has grown in (0..1)
  float m_start_strip[3] = {0.25f, 0.5f, 0.25f};  // each game's share of the width, eased
  bool m_start_ready[3] = {false, false, false};
  bool m_start_loaded = false;
  int m_start_pick = 0;
  double m_start_opened_at = 0.0;
  GLuint m_no_shadow_tex = 0;
  GLuint m_white_tex = 0;

  // full-res depth copy and occlusion (raw + blurred)
  GLuint m_depth_fbo = 0;
  GLuint m_depth_tex = 0;
  GLuint m_normal_fbo = 0;  // the level normals, resolved (no msaa)
  GLuint m_normal_tex = 0;
  bool m_normals_ready = false;
  GLuint m_albedo_fbo = 0;  // the level albedo, resolved (lights.albedo)
  GLuint m_albedo_tex = 0;
  bool m_albedo_ready = false;
  GLuint m_ao_fbo[2] = {0, 0};
  GLuint m_ao_tex[2] = {0, 0};
  // (ssao.temporal: the occlusion pass's own history, RG16F ping-pong, and an MRT target each that
  // writes m_ao_tex[0] and the history)
  GLuint m_ao_hist_fbo[2] = {0, 0};
  GLuint m_ao_hist_tex[2] = {0, 0};
  int m_ao_hist_cur = 0;
  bool m_ao_hist_valid = false;
  unsigned m_ao_frame = 0;
  // (gi.temporal: the same for the indirect light, RGBA16F)
  GLuint m_gi_hist_fbo[2] = {0, 0};
  GLuint m_gi_hist_tex[2] = {0, 0};
  int m_gi_hist_cur = 0;
  bool m_gi_hist_valid = false;
  unsigned m_gi_frame = 0;
  // the traced occlusion accumulated over frames (post.rt_ao_temporal): RG16F at the occlusion's
  // size, r the occlusion, g the view distance (m); written in turn, each fbo with m_ao_tex[0]
  GLuint m_rt_hist_fbo[2] = {0, 0};
  GLuint m_rt_hist_tex[2] = {0, 0};
  int m_rt_hist_cur = 0;
  bool m_rt_hist_valid = false;
  bool rt_ao_on() const;
  int m_ssao_w = 0;
  int m_ssao_h = 0;
  bool m_ssao_ready = false;
  std::array<float, 4> m_last_proj = {0, 0, 1, 1};
  // Hi-Z: the nearest view depth per tile, a mip chain over the depth copy (sky and sea = far),
  // for the water's screen-space reflection (post.hiz)
  void build_hiz(GLuint screen_vao, SharedRenderState* render_state, ScopedProfilerNode& prof);
  GLuint m_hiz_tex = 0;
  GLuint m_hiz_fbo = 0;
  int m_hiz_w = 0;
  int m_hiz_h = 0;
  int m_hiz_levels = 0;
  bool m_hiz_ready = false;
  bool m_hiz_surf = false;  // post.hiz_surf: puddles, metal, glass on the pyramid too
  // the sky map (post.sky_map, tech-rt-probe-gi M1): the open sky straight up, traced through the
  // levels' hierarchies. A grid around the camera, kSkyMapSize cells a side; each texel the heights
  // of the first four surfaces from the top (RGBA32F, game units, -1e30: none), so a point below a
  // roof is under cover, and the lowest one over it says how far slanted rain reaches under. Traced into the back texture a band of rows a frame, swapped in when it's complete.
  // First user: the rain (no wet ground, puddles or splashes under roofs and awnings)
  static constexpr int kSkyMapSize = 256;
  static constexpr float kSkyMapCell = 0.5f;  // meters
  bool sky_map_on() const;
  void build_sky_map(GLuint screen_vao, SharedRenderState* render_state, ScopedProfilerNode& prof);
  GLuint m_skymap_tex[2] = {0, 0};
  GLuint m_skymap_fbo[2] = {0, 0};
  int m_sky_front = 0;           // the texture the composite reads
  bool m_sky_valid = false;      // the front one is complete
  int m_sky_row = -1;            // the back one's next band (-1: not tracing)
  float m_sky_origin[2] = {0, 0};      // the front's corner (world x, z, game units)
  float m_sky_back_origin[2] = {0, 0};
  float m_sky_top = 0.f;         // where the back one's rays start (world y)
  std::vector<u64> m_sky_levels;  // the levels it was traced through
  // the light probes (post.probes, tech-rt-probe-gi M2): a grid around the camera, each probe the
  // levels' light coming back to it from all around (one bounce, rgb) and its open sky (a), traced
  // a few rays a frame and blended over the frames (RGBA16F, kProbeY slices side by side in x)
  static constexpr int kProbeX = 32, kProbeY = 8, kProbeZ = 32;
  static constexpr float kProbeCell = 2.f;  // meters
  bool probes_on() const;
  void build_probes(GLuint screen_vao, SharedRenderState* render_state, ScopedProfilerNode& prof);
  GLuint m_probe_tex[2] = {0, 0};
  GLuint m_probe_fbo[2] = {0, 0};
  int m_probe_front = 0;
  bool m_probe_valid = false;
  int m_probe_cell[3] = {0, 0, 0};  // the front grid's corner, in cells
  float m_probe_frame = 0.f;

  // the near ocean's surface depth, and the depth buffer from before it was drawn
  // 0: before the near ocean, 1: with it, 2: far ocean, 3: before the warp bucket (begin_warp)
  GLuint m_ocean_fbo[4] = {0, 0, 0, 0};
  GLuint m_ocean_array = 0;  // the depth of 0 and 1, its layers (one sampler in the composite)
  GLuint m_far_ocean_depth = 0;
  GLuint m_warp_depth = 0;  // (a renderbuffer)
  void ensure_ocean_buffers(int w, int h);
  void draw_shallows(SharedRenderState* render_state, GLuint screen_vao);
  bool m_far_ocean_ready = false;
  int m_ocean_w = 0;
  int m_ocean_h = 0;
  bool m_ocean_ready = false;

  // the scene before (0) and after (1) the sprite buckets (capture_fx), and the frame of each copy
  GLuint m_fx_fbo[2] = {0, 0};
  GLuint m_fx_tex[2] = {0, 0};  // (views of m_fx_array's layers)
  GLuint m_fx_array = 0;        // the composite reads both with one sampler
  int m_fx_w = 0;
  int m_fx_h = 0;
  u64 m_fx_frame[2] = {0, 0};
  u64 m_fx_count = 0;  // begin_frame calls: a copy from this frame has m_fx_count + 1
  bool m_fx_marked = false;  // the copy after the sprites has the blended dust's mark in its alpha
  void copy_fx(GLuint render_fbo, int w, int h, int which, bool mips);
  u64 m_fx_warp_frame = 0;  // begin_warp's copy (m_fx_tex[1] alone, no mips), as m_fx_frame
  bool m_shaders_failed = false;
  bool m_enabled_wanted = false;  // the player's choice, while the shaders keep it off
  // both copies are from this frame
  bool fx_ready() const {
    return m_fx_fbo[0] && m_fx_frame[0] == m_fx_count + 1 && m_fx_frame[1] == m_fx_count + 1;
  }
  // only the copy before the warp bucket is, for the water (never by day in Jak 3)
  bool fx_warp_ready() const { return m_fx_fbo[0] && m_fx_warp_frame == m_fx_count + 1; }
  // the game's sky (capture_sky), this frame's
  GLuint m_sky_fbo = 0;
  GLuint m_sky_tex = 0;
  int m_sky_w = 0;
  int m_sky_h = 0;
  u64 m_sky_frame = 0;
  bool sky_ready() const { return m_sky_fbo && m_sky_frame == m_fx_count + 1; }

  // copy of the scene being composited
  GLuint m_scene_fbo = 0;
  GLuint m_scene_tex = 0;
  int m_scene_w = 0;
  int m_scene_h = 0;

  // the camera of the frame before, for motion blur
  EnhancedCamera m_prev_camera;
  float m_prev_fy = 1.f;
  double m_time = 0;
  // warm glows seen at the same spot (world, game units): the ones that stay are fires, the shots
  // and muzzle flashes move on or die out
  struct FireMemory {
    float pos[3];
    float size;
    double first, last;
    int hits;
  };
  std::vector<FireMemory> m_fires;
  // explosions of the last moment (world, game units): a flash of light and a shockwave
  struct Blast {
    float pos[3];
    float radius;
    double start;
    float dir[3] = {0.f, 0.f, 0.f};  // gun blasts: where it's fired (world)
    int kind = 0;  // 0: an explosion, 1: the red gun's blast, 2: the red gun charging, 3: charged
    float ground = 1e12f;  // the ground under it, world height, once known (update_blast_fx)
    int probe = -1;
    bool fx_done = false;
  };
  std::vector<Blast> m_blasts;
  EnhancedGroundProbe m_ground_probe;
  void update_blast_fx(const EnhancedCamera& cam, bool on, int w, int h);
  // where Jak was lately (world, game units): rings spread on the water from these
  struct WakePoint {
    float pos[3];
    double time;
    bool ride = false;  // behind a vehicle or the board: foam churned along it
    bool splash = false;  // where he came down fast (a jump into the water): a bigger ring
  };
  std::vector<WakePoint> m_wake;
  float m_wake_prev_y = 0.f;  // (Jak's height a frame ago, and whether he was falling fast)
  double m_wake_prev_t = -1.0;
  bool m_wake_falling = false;
  // Jak's footprints (a print every stride, left and right in turn) and the ruts of what he drives
  struct Print {
    float pos[3];
    float heading;  // radians, atan2(x, z) of the way he went
    int kind;       // 0 left foot, 1 right foot, 2 ruts
    double time;
    float seg = 0.f;  // ruts: how far back the piece reaches (to the one before), game units
    bool snow = false;  // left only because snow lay there: goes when the snow melts
  };
  std::vector<Print> m_prints;
  float m_last_print[3] = {};
  bool m_last_print_valid = false;
  bool m_print_left = true;
  // Jak's steps and landings on any ground, for the splashes in the puddles (kept a second)
  struct Step {
    float pos[3];
    float strength;  // 1 a step, 2 a landing
    double time;
  };
  std::vector<Step> m_steps;
  std::vector<Step> m_bounces;  // raindrops bouncing off the ground around Jak (strength 0)
  int m_last_player_state = 0;
  // dust kicked up behind a vehicle or the board in the desert, spray where they cross water
  struct Puff {
    float pos[3];
    float size;  // meters
    int kind;    // 0 dust, 1 spray, 2 snow, 3 smoke
    float seed;
    float life;  // seconds
    double time;
  };
  std::vector<Puff> m_puffs;
  // fireflies at night, seeds and pollen drifting by day, around Jak out in the wild (world, game
  // units; vel in game units a second)
  struct Mote {
    float pos[3];
    float vel[3];
    float seed;            // 0..999, a whole number (the shader reads it from the uniform's w)
    float home[3];         // fireflies: the swarm it belongs to (they keep to a spot of the world)
    float age = 0.f;       // s; it fades in, lives, fades out, and comes back elsewhere
    float life = 0.f;      // s; 0: waiting for a swarm to join
    float fade = 0.f;
  };
  bool m_motes_night = false;
  double m_motes_pond = -1e9;  // when an oasis' water was last drawn (fireflies there at night)
  std::vector<Mote> m_motes;
  float m_motes_on = 0.f;  // fades in and out with the place and the weather
  double m_motes_time = -1.0;
  // a puff of what the ground is made of where Jak steps or lands (sand in the desert, snow while
  // it snows; nothing on wet ground: the puddles splash instead)
  void ground_puff(const float* pos, float size, float life, bool step);
  float m_ride_last[3] = {};
  double m_ride_last_time = -1.0;
  float m_ride_speed = 0.f;  // m/s, smoothed
  float m_ride_dir[2] = {0.f, 1.f};
  double m_puff_time = 0.0;
  bool m_puff_left = false;
  int m_last_ride_state = 0;
  const FireMemory* note_fire_glow(const float* pos, float size);
  bool is_fire(const FireMemory& f) const;
  // far lamps seen at the same spot (world, game units): still beacons when the game stops drawing
  // their glow (its far entities and particles are culled long before the town goes out of view)
  struct LampMemory {
    float pos[3];
    float size;
    float color[3];  // its glow's peak (glows pulse)
    double first, last;
    double peak_t = 0.0;  // when the peak was seen
    float hold = 1.f;     // the peak's share still held when last seen (decays after 2 s)
    float fade = 1.f;     // the game's distance fade when last seen
    // (a blinking lamp: its glow gone while on screen and back, 3 times in 6 s; its light follows
    // its glow, no peak held, none from memory while on screen)
    bool dark_on_screen = false;
    int blinks = 0;
    double blink_t = -100.0;
    bool blinking(double now) const { return blinks >= 3 && now - blink_t < 6.0; }
  };
  std::vector<LampMemory> m_lamps;
  // the glowing surfaces of the levels in use (EnhancedGlowLights.h), per level load
  std::unordered_map<u64, std::vector<EnhancedGlowSource>> m_glow;
  const LampMemory* remember_lamp(const float* pos, float size, const float* color, float fade);

  // god rays, half resolution
  void do_shafts(GLuint scene_tex, GLuint screen_vao, SharedRenderState* render_state,
                 ScopedProfilerNode& prof);
  GLuint m_shaft_fbo = 0;
  GLuint m_shaft_tex = 0;
  int m_shaft_w = 0;
  int m_shaft_h = 0;
  bool m_shafts_ready = false;
  bool m_haze_shadow_ready = false;  // the shafts texture's alpha: the desert haze's shadow

  // indirect light, half resolution (0: raw, 1: blur temp)
  void do_gi(GLuint scene_tex, GLuint screen_vao, SharedRenderState* render_state,
             ScopedProfilerNode& prof);
  GLuint m_gi_fbo[2] = {0, 0};
  GLuint m_gi_tex[2] = {0, 0};
  int m_gi_w = 0;
  int m_gi_h = 0;
  bool m_gi_ready = false;
  float m_sun_view[3] = {0, 0, 0};  // the key light (view space)
  float m_sky_view[3] = {0, 0, 0};  // the sun as seen in the sky (view space)

  // sun shadow map: the static geometry of the loaded levels (tfrag, tie) drawn from the sun
  void do_shadow_map(SharedRenderState* render_state, ScopedProfilerNode& prof);
  struct ShadowDraw {
    GLuint vertices = 0;
    GLuint indices = 0;
    bool own_indices = false;  // tfrag: built here
    u32 count = 0;
    GLenum mode = GL_TRIANGLES;
    bool cut = false;
    bool own_vertices = false;  // wind ties: world positions built here
    bool wind = false;          // a caster (drawn with shadow_casters only)
    bool shrub = false;         // a shrub's (their vertex layout; the near map only)
  bool big = false;           // the big shrubs' strips again (over 4 m): the far map only
    u32 first = 0;              // first index
    GLuint tex = 0;             // alpha tested with this texture (0 = solid)
    float alpha = -1.f;         // its cutoff (< 0: the shrubs' kShadowAlphaRef)
  };
  std::unordered_map<u64, std::vector<ShadowDraw>> m_shadow_draws;  // by level load id
  void add_wind_shadow_draws(const LevelData* lev, bool cut, std::vector<ShadowDraw>* draws);
  // (mvp: the sun map's m_light_mvp when null; only: just these draws (indices into the casters'
  // draws); upload false: the bones are already in the buffer this frame)
  void draw_shadow_casters(SharedRenderState* render_state,
                           ScopedProfilerNode& prof,
                           const float* mvp = nullptr,
                           const std::vector<u32>* only = nullptr,
                           bool upload = true);
  // lamps' shadow maps (tuning lights.shadow_maps: how many, 0 = off, the screen-space march as
  // before): the strongest lamps around get a cube map each, slots of one cube map array. Their
  // static part (the levels' geometry, as the sun map draws it) is drawn once, a few faces a frame,
  // and kept while the lamp stays wanted; each frame a copy of it gets the characters near the lamp.
  void do_lamp_shadows(SharedRenderState* render_state, ScopedProfilerNode& prof);
  // (the arrays hold lights.shadow_maps of them: more than the 8 casters, so a lamp's map is kept a
  // while after it leaves them and a camera turned back finds the maps still drawn)
  static constexpr int kLampSlots = 16;
  struct LampSlot {
    float pos[3] = {0.f, 0.f, 0.f};  // world, game units
    float far_u = 0.f;               // game units
    float radius_u = 0.f;            // the light's reach, game units
    int faces = 0;                   // static faces drawn (6: ready)
    u32 seen = 0;                    // last frame it was wanted
    u32 gen = 0;                     // the casters' levels it was drawn with
    bool used = false;
    bool live_valid = false;  // the live map holds a copy of the static part
    u8 dirty = 0;             // faces of the live map with characters drawn in
  };
  LampSlot m_lamp_slots[kLampSlots];
  struct LampWant {
    float pos[3];
    float radius;
    // a lamp that may soon cast (lights.map_prewarm): its static map drawn ahead in a spare slot,
    // never a caster's slot, so it is ready when it joins (no march-to-map switch where seen)
    bool prewarm = false;
  };
  struct LampStill {
    std::array<float, 3> pos;  // where it was first seen still
    u32 frames = 0;            // frames it stayed put
    u32 last = 0;              // the last frame it was wanted (kept ~120 frames after)
  };
  std::vector<LampStill> m_lamp_still;
  std::vector<LampWant> m_lamp_want;  // last frame's shadow-casting lamps, strongest first (world)
  GLuint m_lamp_static_tex = 0, m_lamp_tex = 0, m_lamp_fbo = 0;
  int m_lamp_res = 0;
  int m_lamp_alloc = 0;  // slots the arrays hold
  float m_lamp_near_u = 0.f;  // the near plane the kept faces were drawn with
  u32 m_lamp_frame = 0;
  u32 m_lamp_static_total = 0, m_lamp_assigns = 0;  // static faces drawn, slots given (log)
  bool m_lamp_ready = false;  // the live array holds this frame's maps
  double m_lamp_log_time = 0.0;
  // the characters around Jak seen from below (their lowest point per column, a small depth map):
  // their ground occlusion in the composite, by day and night (tuning shadow.chr_occ_m: half side),
  // and their contact shadows toward the lamps
  void do_chr_occlusion(SharedRenderState* render_state, ScopedProfilerNode& prof);
  GLuint m_chr_occ_fbo = 0;
  GLuint m_chr_occ_tex = 0;
  float m_chr_occ_mvp[16] = {};
  float m_chr_occ_depth_m = 0.f;  // the map's height span (m)
  bool m_chr_occ_ready = false;
  GLuint m_caster_bones = 0;
  size_t m_caster_bones_size = 0;
  GLuint m_caster_vao = 0;
  // TAA motion vectors (taa.motion): where each character pixel was last frame, from its model's
  // bones this frame and last (found again by name and place). RG16F, uv offset; (64, 0): none
  bool do_motion(SharedRenderState* render_state,
                 ScopedProfilerNode& prof,
                 int w,
                 int h,
                 const float to_prev[3][3],
                 const float offset[3],
                 bool reproject);
  struct MotionModel {
    u64 hash = 0;
    u32 bone_count = 0;
    u32 first_bone = 0;
    float center[3] = {0, 0, 0};  // its bones' mean place, in its frame's view space
  };
  std::vector<MotionModel> m_mv_prev;
  GLuint m_mv_bones[2] = {0, 0};
  size_t m_mv_bones_size[2] = {0, 0};  // [0] this frame's bones, [1] last frame's
  bool m_mv_prev_ok = false;
  GLuint m_mv_fbo = 0;
  GLuint m_mv_tex = 0;
  bool m_mv_stamped = false;  // the target is RGBA16F with the frame's stamp (taa.motion_stamp)
  float m_mv_stamp = -1.f;     // this frame's, 1..1024; -1 when off
  int m_mv_w = 0;
  int m_mv_h = 0;
  int m_mv_matched = 0;  // models found again this frame (the log's "motion" line)
  int m_mv_models = 0;
  int m_mv_still = 0;    // ...of them still in the world (the camera's reprojection is theirs)
  int m_mv_draws = 0;    // draw calls made for the moving ones
  double m_mv_cpu[6] = {0, 0, 0, 0, 0, 0};  // ms summed: matching, bones' upload, bind, clear, program, draws (the log's)
  std::vector<float> m_mv_prev_bones;  // last frame's cs.bones (the still test)
  GLuint m_shadow_fbo = 0;
  GLuint m_shadow_tex = 0;
  GLuint m_shadow_vao = 0;
  int m_shadow_res = 0;
  bool m_shadow_ready = false;
  float m_light_mvp[16] = {};  // world (game units) -> shadow map clip space, row-major
  GLuint m_shadow_far_fbo = 0;  // the far map (the mountains' long shadows), the same kind
  GLuint m_shadow_far_tex = 0;
  bool m_shadow_far_ready = false;
  u32 m_shadow_far_frame = 0;
  float m_light_mvp_far[16] = {};
  // the maps' depth spans (meters): the composite's biases and penumbrae are in meters
  float m_shadow_near_span_m = 600.f;
  float m_shadow_dir[3] = {0.f, 0.f, 0.f};  // the light's direction the maps use
  // the world point the maps' texel grids are pinned to (game units; moved in shadow.anchor_m steps
  // with the camera): the sun's turn moves a grid by angle x distance from it, not from the origin
  float m_shadow_anchor[3] = {0.f, 0.f, 0.f};
  bool m_shadow_anchor_set = false;
  float m_shadow_turn_deg = 0.f;  // how far the maps' direction turned since the last log line
  float m_shadow_far_span_m = 6000.f;
  // the middle map (tuning shadow.mid_on): 2048 over +-320 m, between the near and the far one,
  // drawn on the frames the far map skips
  GLuint m_shadow_mid_fbo = 0;
  GLuint m_shadow_mid_tex = 0;
  bool m_shadow_mid_ready = false;
  float m_light_mvp_mid[16] = {};
  float m_shadow_mid_span_m = 2000.f;
  // the far and middle maps kept between frames (tuning shadow.cache): redrawn only when their
  // snapped square moves, the light turns, the casters' levels change, or they get old
  u32 m_shadow_draws_gen = 0;   // +1 whenever a level's casters come or go
  u32 m_shadow_far_gen = 0;
  u32 m_shadow_mid_gen = 0;
  u32 m_shadow_far_age = 0;
  u32 m_shadow_mid_age = 0;
  u32 m_shadow_cache_frames = 0, m_shadow_cache_far_n = 0, m_shadow_cache_mid_n = 0;
  // the near map's static part (tuning shadow.near_cache): the levels' geometry without the
  // wind-blown trees, kept between frames as the far map is; each frame it is copied into the live
  // near map and only the trees and the characters are drawn over it
  GLuint m_shadow_near_static_fbo = 0;
  GLuint m_shadow_near_static_tex = 0;
  bool m_shadow_near_static_ready = false;
  float m_light_mvp_near_static[16] = {};
  u32 m_shadow_near_gen = 0;
  u32 m_shadow_near_age = 0;
  u32 m_shadow_cache_near_n = 0;

  // ray-traced reflections: each level's hierarchy (built at load, see EnhancedRayTrace.h) in its
  // own buffers, copied into one set of buffers for the levels in use whenever that set changes
  void update_rt(SharedRenderState* render_state);
  void update_snow();
  void count_sandover(const std::string& level, bool in_sandover);
  bool snow_earned() const;  // the changing weather may snow on Sandover (3rd visit on, an hour played)
  bool m_snow_flat = false;  // the white coat only, no thickness (Snowy Mountain)
  bool m_progress_read = false, m_sandover_left = false;
  double m_played_s = 0.0, m_progress_time = 0.0, m_progress_moved = -1e9, m_progress_saved = 0.0;
  double m_sandover_away = 0.0;
  int m_sandover_visits = 0;
  float m_progress_at[2] = {0.f, 0.f};
  bool m_snow_deep = false;
  // how much of the sky above Jak is hidden (0..1): a few rays up through the levels' hierarchies
  // (in_room: how much of it by a level that is no street of Jak II's city, the nearest thing over him)
  float trace_cover(const float pos[3], float* in_room = nullptr) const;
  struct RtLevelGpu {
    GLuint buf[3] = {0, 0, 0};  // nodes, triangles, palettes
    u32 size[3] = {0, 0, 0};    // bytes
    GLuint tex = 0;             // its textures (2D array, one mip level)
    int layers = 0;
    bool in_use = false;  // false: the loader still holds the level, but the game left it
    bool street = false;  // Jak II: a district of the city ("cty...")
    // the hierarchy on the CPU too, for the rays traced here (is Jak under a roof?); its colors
    // and textures go once they're on the GPU
    std::shared_ptr<EnhancedRtLevel> cpu;
  };
  std::unordered_map<u64, RtLevelGpu> m_rt_levels;  // by level load id
  std::vector<u64> m_rt_in_use;
  GLuint m_rt_buf[3] = {0, 0, 0};
  GLuint m_rt_tex = 0;  // all their textures (2D array with mipmaps)
  int m_rt_count = 0;                    // levels in the combined buffers
  std::array<s32, 16 * 4> m_rt_base{};   // per level: node, triangle, palette, texture layer base
  bool m_rt_ready = false;

  // volumetric mist, half resolution
  void do_volume(SharedRenderState* render_state, GLuint screen_vao, ScopedProfilerNode& prof);
  GLuint m_vol_fbo = 0;
  GLuint m_vol_tex = 0;
  int m_vol_w = 0;
  int m_vol_h = 0;
  bool m_vol_ready = false;

  // the clouds, a pixel for every 2x2, blended over frames (draw_clouds)
  void draw_clouds(GLuint id, int w, int h, bool history, GLuint render_fbo, ScopedProfilerNode& prof,
                   SharedRenderState* render_state);
  GLuint m_cloud_fbo[2] = {0, 0};
  GLuint m_cloud_tex[2] = {0, 0};
  int m_cloud_w = 0;
  int m_cloud_h = 0;
  int m_cloud_cur = 0;
  bool m_cloud_history = false;
  GLuint m_rays_fbo = 0;  // the rays through the clouds at the clouds' size (enh_cloud_rays)
  GLuint m_rays_tex = 0;
  int m_rays_w = 0;
  int m_rays_h = 0;
  // the world's sun shadow looks at half size, by enh_sun_half (unit 34, sun_half_on)
  void draw_sun_half(GLuint id, int w, int h, GLuint render_fbo, ScopedProfilerNode& prof,
                     SharedRenderState* render_state);
  GLuint m_sun_half_fbo = 0;
  GLuint m_sun_half_tex = 0;
  int m_sun_half_w = 0;
  int m_sun_half_h = 0;
  // the lamps' light where the composite has no depth copy (the Performance preset), by enh_lamps:
  // its own depth copy, and the light the composite adds in the indirect light's place (unit 7)
  void draw_lamps_lite(GLuint id,
                       int n,
                       float strength,
                       int w,
                       int h,
                       GLuint render_fbo,
                       GLuint screen_vao,
                       ScopedProfilerNode& prof,
                       SharedRenderState* render_state);
  void free_lamps_lite();
  GLuint m_lite_depth_fbo = 0;
  GLuint m_lite_depth_tex = 0;
  GLuint m_lite_fbo = 0;
  GLuint m_lite_tex = 0;
  int m_lite_w = 0;
  int m_lite_h = 0;
  GLuint m_noise_tex = 0;  // gnoise as a picture (post.noise_lut, unit 20)

  // the area's look and weather, eased toward the current area's each frame (update_scene)
  struct Grade {
    float lift[3] = {0.f, 0.f, 0.f};  // added in the shadows
    float gain[3] = {1.f, 1.f, 1.f};  // multiplies the highlights
    float saturation = 1.f;           // times the setting
    float contrast = 0.f;             // plus the setting
    float warmth = 0.f;
    float clouds = 0.45f;             // sky cover, 0..1
    float sand = 0.f;                 // olive and dull greens pushed toward golden sand (0..1)
    float sun_haze = 0.f;             // warm haze lit by the sun over the distance (0..1)
    float rock_detail = 0.f;          // the rock picture over rock and cliffs (0..1)
    float headlights = 1.f;           // the vehicles' headlights (times)
    float glows = 1.f;                // the light the game's glows cast (times)
    float lamps = 1.f;                // the levels' own lamps and fires (times)
    float golden = 0.f;               // the late afternoon's amber look (0..1)
    float sun_yaw = 0.f;              // the sun's path turned around the up axis (degrees)
    float morning_yaw = 0.f;          // and further in the morning (degrees)
    float sun_max_elev = 90.f;        // in the late afternoon, the sun no higher than (degrees)
    float light_yaw = 0.f;            // the light on the scene turned farther than the sun (degrees)
    float light_max_elev = 90.f;      // in the late afternoon, that light no higher than (degrees)
    float day_sky = 0.f;              // the clear day sky and its clouds (0..1)
    float rock_sun = 0.f;             // the sun's direction lighting rock and cliffs (0..1)
  float wall_sun = 0.f;             // and, milder, walls and plain scenery (0..1)
  };
  void update_scene();
  // Enhanced's fog in numbers, from its level (m_fog): the air's haze for the composite (how thick
  // at the camera, how fast it thins with height, how much of the picture it may take), the low
  // fog on the ground, the drifting mist of the volume pass. Tuning "fog": {"light", "heavy"}
  struct FogNow {
    float density = 0.f;      // per meter, at the camera
    float height = 60.f;      // meters: thinner by e every this much higher
    float amount = 0.f;       // at most this much of the fog's color (0..1)
    float mist = 0.f;         // the low fog on the ground (0..1; the composite's weather2.y)
    float vol_density = 0.f;  // the volume pass' mist, per meter at the ground (0: none)
  };
  FogNow fog_now() const;
  // the fog's level: 0 none, kFogLight the light fog (all of it), 1 the heavy one
  static constexpr float kFogLight = 0.3f;
  float fog_light() const { return std::min(std::max(m_fog / kFogLight, 0.f), 1.f); }
  float fog_heavy() const { return std::min(std::max((m_fog - kFogLight) / (1.f - kFogLight), 0.f), 1.f); }
  Grade m_grade;
  float m_rain = 0.f;  // 0..1
  float m_dust = 0.f;
  float m_wet = 0.f;    // the ground: soaks fast in the rain, dries slowly after
  float m_puddle = 0.f; // the puddles' water: fills slower, outlasts the wet ground by minutes
  // the streets damp at night without rain (Haven, world.json's weather "damp"): the level
  // now (eased), and the evening's picks (pick_evening): the roll against the zone's chance, how
  // damp between the zone's from and to, and which patches (0-7)
  float m_damp = 0.f;
  float m_damp_roll = 1.f, m_damp_amount = 0.5f;
  int m_damp_seed = 0;
  float m_storm = 0.f;  // thunderstorm: lightning, wind
  float m_mist = 0.f;   // low fog on the ground (the heavy fog's, from fog_now)
  float m_clear = 0.f;  // the sun out after the rain: shafts, rainbow, steam
  float m_snow_cover = 0.f;  // snow lying on the ground (0..1): builds up as it snows, melts after
  float m_snow = 0.f;   // snowfall (0..1)
  std::string m_visit_zone;     // the zone (town) Jak was last in; m_visit_offset: where its weather cycle starts
  double m_visit_offset = 0.0;
  float m_fog = 0.f;    // Enhanced's fog, its level: 0 none, kFogLight the light one, 1 the heavy one
  float m_game_fog = 0.f;  // Jak II: the game's own fog's share of the picture 150 m off (0..1), eased
  bool m_vol_mist = false;  // the volume pass holds mist (the heavy fog), not only the lamps' light
  bool m_fog_roofed = false;  // no fog here: under a roof (the last frame's)
  int m_fog_picked = -1;      // the menu's Fog and Weather, as last seen
  float m_fog_hurry = 0.f;    // seconds left of the fog changing fast (a door, a pick in the menu)
  float m_fog_ground_y = 0.f;       // the ground the mist lies on (world y, meters): where Jak last stood
  bool m_fog_ground_valid = false;
  float m_heat = 0.f;   // hot air shimmering up from lava (0..1)
  float m_sunny = 0.f;  // a bright summer day: saturated, warm sun, deep blue sky
  float m_flash = 0.f;  // lightning flash, 0..1
  float m_bolt[4] = {};  // the bolt: azimuth (rad), seed, age (s), strength
  double m_next_bolt = 0;
  float m_sheet = 0.f;       // sheet lightning: the whole sky lit from inside the clouds
  float m_sheet_age = 10.f;
  float m_sheet_strength = 0.f;
  double m_next_sheet = 0;
  double m_thunder_at = -1;  // when the last bolt's thunder arrives (s)
  // lightning striking the ground (g_enhanced_strike): when the next is asked for, and the one
  // being drawn (world, game units; m_strike_age < 0: none)
  double m_next_strike = 0;
  float m_strike_pos[3] = {};
  float m_strike_age = -1.f;
  int m_thunder_kind = 0;
  float m_wind[2] = {0.f, 1.f};  // the dust's wind direction (world xz)
  float m_wind_speed = 8.f;      // m/s
  float m_wind_amount = 0.15f;   // the weather's wind (0 still .. 1.5 blizzard), eased
  double m_drift[2] = {0, 0};    // how far the wind has carried the dust (m, wrapped)
  int m_weather_state = 0;       // what the changing weather is doing now (for the debug text)
  int m_season = 0;              // 0 spring .. 3 winter
  float m_cover_room = 0.f;      // the same, by a room's geometry (Jak II: Jak is in it, not at its door)
  float m_cover_now = 0.f;       // the sky hidden above Jak, as last traced (0..1)
  bool m_under_roof = false;     // no weather falls: a level or a room under a roof
  float m_roof_hurry = 0.f;      // seconds left of its quick fade, in and out
  float m_cam_cover = 0.f;       // the sky hidden above the camera, as last traced (0..1)
  float m_cam_cover_pos[3] = {};  // where it was traced
  float m_cover = 0.f;           // m_cover_now, eased: the rain on the roof over him
  int m_spell = 0;               // the changing weather's current spell (SpellKind)
  int64_t m_spell_index = -1;    // which of the zone's spells (logged once per change)
  std::string m_spell_zone;      // the zone it was rolled in
  // the weather's own clock (s): m_time sped up by tuning weather.time_scale (tests fast-forward)
  double m_weather_clock = 0.0;
  float m_cine = 0.f;  // cutscene depth of field, eased in and out
  float m_movie = 0.f;  // a cutscene plays, eased: its close-ups get the game's own shading
  int m_zone = 0;
  bool m_pond = false;  // the water here is a pond (Jak 3's desert oases)
  float m_night = 0.f;
  // each evening picks its sky (pick_evening): the sunset (red: rare, deep and warm) and the night
  // that follows (SkyNight). m_dusk: the sun going down (0..1), m_red_dusk: the red sunset's
  // strength now (eased); m_sky_force_*: the menu's pick for testing (-1: the evening's own)
  enum SkyNight { kStarry, kFewStars, kFullMoon, kNearlyFull, kRedEclipse, kSkyNights };
  int m_night_kind = kStarry;
  bool m_red_sunset = false;
  float m_dusk = 0.f;
  float m_red_dusk = 0.f;
  float m_last_hour = -1.f;
  int m_sky_force_night = -1;
  int m_sky_force_red = -1;
  void pick_evening();
  float night_darkness() const;
  float night_depth() const;  // the same, also where the night isn't drawn darker (no occlusion)
  // the vehicles' headlights (world): position, strength; direction. Kept until the game sends
  // the next frame's
  std::vector<std::array<float, 8>> m_headlights;
  float m_lamp_on = 0.f;  // Jak's lamp in the desert, fading in and out
  float m_lantern[4] = {};  // view space, strength (0: none)
  // the lantern bulb following Jak on a spring: its place next to him (m) and how fast it moves
  // there (m/s), Jak's last position and velocity, and where it is (world, game units)
  float m_bulb_off[3] = {};
  float m_bulb_vel[3] = {};
  float m_bulb_jak[3] = {};
  float m_bulb_jv[3] = {};
  float m_bulb_pos[3] = {};
  bool m_bulb_out = false;
  int m_lamp_mode = 0;           // 0 by itself (desert nights), 1 switched on, 2 switched off
  int m_lamp_toggles_seen = -1;  // the player's switch count last seen
  double m_bulb_time = 0.0;
  std::vector<std::array<float, 4>> m_fire_spawners;  // world xyz, kind (EnhancedFires)
  double m_fire_spawners_time = 0.0;
  double m_headlights_time = -1.0;
  bool m_enclosed = false;  // under a roof (world.json "enclosed", or an indoor zone)
  bool m_city = false;  // a lit city (Haven, Spargus): its glow on the night sky
  // Haven's night lights (up to 160 lights, the lit signs, the damp streets): everywhere in Jak 3 (as
  // it was made), in Jak II's streets only, not its rooms nor the levels out of the city
  bool m_town_lights = false;
  bool m_village_near = false;  // one of Jak 1's villages, or a level with their lanterns, is loaded
  float m_village_lit = 0.f;    // its lamps: 0 by day .. 1 lit
  bool m_haven_windows = false;  // Haven (Jak 3): its far walls' made-up lit windows at night
  bool m_pale_ground = false;  // Haven's slums (pale flagstones): the night's pale-ground press
  // cutscene autofocus: a few depth samples around the middle of the screen, read back a frame
  // later (two pixel buffers in turn, no stall)
  void read_focus(int w, int h);
  GLuint m_focus_pbo[2] = {0, 0};
  int m_focus_cur = 0;
  bool m_focus_pending[2] = {false, false};
  float m_focus = 0.f;  // view z (game units), 0 = none yet
  bool m_cam_cut = false;  // the camera cut, teleported or turned suddenly this frame
  // the eye's adaptation: 48 scene pixels read back a frame later (as the focus), their mean
  // brightness eases the picture up in the dark and down in the glare, over a second or two
  void read_exposure(int w, int h);
  GLuint m_adapt_pbo[2] = {0, 0};
  int m_adapt_cur = 0;
  bool m_adapt_pending[2] = {false, false};
  bool m_adapt_half[2] = {false, false};  // that buffer holds half floats (an RGBA16F scene)
  // (post.exposure_blit: the 48 pixels blitted to an 8x6 target, then one read, not 48 reads)
  GLuint m_adapt_fbo = 0, m_adapt_tex = 0;
  bool m_adapt_tex_half = false;
  GLuint m_adapt_scene_tex = 0;  // the scene texture whose format was last queried
  bool m_adapt_scene_half = false;
  float m_adapt = 1.f;
  float m_jak_wet = 0.f;  // Jak out of the water: wet, drying over some seconds
  float m_chroma = 0.f;   // colors split at the screen's edges: a hit, Dark Jak
  float m_dawn_fog = 0.f;  // the low fog of the morning (outdoor areas)
  double m_adapt_time = 0.0;
  // the shadow map read as plain depths (soft shadows' blocker search), not compared
  GLuint m_shadow_raw_sampler = 0;

  // temporal anti-aliasing: two history buffers, written in turn
  GLuint m_taa_fbo[2] = {0, 0};
  GLuint m_taa_tex[2] = {0, 0};
  int m_taa_w = 0;
  int m_taa_h = 0;
  int m_taa_cur = 0;
  bool m_taa_history = false;
  bool m_jittered = false;
  bool m_had_scene = true;  // the last composite had the scene's depth (no TAA without it: no jitter)
  u32 m_frame = 0;

  // auto quality: the GPU time of each frame (timestamps at begin_frame and the end of the post
  // pass, read back a few frames later), smoothed; the level is how many passes are set aside
  void update_auto_quality();

 public:
  float gpu_ms() const { return m_gpu_ms; }
  float gpu_post_ms() const { return m_gpu_post_ms; }
  float gpu_lag_ms() const { return m_gpu_lag_ms; }
  int auto_level() const { return m_auto_level; }
  static std::string pass_times();
  // diagnostics: size-keyed texture reallocations since the last take_reallocs(), "ssao x3 2560x1600"
  static void note_realloc(const char* pass, int w, int h);
  static std::string take_reallocs();

 private:
  GLuint m_gpu_query[4][3] = {};  // frame start, post start, post end
  bool m_gpu_query_used[4] = {};
  int m_gpu_query_slot = 0;
  bool m_gpu_query_open = false;
  float m_gpu_ms = 0.f;
  float m_gpu_post_ms = 0.f;
  float m_gpu_other_ms = 0.f;  // the frame's GPU time outside the post pass, when it was measurable
  // how far the GPU is behind the CPU when a frame starts (its frame-start timestamp against the
  // GPU clock the CPU read as it queued it), smoothed: near 0 = the GPU waited for the CPU, so it
  // has time to spare whatever its (lowered) clock makes the passes read; several ms = it's still
  // drawing the frame before, the graphics card is what holds the frame back
  GLint64 m_gpu_cpu_t0[4] = {};
  float m_gpu_lag_ms = 0.f;
  double m_gpu_room_since = 0.0;  // since when the GPU waits for the CPU at 60 fps (0 = it doesn't)
  double m_auto_up_at = -1e9;     // the last step back up, and how long to wait before the next
  double m_auto_up_wait = 10.0;
  float m_frame_ms = 16.7f;    // the real frame time (the CPU's clock), smoothed
  double m_last_frame = 0.0;
  double m_slow_since = -1.0;  // when the frame rate fell under ~58 (and not as low as a loading)
  double m_fast_since = 0.0;
  double m_warm_since = 0.0;  // the last frame of a load (under 40 fps): no step up for 10 s after
  int m_auto_level = 0;
  // the passes the auto quality sets aside, fading (1 = on)
  float m_fade_volume = 1.f, m_fade_gi = 1.f, m_fade_rays = 1.f;
  double m_auto_changed = 0.0;
  static constexpr int kAutoLevels = 6;
  float m_level_post[kAutoLevels] = {};  // the post pass's time when a level was entered, then what it saved
  float m_level_cost[kAutoLevels] = {};
  bool m_level_cost_pending = false;
};
