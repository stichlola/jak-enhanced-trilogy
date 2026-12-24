#pragma once

#include <algorithm>
#include <atomic>
#include <array>
#include <cstring>
#include <mutex>
#include <vector>
#include <string>

#include "common/common_types.h"

/*!
 * Jak Enhanced Trilogy: values the game hands to the renderer through the kernel (kmachine.cpp).
 */

// The key light ("sun") direction of the current time of day, world space, as the game's
// time-of-day light-group 0 dir0. Set every frame by pc-enhanced-set-sun.
struct EnhancedSun {
  float dir[3] = {0.f, 1.f, 0.f};
  // how much of its shadows to show (Jak 3: none while the sun turns into the moon)
  float shadow = 1.f;
  bool valid = false;
};
extern EnhancedSun g_enhanced_sun;

// Jak's position (world, game units), set every frame by pc-enhanced-set-player: grass bends away
// from it.
struct EnhancedPlayer {
  float pos[3] = {0.f, 0.f, 0.f};
  // 0 elsewhere, 1 on foot on soft ground (sand, dirt, snow), 2 driving, 3 on foot on other
  // ground, 4 on the board, 5 driving or boarding over water, 6 on the board in the air, 7 driving in
  // the air
  int state = 0;
  int lamp_toggles = 0;  // how many times the player switched Jak's lantern (mod 64)
  int flags = 0;         // 1 Jak touches water, 2 he is Dark Jak, 4 he has just been hit
  bool valid = false;
};
extern EnhancedPlayer g_enhanced_player;

// The jetboard's throttle: the controller's left trigger as pressed (0..1, read straight from the
// pad: the game only gets L2 as a button), and the boost the game made of it (0..1, eased), set by
// pc-enhanced-board-boost: the speed effects
extern std::atomic<float> g_enhanced_l2_trigger;
extern std::atomic<float> g_enhanced_board_boost;
// Jak 3: whether Jak aims his gun (0/1; the player's second vector, z): a light depth of field
extern std::atomic<float> g_enhanced_aim;
// The characters' relief, materials per part and live eyes (merc2.frag), from the settings' char_detail:
// 0 = off, the look without them
extern std::atomic<float> g_enhanced_char_detail;

// OpenGOAL's debug toolbar (ImGui's menu bar at the top) only in a debug start (-debug): a player's
// game never shows it, whatever debug-settings.json says (set by main from the arguments)
extern bool g_enhanced_debug_toolbar;

// The level Jak is in, the hour (0-24, fractional) and whether a cutscene plays, set every frame by
// pc-enhanced-set-scene: grading per area, weather, cutscene depth of field
struct EnhancedScene {
  std::string level;
  std::string continue_point;  // the game's current one (Jak 3: a private level's way back to its start)
  float hour = 12.f;
  bool movie = false;
  bool valid = false;
  std::mutex mutex;
};
extern EnhancedScene g_enhanced_scene;

// The game's own sandstorm (desert-dust-storm.gc), set every frame while it runs by
// pc-enhanced-set-dust: intensity 0..1, the wind's direction (world xz) and speed (game units/s).
// Stale after a moment without updates (the storm process is gone).
struct EnhancedDust {
  std::atomic<float> intensity{0.f};
  std::atomic<float> wind_x{0.f}, wind_z{1.f}, wind_vel{0.f};
  std::atomic<int> frame{-1000};  // the renderer's frame counter at the last update
  std::atomic<int> now{0};        // the renderer's frame counter
};
extern EnhancedDust g_enhanced_dust;

// Weather and night that change the play (the menu's "Weather and night affect play"), set every
// frame by the post pass: the sand in the air (the game's sandstorm or ours, 0..1), the fog (0..1)
// and the night (0..1). Read by the game: sand slows vehicles on sand and dirt
// (pc-enhanced-storm-drag), a thick fog or sandstorm hides the minimap, more marauders roam the
// desert at night (pc-enhanced-night?).
struct EnhancedPlayWeather {
  std::atomic<bool> enabled{true};
  std::atomic<float> sand{0.f};
  std::atomic<float> fog{0.f};
  std::atomic<float> night{0.f};
  // the post pass draws its own weather (Enhanced on, any weather but the game's own, mode 0) and
  // plays its own rain loops (enhanced_ambience): the game's rain-hiss stays quiet then
  // (pc-enhanced-own-rain?), or it would play under a clear sky whenever the game's hidden cloud
  // and fog values are both high
  std::atomic<bool> own_rain{false};
};
extern EnhancedPlayWeather g_enhanced_play_weather;

// Enhanced balance (Jak 3, the menu's switch, off by default; pc-enhanced-balance?): the guns apart
// from each other and the dark and light powers made worth using in a fight (the game's code reads
// it where each value is set: goal_src/jak3, ";; Enhanced balance")
extern std::atomic<bool> g_enhanced_balance;

// Beds for the nap (game/assets/enhanced/beds.json, marked from the Enhanced menu where Jak stands on
// one): napping within 3 m of one, Jak lies down on it, seen by a camera of its own. The running
// game's, world positions in game units (pc-enhanced-bed).
struct EnhancedBeds {
  std::mutex mutex;
  std::vector<std::array<float, 3>> pos;
};
extern EnhancedBeds g_enhanced_beds;

// Thunder after a lightning bolt, for the game to play (pc-enhanced-thunder): 0 none, else
// kind * 1000 + the bolt's azimuth in degrees (0..359, world: atan2(x, z))
extern std::atomic<int> g_enhanced_thunder;

// The enemies, passers-by and vehicles near Jak (world, game units; w = the radius the grass bends
// in), set every frame by pc-enhanced-set-pushers
struct EnhancedPushers {
  static constexpr int kMax = 8;
  float pos[kMax][4] = {};
  int count = 0;
};
extern EnhancedPushers g_enhanced_pushers;

// The explosions' waves through the grass, same layout (written by the renderer each frame)
struct EnhancedBlastPush {
  static constexpr int kMax = 3;
  float pos[kMax][4] = {};
  int count = 0;
};
extern EnhancedBlastPush g_enhanced_blast_push;

// what bends the grass now: the blasts, then those the game sent
inline EnhancedPushers enhanced_pushers_now() {
  EnhancedPushers out;
  for (int i = 0; i < g_enhanced_blast_push.count && out.count < EnhancedPushers::kMax; i++) {
    for (int k = 0; k < 4; k++) {
      out.pos[out.count][k] = g_enhanced_blast_push.pos[i][k];
    }
    out.count++;
  }
  for (int i = 0; i < g_enhanced_pushers.count && out.count < EnhancedPushers::kMax; i++) {
    for (int k = 0; k < 4; k++) {
      out.pos[out.count][k] = g_enhanced_pushers.pos[i][k];
    }
    out.count++;
  }
  return out;
}

// The strongest dynamic lights of the last frame (world, game units; w: radius / strength), for the
// smoke and dust particles they light (Sprite3)
struct EnhancedSmokeLights {
  static constexpr int kMax = 8;
  float pos[kMax][4] = {};
  float color[kMax][4] = {};
  int count = 0;
  float strength = 0.8f;  // 0 = off
  // the last few explosions (world, game units; w: reach) and their age (s): their smoke turns to
  // darker, thinner soot that clears sooner (look.blast_punch; soot_count 0 = off)
  static constexpr int kSoot = 4;
  float soot_pos[kSoot][4] = {};
  float soot_age[kSoot] = {};
  int soot_count = 0;
};
extern EnhancedSmokeLights g_enhanced_smoke_lights;

// What the sprite renderer needs for the richer smoke and flames (EnhancedParticles): how much (the
// fx_detail setting, 0 = today's look), and the post pass's clock
struct EnhancedFx {
  float detail = 0.f;
  float time = 0.f;
  float sun[4] = {0.f, 1.f, 0.f, 0.f};  // toward the sun (world), how much it lights them (0: night)
  // how much of the day's light the scene has at this hour (1 day, 0 deep night; the sun up or not):
  // the normally blended dust and smoke are darkened by it (Sprite3, tune_smoke_ambient)
  float light = 1.f;
  // the sun going down (0..1: 16:30 to 18:30, out by 20:48; softer at dawn): the dust takes the
  // evening's shade, darker, greyer and thinner (Sprite3, tune_dust_dusk_*)
  float dusk = 0.f;
};
extern EnhancedFx g_enhanced_fx;

// Light sources of the current frame: the game's glow sprites (lamps, torches, shots,
// explosions), recorded by the sprite renderer (Sprite3_Glow.cpp), used as point lights by the
// post pass. World positions in game units, colors 0..~2.
struct EnhancedLights {
  // (room for the far ones faded out too: they took the near lamps' places)
  static constexpr int kMax = 512;
  struct Light {
    float pos[3];
    float size;   // the glow's size, game units
    float color[3];  // before the game's own fade with distance
    float fade;      // that fade: 0 = faded out (still a far beacon)
  };
  Light lights[kMax];
  int count = 0;
  void add(const float* pos, float size, float r, float g, float b, float fade = 1.f) {
    if (count < kMax) {
      auto& l = lights[count++];
      l.pos[0] = pos[0];
      l.pos[1] = pos[1];
      l.pos[2] = pos[2];
      l.size = size;
      l.color[0] = r;
      l.color[1] = g;
      l.color[2] = b;
      l.fade = fade;
    }
  }
};
extern EnhancedLights g_enhanced_lights;

// Jak 1's glowing particles (eco vents, clusters, valves' sparks: additive sprites of the eco
// pictures, saturated), recorded by the sprite renderer this frame, merged by place (2 m), for
// the post pass's glow lights. World positions in game units; color the summed vertex colors.
struct EnhancedGlowSprites {
  static constexpr int kMax = 48;
  float pos[kMax][3];  // sum of the positions
  float color[kMax][3];
  int n[kMax];
  int count = 0;
  bool enabled = true;  // set by the post pass (its glow lights on)
  bool signs = false;   // and the lit signs' lights (Jak 3; Jak II's streets, not in full daylight)
  // (Jak 1 runs the post pass before the sprite buckets: it reads the last frame's, kept here)
  float last_pos[kMax][3];
  float last_color[kMax][3];
  int last_n[kMax];
  int last_count = 0;
  void next_frame() {
    std::memcpy(last_pos, pos, sizeof(float) * 3 * count);
    std::memcpy(last_color, color, sizeof(float) * 3 * count);
    std::memcpy(last_n, n, sizeof(int) * count);
    last_count = count;
    count = 0;
  }
  void add(const float* p, const float* rgba) {
    const float hi = std::max(rgba[0], std::max(rgba[1], rgba[2]));
    const float lo = std::min(rgba[0], std::min(rgba[1], rgba[2]));
    // (white dust and the fires' orange: not eco; eco is blue, yellow, red or green, saturated)
    // (nor a fire's orange: red eco is red, yellow eco yellow, a flame in between)
    const bool flame = rgba[0] >= hi && rgba[1] > 0.3f * rgba[0] && rgba[1] < 0.8f * rgba[0] &&
                       rgba[2] < 0.3f * rgba[0];
    if (flame || hi <= 0.03f || (hi - lo) < 0.5f * hi || rgba[3] <= 0.015f) {
      return;
    }
    const float a = std::min(rgba[3] * 2.f, 1.f);  // (0..255 / 255: 128 is opaque)
    for (int i = 0; i < count; i++) {
      const float dx = pos[i][0] / n[i] - p[0], dy = pos[i][1] / n[i] - p[1],
                  dz = pos[i][2] / n[i] - p[2];
      if (dx * dx + dy * dy + dz * dz < 2.f * 4096.f * 2.f * 4096.f) {
        for (int k = 0; k < 3; k++) {
          pos[i][k] += p[k];
          color[i][k] += rgba[k] * 2.f * a;
        }
        n[i]++;
        return;
      }
    }
    if (count < kMax) {
      for (int k = 0; k < 3; k++) {
        pos[count][k] = p[k];
        color[count][k] = rgba[k] * 2.f * a;
      }
      n[count++] = 1;
    }
  }
};
extern EnhancedGlowSprites g_enhanced_glow_sprites;

// The levels' own lamps (light-sphere): sent by the game each frame (pc-enhanced-set-lights),
// read by the renderer thread, hence the lock. Positions world, game units; w = radius.
struct EnhancedGameLights {
  static constexpr int kMax = 64;
  float pos[kMax][4];
  float color[kMax][4];
  int count = 0;
  std::mutex mutex;
};
extern EnhancedGameLights g_enhanced_game_lights;

// The in-game Enhanced menu (opened with the \ key): its open state, and the one request it hands
// to the game (polled each frame by pc-enhanced-poll-request). Kinds: 1 hour of the day,
// 2 continue point name, 3 teleport "x,y,z,yaw" (meters, degrees), 4 time running ("1") or
// frozen ("0"), 5 on the jetboard, 6 population ("0".."3").
// The time-of-day weights of the current frame (the background's itimes: 8 palettes, 4 channels,
// 0..255 where 64 = 1), captured by TFragment for the ray-traced reflections' hits.
struct EnhancedTimeOfDay {
  bool valid = false;
  s32 itimes[4][4] = {};
};
extern EnhancedTimeOfDay g_enhanced_tod;

// Jak 3: the characters that can be drawn in Jak's place (the menu's "Character", saved as "player"
// by name, JAK_ENHANCED_PLAYER=<name>). Same names and order as *enhanced-characters* in
// goal_src/jak3/engine/target/enhanced-player.gc, which has their art, joints and animations.
struct EnhancedCharacter {
  const char* name;   // saved and asked for by this
  const char* label;  // shown in the menu
};
inline constexpr EnhancedCharacter kEnhancedCharacterTable[] = {
    {"jak", "Jak"},
    {"ashelin", "Ashelin"},
    {"sig", "Sig"},
};
constexpr int kEnhancedCharacterCount =
    sizeof(kEnhancedCharacterTable) / sizeof(kEnhancedCharacterTable[0]);
// the index of a character's name, or -1
inline int enhanced_character_index(const char* name) {
  for (int i = 0; name && i < kEnhancedCharacterCount; i++) {
    if (std::strcmp(name, kEnhancedCharacterTable[i].name) == 0) {
      return i;
    }
  }
  return -1;
}

struct EnhancedMenu {
  bool open = false;
  // the trilogy's start menu (the launcher asks for it, JAK_ENHANCED_START_MENU): the three games,
  // shown once as the program starts. It takes the pad like the menu
  std::atomic<bool> start_menu = false;
  bool start_menu_shown = false;
  bool any_open() const { return open || start_menu; }
  // how many times the menu opened (pc-enhanced-menu-state: the game's Select opens the nap
  // window on release, unless Select + R3 opened this menu meanwhile)
  std::atomic<int> opens = 0;
  std::atomic<bool> minimap = true;  // the HUD's minimap (hud-map, pc-enhanced-minimap?)
  // Jak 3: the Hellcat parked in the desert (pc-enhanced-desert-hellcat?, enhanced-hellcat-update)
  std::atomic<bool> desert_hellcat = true;
  // Jak 3: the feet on slopes and steps (pc-enhanced-foot-ik?, enhanced-foot-ik in logic-target.gc):
  // the hips drop to the lower foot so the game's leg IK reaches the ground. JAK_ENHANCED_FOOT_IK=0|1
  // wins over the menu
  std::atomic<bool> foot_ik = true;
  // Jak 3: Catmull-Rom between animation keys (pc-enhanced-smooth-anim?, process-request! in
  // joint.gc); JAK_ENHANCED_SMOOTH_ANIM=0|1 wins over the menu
  std::atomic<bool> smooth_anim = true;
  // Jak II and 3: physical ragdolls (pc-enhanced-ragdoll?, engine/physics/enhanced-ragdoll.gc);
  // JAK_ENHANCED_RAGDOLL=0|1 wins over the menu
  std::atomic<bool> ragdoll = true;
  // Jak 3: the character drawn in Jak's place, an index in kEnhancedCharacterTable (enhanced-player.gc
  // asks JAK_ENHANCED_PLAYER_MENU for its name, live). New characters: an entry there and in
  // *enhanced-characters* (enhanced-player.gc).
  std::atomic<int> player = 0;
  std::atomic<int> fov = 100;        // the field of view in play, percent (pc-enhanced-fov)
  // the subtitles' size, percent of Enhanced's default (pc-enhanced-subtitle-size): 100 small,
  // 120 medium, 138 large (the PS2 size), 170 extra large
  std::atomic<int> subtitle_size = 100;
  // the minimap's size on screen, percent of the PS2's (pc-enhanced-minimap-size): smaller by default
  std::atomic<int> minimap_size = 70;
  // photo mode (F2, the menu's button; pc-enhanced-photo): asked for, and on in the game (held still,
  // a free camera, no HUD); entered_at: when it came on (the hint shows a few seconds)
  std::atomic<bool> photo = false;
  std::atomic<bool> photo_active = false;
  // the in-game editor (F4, EnhancedEditor): photo mode with the mouse's tools on it
  std::atomic<bool> editor = false;
  // a private level from scratch: the game's world neither drawn nor solid, no actors in it
  std::atomic<bool> blank_world = false;
  bool editing() const { return editor && photo_active; }
  // asked to leave it (F4, Start, the menu): it leaves at once when everything is saved, else asks
  std::atomic<bool> editor_leave = false;
  std::atomic<double> photo_entered_at = 0.0;
  // the Enhanced shortcuts on the keyboard, SDL keycodes (the menu's Controls, saved in
  // enhanced-settings.json): the menu (\ always works too), photo mode, the nap, the next game.
  // listening: the shortcut the next key press sets (-1 none)
  static constexpr int kShortcuts = 4;
  static constexpr u32 kDefaultKeys[kShortcuts] = {0x4000003au /* F1 */, 0x4000003cu /* F3 */,
                                                   'n', 0x40000042u /* F9 */};
  std::atomic<u32> keys[kShortcuts] = {kDefaultKeys[0], kDefaultKeys[1], kDefaultKeys[2],
                                       kDefaultKeys[3]};
  std::atomic<int> listening = -1;
  // the one-time hints already shown (bits, see pc-enhanced-hint-once), saved in
  // enhanced-settings.json; hints_dirty: shown since the last save
  std::atomic<int> hints_shown = 0;
  std::atomic<bool> hints_dirty = false;
  std::mutex mutex;
  int request = 0;
  std::string arg;
  void ask(int kind, const std::string& value) {
    std::lock_guard<std::mutex> lock(mutex);
    request = kind;
    arg = value;
  }
};
extern EnhancedMenu g_enhanced_menu;

// the in-game editor's camera moves, applied by the game's photo mode camera (pc-enhanced-editor-cam,
// on the game's thread): its position (4 floats) and rotation (4 rows of 4) changed in place
void enhanced_editor_camera(float* trans, float* rot);
// into the editor, or asked out of it (F4, the menu's button)
void enhanced_editor_toggle();
// the editor's ground probes (pc-enhanced-editor-probe, on the game's thread: things let fall onto
// the game's collision). Probe i: 0 past the last, 1 to probe (out: x y z where it starts and the
// length down, game units; id: its id), 2 already answered; then its answer by id: the share of the
// way down to the first hit (negative: none)
int enhanced_editor_probe(int i, float* out, int* id);
void enhanced_editor_probe_hit(int id, float u);
// the placed objects' collision (pc-enhanced-collide-fill, on the game's thread, as its collide cache
// fills): their triangles touching a box (min x y z _, max x y z _, game units) and, if seg isn't
// null, near a line (start x y z, its sphere's radius; the move x y z), written stride floats apart
// as three x y z 1 vertices, outward the way the game's are; how many, max at most
int enhanced_collide_tris(const float* box, const float* seg, float* out, int stride, int max);
// the placed objects' gameplay, once a frame (pc-enhanced-gameplay, the game's thread): in io[0..3]
// Jak's foot (game units) and w his state (+1 on the ground, +2 dead); out io[4..6] how far the
// platform he stands on moved him, io[8..10] where to put him (a teleport, back to a checkpoint).
// What happens: 0 nothing, 1 health, 2 dark eco, 3 light eco, 4 ammo, 6 put him at io[8..10]
int enhanced_gameplay(float* io);
// the editor's "Put Jak Here": where Jak goes (game units) once back in the game
void enhanced_put_jak(const float* pos);

// the terrain's pictures (custom_assets/<game>/scenery: rock_detail, ground_detail, sand_*.png):
// how much their repeats are broken up (0..1), and a count bumped when one is replaced (read again)
struct EnhancedTerrain {
  std::atomic<float> anti_tile = 0.7f;
  std::atomic<int> version = 0;
};
extern EnhancedTerrain g_enhanced_terrain;

// Jak 3's pause map (bigmap.gc): which world map is loaded (its index in WOMAP.STR) and where its
// image sits in the game's memory, set as the map draws (pc-enhanced-bigmap-image). The renderer
// works out which window of which map each 256 x 416 upload is, and draws it from the HD maps
// (bigmap_hd.py) instead
struct EnhancedBigmap {
  std::atomic<int> map{-1};
  std::atomic<u32> image{0};
};
extern EnhancedBigmap g_enhanced_bigmap;

// Explosions the game spawned (pc-enhanced-explosion, from explosion-init-by-other): world
// position and radius (game units), picked up by the post pass for a flash and a shockwave.
struct EnhancedExplosions {
  static constexpr int kMax = 16;
  // world position + radius, then (gun blasts) the direction it's fired + the kind (0: an
  // explosion, 1: the red gun's blast, 2: the red gun charging: sparks crackling on it, 3: its
  // charged shot)
  float pending[kMax][8];
  int count = 0;
  std::mutex mutex;
};
extern EnhancedExplosions g_enhanced_explosions;

// Jak's gun shots this frame (pc-enhanced-shot, the game's thread): where each one is, for the ribbons
// drawn behind them (EnhancedParticles). Kind: 1 red (the grenade), 2 blue, 3 yellow, 4 dark. id: the
// shot's process; below 0: it hit here (-1 the ground or a wall, -2 something that moves)
struct EnhancedShots {
  static constexpr int kMax = 48;
  struct Entry {
    float pos[3];
    int kind;
    int id;
  };
  Entry pending[kMax];
  int count = 0;
  std::mutex mutex;
};
extern EnhancedShots g_enhanced_shots;

// Lightning that strikes the ground in a thunderstorm: the post pass picks where (world, game
// units: around Jak, mostly far) and asks; the game (pc-enhanced-strike) finds the ground there,
// sets off an explosion that hurts what it touches and says where it hit (pc-enhanced-strike-hit),
// and the bolt is drawn down to that point
struct EnhancedStrike {
  std::mutex mutex;
  bool asked = false;
  float at[4] = {};  // where (y: Jak's height), w: the blast's radius
  bool hit = false;
  float hit_pos[3] = {};
};
extern EnhancedStrike g_enhanced_strike;

// The vehicles' headlights near the camera, sent by the game every frame (pc-enhanced-headlight):
// world position (game units), strength; the way they point (unit)
struct EnhancedHeadlights {
  static constexpr int kMax = 64;  // (16: a busy street has more within the game's 80 m, the rest was lost)
  float pending[kMax][8];
  int count = 0;
  std::mutex mutex;
};
extern EnhancedHeadlights g_enhanced_headlights;

// Enhanced: which levels the renderer has ready, by bsp name (published by Loader::publish_ready once a
// frame). loaded: the loader's stages are done (geometry, textures with their HD and PBR maps, the
// detailed scenery's meshes); fading: drawn lately and its load-in dither (bg.fade_in) not over yet
// (a level not drawn at all, behind a shut door, is not fading: it is shown whole as the door opens);
// placed_loading: placed objects' models still loading on a worker. pc-enhanced-level-ready reads it,
// so the game's load doors (com-airlock) open only once the level behind them is really in.
struct EnhancedLevelReady {
  std::mutex mutex;
  std::vector<std::string> loaded;
  std::vector<std::string> fading;
  std::atomic<int> placed_loading = 0;
  // levels a load door opened onto (pc-enhanced-level-whole): the door hid their loading, so they
  // are shown whole, without the load-in dither, when they start being drawn in the next 10 s
  std::vector<std::string> whole;
};
extern EnhancedLevelReady g_enhanced_level_ready;

// Enhanced: the fires and lamps the levels place (particle spawners: torches, braziers, barrel
// fires, gas lamps) near the camera this frame, world position (game units) and kind. Many of
// them make no glow the renderer could light from (a torch is just its flame), so they become
// lights of their own.
struct EnhancedFires {
  static constexpr int kMax = 96;
  // (HEARTH: Jak 1's cooking fires in the huts, lit from dusk to dawn only; GATE: its warp gates, too)
  enum Kind { FIRE = 0, LAMP = 1, BLUE = 2, CANDLE = 3, HEARTH = 4, GATE = 5 };
  float pending[kMax][3];
  int kind[kMax];
  int count = 0;
  std::mutex mutex;
};
extern EnhancedFires g_enhanced_fires;

// True between the two copies of the light effects (EnhancedPost::capture_fx, Jak 3: the sprite,
// particle and generic sprite buckets): the frame's alpha was cleared to 1 and now carries
// 1 - the coverage of blended dust and smoke, which the post keeps out of the day's boost for the
// light effects. Light that is added must leave that alpha alone: the game's additive blends
// replace it with the sprite's own alpha (GL_ONE, GL_ZERO), which read as dust wherever a shot, a
// flame or a thruster was fainter than fully opaque, and the boost dropped them by day.
// Additive draws in those buckets use (GL_ZERO, GL_ONE) for the alpha while g_enhanced_fx_add_keep
// is set (the mark is on; tuning.json "fx": {"add_keep": 0} for the old blends, to compare).
extern bool g_enhanced_fx_blend_mark;
extern bool g_enhanced_fx_add_keep;

// Is the Jak 2 plaza (Jak 3's custom level piazza) built? It's made from a Jak 2 disc by hand
// (local/blender/piazza_jak2.blend), so most installs don't have it: then no passages are cut
// into Haven and nothing tries to load it.
bool enhanced_has_piazza();
