#pragma once

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

#include "common/log/log.h"

#include "game/graphics/opengl_renderer/BucketRenderer.h"
#include "game/graphics/opengl_renderer/loader/EnhancedDetail.h"
#include "game/graphics/opengl_renderer/loader/EnhancedPbr.h"
#include "game/graphics/opengl_renderer/loader/common.h"

// Enhanced: a material for each level texture, from its name: the post pass gives metal and glossy
// surfaces (glass, marble) reflections and a highlight. Written by the background shaders in
// the normal target's alpha (2 bits): 1 plain, 2/3 metal, 1/3 glossy, 0 no normal; sand is plain
// with its normal written 0.9 long (the composite draws the wind's ripples on it), rock 0.75 (a
// tiling rock picture laid over it), rocky ground 0.6 (rock, and darker: the game paints it as pale
// as the sand). The rougher classes stay what they were to everything else: a normal 0.995 or 0.99
// long, above the 0.985 the composite's plain-scenery tests use, 10 bits tell them apart (a length
// is off by 0.0017 at most, the msaa's averaged edges aside): in the plain alpha wood 0.995 (no
// wet sheen), walls 0.99 (little; here they also tell the background shaders what may take the
// relief); in the metal alpha rusty 0.995 (no reflection, a dull wide sheen), painted 0.99 (a coat
// over its color); in the glossy alpha tile 0.995 (softer than glass).
enum EnhancedMaterial : u8 {
  kPlain = 0,
  kMetal = 1,
  kGlossy = 2,
  kSand = 3,
  kRock = 4,
  kGround = 5,
  kWall = 6,
  kWood = 7,
  kRustyMetal = 8,
  kPaintedMetal = 9,
  kTile = 10,
  kWindow = 11,  // glossy, 0.99 long: a window pane (the composite lights some of them at night)
  kLamp = 12,    // plain, 0.2 long: a lamp, a lit sign (the composite lights them at night)
  kFacade = 13,  // plain, 0.1 long: a far building's low-res wall (the composite lights windows on it at night)
  kEnhMaterialCount = 14
};
constexpr u8 kEnhMaterialMask = 0x0f;
constexpr u8 kEnhMatHoles = 0x10;  // the texture has see-through texels (the level's list only)
constexpr u8 kEnhMatRepeatU = 0x20;  // a wall's texture repeats across the polygons, in u
constexpr u8 kEnhMatRepeatV = 0x40;  // and in v

// Enhanced: the settings (EnhancedPost's) for the background draws: the relief, and whether walls
// that repeat break their repeats up
extern float g_enhanced_parallax;
extern bool g_enhanced_wall_notile;

// which walls' textures really repeat, per axis, from the uvs of the level's nearest geometry: most
// of a repeated wall's vertices fall outside 0..1. A picture laid once (a trim, a band with a
// designed top and bottom) mustn't be moved around: in the axes where it stays within one tile, it
// isn't
template <typename Draws, typename Unpacked>
inline void enhanced_find_repeats(const Draws& draws, const Unpacked& unpacked, std::vector<u8>& m) {
  constexpr u8 both = kEnhMatRepeatU | kEnhMatRepeatV;
  for (size_t d = 0; d < draws.size(); d++) {
    const int tex = draws[d].tree_tex_id;
    if (tex < 0 || tex >= (int)m.size() || (m[tex] & kEnhMaterialMask) != kWall || (m[tex] & both) == both) {
      continue;
    }
    const size_t first = draws[d].unpacked.idx_of_first_idx_in_full_buffer;
    const size_t end = d + 1 < draws.size() ? draws[d + 1].unpacked.idx_of_first_idx_in_full_buffer
                                            : unpacked.indices.size();
    for (size_t i = first; i < end; i++) {
      const u32 vi = unpacked.indices[i];
      if (vi >= unpacked.vertices.size()) {
        continue;  // (a strip's restart)
      }
      const auto& v = unpacked.vertices[vi];
      if (v.s < -0.02f || v.s > 1.02f) {
        m[tex] |= kEnhMatRepeatU;
      }
      if (v.t < -0.02f || v.t > 1.02f) {
        m[tex] |= kEnhMatRepeatV;
      }
    }
  }
}

inline u8 enhanced_material(std::string name) {
  std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
  auto has = [&](std::initializer_list<const char*> words) {
    for (auto w : words) {
      if (name.find(w) != std::string::npos) {
        return true;
      }
    }
    return false;
  };
  // test switch: JAK_ENHANCED_ROCK_TEX=<a,b,...> takes textures whose names contain one of those
  // as rock
  if (const char* extra = std::getenv("JAK_ENHANCED_ROCK_TEX")) {
    std::string list = std::string(extra) + ",";
    for (size_t at = 0, end; (end = list.find(',', at)) != std::string::npos; at = end + 1) {
      if (end > at && name.find(list.substr(at, end - at)) != std::string::npos) {
        return kRock;
      }
    }
  }
  // ("environment" holds "iron": the sky's and sea's environment maps aren't metal)
  for (size_t at; (at = name.find("environment")) != std::string::npos;) {
    name.replace(at, 11, "env");
  }
  // far buildings' low-res walls (Haven's skyline across the harbour, the slums from afar): their
  // windows are a few painted texels, a flat dark silhouette at night. Not the Metal Head city's
  // (mhcity), the fortress, roofs, ground or the glowing towers
  if (has({"city-lowres-ctygen-build", "city-lowres-ctygen-side", "city-lowres-ctygen-stripe",
           "city-lowres-ind-wall", "city-lowres-newslums-stripe", "ctyslumc-wall-low", "lowres-ctyslum-wall"})) {
    return kFacade;
  }
  // lamps and lit signs (Haven's city-bluelight, ctyslumc-light-blue, citywide-stadium-lightbank, the
  // Hip Hog's hiphog-exterior-*-on neons): their picture is the light. Not a lamp's post or pole, a
  // highlight, a search light's environment map, a beam or a fade
  {
    std::string base = name;
    while (!base.empty() && base.back() >= '0' && base.back() <= '9') {
      base.pop_back();
    }
    auto ends = [&](const char* w) {
      size_t n = std::char_traits<char>::length(w);
      return base.size() >= n && base.compare(base.size() - n, n, w) == 0;
    };
    const bool not_lamp = has({"post", "pole", "stand", "base", "env", "shadow", "beam", "shaft", "fade",
                               "highlit", "highlight", "search", "spot", "sky", "sun", "moon", "flash",
                               "lightning", "dark", "off"});
    if (!not_lamp && (has({"lamp", "neon", "lantern", "bulb", "litup", "lightbank", "light-blue", "light-red",
                           "light-green", "light-yellow", "light-orange", "light-white"}) ||
                      ends("light") || ends("light-") || ends("-on"))) {
      return kLamp;
    }
  }
  // the ground's sand (not sandstone, not a sandbag, not Misty Island's quicksand: mud);
  // Sandover's beaches (bch-beach-01, vil-beach-01path, vil1-medres-beach: not its rocks and grass)
  if ((has({"sand"}) && !has({"stone", "bag", "rock", "wall", "brick", "quick"})) ||
      (has({"beach"}) && !has({"rock", "grass", "shrub", "plant", "leaf"}))) {
    return kSand;
  }
  // the desert's cracked rocky ground (its slopes)
  if (has({"wascity-ground"})) {
    return kGround;
  }
  // bare rock: cliffs, mountains, boulders (not rock-shrub plants)
  if (has({"cliff", "mount", "rock", "boulder", "sandstone"}) && !has({"shrub", "grass", "metal", "rust"})) {
    return kRock;
  }
  // and the rock named otherwise: the mines' and caves' walls, the nest's cave, the forest's and
  // the rubble's stones, the far hills and peaks seen from Haven (Jak 3); the caves of Volcanic
  // Crater, the drill platform, the atoll and the hilltops behind it (Jak 1 and 2)
  if (has({"minb-stone", "minc-stone", "comb-stone", "cav-stone", "rostone", "fora-stone-",
           "rub-stone-", "stalag", "cave-wall", "cave-sides", "cave-plain", "cave-carved",
           "background-peaks", "background-hills", "crater-rim", "cavewall", "cv-wall-", "dig-cave-broken",
           "dig-cave-floor", "cpad-stone", "cpad-cave-floor", "boss-stone", "cboss-lowres-stone",
           "atoll-r-stone", "background-hilltops", "nest-stonewall"}) &&
      !has({"brick", "tile", "shrub"})) {
    return kRock;
  }
  if (has({"wood", "plank", "timber", "bark"}) && !has({"metal"})) {
    return kWood;
  }
  // (thrusters, frustums and crusts aren't rusty)
  if (has({"rust"}) && !has({"thrust", "frust", "crust", "trust"})) {
    return kRustyMetal;
  }
  // (roof tiles are fired clay: a rough wall; the sages' tiles glow)
  if (has({"tile"}) && !has({"projectile", "lightning", "sage", "glow"})) {
    return has({"roof"}) ? kWall : kTile;
  }
  // brick, masonry, stone: the walls and floors the relief suits (bars, lamps, grilles and glass set
  // in a wall aren't: their brightness isn't their shape); walls of a named metal are metal, below
  if (has({"brick", "stone", "wall", "cobble", "masonry", "concrete", "stucco"}) &&
      !has({"metal", "steel", "rust", "grill", "glass", "glow", "vent", "lamp", "light", "pipe", "door",
            "window", "sign", "decal", "stain", "screen", "shrub", "grass", "marble", "crystal", "shiny",
            "tech", "canister", "tentacle", "scaffold", "train", "frame", "env"})) {
    return kWall;
  }
  // rusty, old or dirty: rough, whatever it's made of
  if (has({"rust", "old", "dirt", "grime", "moss", "mud", "sand", "rock", "wood", "cloth"})) {
    return kPlain;
  }
  // (window panes: glossy, and told apart for the night's lit windows)
  // (not Spargus' wascity-stain-window-01: streaks under a window, lit warm at night it was a pane)
  if (has({"window"}) && !has({"frame", "sill", "stain"})) {
    return kWindow;
  }
  if (has({"glass", "marble", "wet", "puddle", "shiny", "polish", "crystal", "gem", "jewel"})) {
    return kGlossy;
  }
  if (has({"metal", "steel", "pipe", "chrome", "iron", "grate", "gold", "copper", "brass", "bolt",
           "rivet", "silver", "alum", "tank"})) {
    return has({"paint", "-red", "_red", "redmetal", "blue", "yellow", "orange", "green", "white"}) ? kPaintedMetal
                                                                                                     : kMetal;
  }
  return kPlain;
}

// Enhanced: the characters' parts, from their textures' names (merc2.frag's enh_mat). A name not
// recognized stays kCharDefault: exactly the look it had. They are read whole words where a short
// word hides in longer ones: "arm" in "armor", "ear" in "gear", "hair" in "chair", "face" in
// "surface", "fur" in "furnace", "eye" in "faceyellow".
enum EnhancedCharMaterial : u8 {
  kCharDefault = 0,
  kCharSkin = 1,
  kCharHair = 2,
  kCharMetal = 3,
  kCharLeather = 4,
  kCharCloth = 5,
  kCharFur = 6,
  kCharEye = 7,
  kCharLens = 8,
  kCharLamp = 9,  // a prop's lamp or lit sign (enhanced_material's kLamp): merc2.frag writes it 0.2 long
  kCharSleeve = 10,  // skin with blue fabric painted beside it (Jak's arm): skin to merc2.frag, and enh_sleeve
  kCharLava = 11     // lava drawn as a model (Jak 1): kCharDefault to merc2.frag, and enh_lava (0.48 long)
};

inline u8 enhanced_char_material(std::string name) {
  std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
  auto has = [&](std::initializer_list<const char*> words) {
    for (auto w : words) {
      if (name.find(w) != std::string::npos) {
        return true;
      }
    }
    return false;
  };
  // whole words, between the name's dashes and digits ("jakc-arm-norm", "grunt-skin-01")
  std::vector<std::string> tokens(1);
  for (char c : name) {
    if (c >= 'a' && c <= 'z') {
      tokens.back().push_back(c);
    } else if (!tokens.back().empty()) {
      tokens.emplace_back();
    }
  }
  auto word = [&](std::initializer_list<const char*> words) {
    for (auto w : words) {
      if (std::find(tokens.begin(), tokens.end(), w) != tokens.end()) {
        return true;
      }
    }
    return false;
  };
  // a prop's lamps and lit signs (the Hip Hog's neons): as the levels' (the composite lights them at night)
  if (enhanced_material(name) == kLamp) {
    return kCharLamp;
  }
  // Jak 1's lava, drawn as models: the lakes of Volcanic Crater, the Mountain Pass and the Lava Tube, its
  // falls and flows, a spout's drip, and the fire in Klaww's boulders. By name: by color they are Daxter's
  // fur, the Precursor orbs, the zoomer and the TNT barrels too ("lava-" alone is the Lava Tube's prefix)
  for (const char* lava : {"vil3-lava-floor", "ogr-coal", "lava-flow-01", "lava-flow-base", "lava-thicklava",
                           "lava-floor", "ogre-boulderfire"}) {
    if (name == lava) {
      return kCharLava;
    }
  }
  // bare skin and blue fabric in one picture: Jak's and Torn's sleeves, a wastelander's headscarf, a
  // marauder's glove. By name: Dark Jak's skin, the metal heads' and the blue creatures' are as blue
  if (name == "jakc-arm" || name == "torn-armlft" || name == "wstlander-02-head" ||
      name == "marauder-hand-blue") {
    return kCharSleeve;
  }
  // reflections and animation targets are no surface of their own
  if (has({"environment", "envmap", "reflection", "-dest", "shadow", "glow"})) {
    return kCharDefault;
  }
  const bool daxter = has({"daxter", "mechdax"}) || word({"sk", "pecker"});

  // the eyes, and what's around them
  if (has({"eye"}) && !has({"eyell"})) {
    if (has({"brow"})) {
      return kCharHair;
    }
    if (has({"lid"})) {
      return has({"metal"}) ? kCharMetal : daxter ? kCharFur : kCharSkin;
    }
    return has({"light", "ring", "let"}) ? kCharDefault : kCharEye;
  }
  if (has({"lens", "glass"})) {
    return kCharLens;
  }
  if (has({"teeth", "tooth", "tongue", "gem", "crystal"})) {
    return kCharDefault;
  }

  // Daxter is all fur but for what he wears
  if (has({"daxter"})) {
    if (has({"bolt"})) {
      return kCharMetal;
    }
    if (has({"goggle", "helmet", "strap", "belt", "glove"})) {
      return kCharLeather;
    }
    if (has({"pants"})) {
      return kCharCloth;
    }
    return kCharFur;
  }
  if (has({"fur", "wool", "plume"}) && !has({"furn"})) {
    return kCharFur;
  }
  if (has({"hair", "beard", "mustache", "moustache", "ponytail"}) && !has({"chair"})) {
    return kCharHair;
  }
  if (has({"skin", "flesh"}) && !has({"door"})) {
    return kCharSkin;
  }

  // straps and leather first: "jakc-chestplate-straps" isn't the plate
  if (has({"leather", "strap", "lthr"})) {
    return kCharLeather;
  }
  if ((has({"metal", "steel", "chrome", "armor", "armour", "buckle", "rivet", "brass", "copper", "bronze",
            "silver", "shield", "wristguard", "kneeguard", "helmet", "headgear", "sword", "gunbarrel", "guntube",
            "gunhandle", "gunbolt", "pipe", "chain"}) &&
       !has({"rust", "rubber"})) ||
      word({"iron", "gold", "gun", "bolt", "bolts", "blade", "clip", "clips"}) ||
      (has({"plate"}) && !has({"template"}))) {
    return kCharMetal;
  }
  if (has({"belt", "pouch", "glove", "shoe", "boot", "holster", "wristband", "sandal", "harness", "flap", "goggle"}) ||
      word({"horn", "spat", "lightbrownspat"})) {
    return kCharLeather;
  }
  if (has({"cloth", "cotton", "suede", "cloak", "scarf", "pants", "skirt", "wrap", "shirt", "sleeve",
           "jacket", "tunic", "waistband", "legg", "fabric", "towel", "bandana", "jeans", "vest", "coat",
           "underwear", "undergarment", "diaper", "corset", "headband", "pantleg", "inseam"}) ||
      word({"rag", "robe", "cape", "hood", "sash", "sock"})) {
    return kCharCloth;
  }
  // bare skin (a face on a door or a nose on a ship isn't)
  if (word({"face", "facelft", "facert", "faceleft", "faceright", "arm", "forearm", "armlft", "finger", "fingers",
            "fingertop", "fingerbottom", "hand", "handback", "handpalm", "handtop", "handbottom", "head", "neck",
            "nose", "ear", "ears", "lip", "lips", "leg", "legs", "foot", "feet", "toe", "belly", "chest", "thigh",
            "thighs"}) &&
      !has({"door", "panel", "cube", "wheel", "gate", "vehicle", "bot-", "robo", "mech", "turret", "ship", "saw",
            "missle", "catapult", "wood", "idol", "pipe"})) {
    return kCharSkin;
  }
  return kCharDefault;
}

// the level's character materials by texture index (computed on first use)
inline const std::vector<u8>& enhanced_level_char_materials(const LevelData* lev) {
  auto& m = lev->enh_char_materials;
  if (m.size() != lev->level->textures.size()) {
    m.clear();
    for (const auto& tex : lev->level->textures) {
      m.push_back(enhanced_char_material(tex.debug_name));
    }
  }
  return m;
}

// the level's materials by texture index (computed on first use)
inline const std::vector<u8>& enhanced_level_materials(const LevelData* lev) {
  auto& m = lev->enh_materials;
  if (m.size() != lev->level->textures.size()) {
    m.clear();
    int count[kEnhMaterialCount] = {};
    // (JAK_ENHANCED_MATERIAL_NAMES=1: each texture's name and material in the log)
    static const bool names = std::getenv("JAK_ENHANCED_MATERIAL_NAMES") != nullptr;
    // (Haven's far city (ctywide, the skyline across the harbour, Jak 3): its plain walls and panels
    // are far buildings' too (citywide-wall-*, fac-lo-*-panel): no windows of their own to light)
    const bool wide = lev->level->level_name.rfind("ctywide", 0) == 0;
    for (const auto& tex : lev->level->textures) {
      u8 mat = enhanced_material(tex.debug_name);
      if (wide && (mat == kWall || mat == kPlain)) {
        std::string n = tex.debug_name;
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return std::tolower(c); });
        bool skip = false;
        for (const char* w : {"roof", "crate", "pillar", "step", "black", "palace", "palshaft", "background",
                              "can-", "exhaust", "ox-met", "fort", "frame", "grill", "door", "top-", "base",
                              "support", "consite", "strp", "dirtywood", "awning", "bill", "mhcity", "tile"}) {
          skip = skip || n.find(w) != std::string::npos;
        }
        if (!skip) {
          mat = kFacade;
        }
      }
      count[mat]++;
      if (names) {
        lg::info("[enhanced] material {} {}: {}", lev->level->level_name, tex.debug_name, mat);
      }
      // (a cutout's holes: the game tests alpha on most opaque draws too, the test alone doesn't
      // tell. Only where it matters; alpha is PS2's, 0x80 = opaque, the draws cut at 0x26)
      if (mat == kRock || mat == kWall) {
        bool holes = tex.data.empty();
        for (u32 px : tex.data) {
          if ((px >> 24) < 0x40) {
            holes = true;
            break;
          }
        }
        mat |= holes ? kEnhMatHoles : 0;
      }
      m.push_back(mat);
    }
    for (const auto& tree : lev->level->tfrag_trees[0]) {
      enhanced_find_repeats(tree.draws, tree.unpacked, m);
    }
    for (const auto& tree : lev->level->tie_trees[0]) {
      enhanced_find_repeats(tree.static_draws, tree.unpacked, m);
    }
    // the detail materials (EnhancedDetail.h) by texture name and class
    auto& det = lev->enh_detail;
    det.assign(m.size(), 0);
    int n_detail = 0;
    for (size_t i = 0; i < m.size(); i++) {
      det[i] = enhanced_detail_for_texture(lev->level->textures[i].debug_name, m[i]);
      n_detail += det[i] ? 1 : 0;
      if (names && det[i]) {
        lg::info("[enhanced] detail {} {}: {}", lev->level->level_name, lev->level->textures[i].debug_name, det[i]);
      }
    }
    if (n_detail) {
      lg::info("[enhanced] detail materials {}: {} textures", lev->level->level_name, n_detail);
    }
    // (in the log: a level whose rock or sand isn't named so misses the sun on the rock, the
    // sand's ripples and grade)
    lg::info(
        "[enhanced] materials {}: {} rock, {} rocky ground, {} sand, {} metal, {} rusty, {} painted, "
        "{} glossy, {} window, {} lamp, {} facade, {} tile, {} wall, {} wood, {} plain",
        lev->level->level_name, count[kRock], count[kGround], count[kSand], count[kMetal],
        count[kRustyMetal], count[kPaintedMetal], count[kGlossy], count[kWindow], count[kLamp], count[kFacade],
        count[kTile], count[kWall], count[kWood], count[kPlain]);
  }
  return m;
}

// the draw's material for the background shaders (enh_material uniform)
inline void enhanced_set_material(SharedRenderState* render_state,
                                  ShaderId shader,
                                  const std::vector<u8>* materials,
                                  int tex,
                                  const DrawMode& mode,
                                  const std::vector<GLuint>* pbr = nullptr,
                                  const std::vector<u8>* detail = nullptr) {
  GLuint program = render_state->shaders[shader].id();
  static GLuint cached_program[2] = {0, 0};
  static GLint cached_loc[2] = {-1, -1};
  static GLint cached_parallax[2] = {-1, -1};
  static GLint cached_notile[2] = {-1, -1};
  int slot = shader == ShaderId::TFRAG3 ? 0 : 1;
  if (cached_program[slot] != program) {
    cached_program[slot] = program;
    cached_loc[slot] = glGetUniformLocation(program, "enh_material");
    cached_parallax[slot] = glGetUniformLocation(program, "enh_parallax");
    cached_notile[slot] = glGetUniformLocation(program, "enh_notile");
  }
  u8 m = materials && tex >= 0 && tex < (int)materials->size() ? (*materials)[tex] : kPlain;
  u8 kind = m & kEnhMaterialMask;
  // (lamps: Jak 3 only until tried in the others)
  if ((kind == kLamp || kind == kFacade) && render_state->version != GameVersion::Jak3) {
    kind = kPlain;
  }
  glUniform1i(cached_loc[slot], kind);
  // the relief (tfrag3.frag): solid rock and walls drawn plainly; Jak 3 only until tried in the others
  // (the rock's a blur stretched over whole cliffs: its shapes are big, it takes twice the height)
  float relief = 0.f;
  float notile_u = 0.f, notile_v = 0.f;
  // (Jak 2 and 3's solid ties have blending on with a mode that doesn't blend: as setup_opengl_from_draw_mode)
  const bool blended = mode.get_ab_enable() && mode.get_alpha_blend() != DrawMode::AlphaBlend::DISABLED &&
                       mode.get_alpha_blend() != DrawMode::AlphaBlend::SRC_SRC_SRC_SRC;
  if (render_state->version == GameVersion::Jak3 && !(m & kEnhMatHoles) && !blended && !mode.get_decal()) {
    relief = kind == kRock ? 0.1f : (kind == kWall ? 0.05f : 0.f);
    // (the per-material switch of the anti-tile sampling: walls; a clamped axis can't wrap)
    if (kind == kWall && g_enhanced_wall_notile) {
      notile_u = (m & kEnhMatRepeatU) && !mode.get_clamp_s_enable() ? 1.f : 0.f;
      notile_v = (m & kEnhMatRepeatV) && !mode.get_clamp_t_enable() ? 1.f : 0.f;
    }
  }
  glUniform1f(cached_parallax[slot], relief * 4096.f * g_enhanced_parallax);
  glUniform2f(cached_notile[slot], notile_u, notile_v);
  // sand painted over the ground (a blended draw: the desert's flat rock slabs have their rims
  // covered by it, sand in the game's picture) writes the normal target too, by its coverage, rgb
  // only: the tag under it goes from the rock's toward the sand's, so the composite grades those
  // pixels as sand instead of lifting them as rock (pale rims). tfrag3.frag's enh_blended: 1 = it
  // puts its coverage in the normal's alpha (tune_sand_cover 0 there: 0, nothing changes)
  static GLint cached_blended[2] = {-1, -1};
  static GLuint cached_blended_program[2] = {0, 0};
  if (cached_blended_program[slot] != program) {
    cached_blended_program[slot] = program;
    cached_blended[slot] = glGetUniformLocation(program, "enh_blended");
  }
  if (cached_blended[slot] >= 0) {
    const bool cover = blended && kind == kSand && render_state->version == GameVersion::Jak3 &&
                       mode.get_zt_enable();
    glUniform1i(cached_blended[slot], blended ? (cover ? 2 : 1) : 0);
    if (cover) {
      glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
      glBlendFunci(1, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }
  }
  // true PBR (EnhancedPbr.h): the texture's normal and roughness map on unit 11 (tfrag3.frag's tex_T11)
  static GLint cached_pbr[2] = {-1, -1};
  static GLuint cached_pbr_program[2] = {0, 0};
  if (cached_pbr_program[slot] != program) {
    cached_pbr_program[slot] = program;
    cached_pbr[slot] = glGetUniformLocation(program, "enh_pbr");
  }
  if (cached_pbr[slot] >= 0) {
    const GLuint map = g_enhanced_pbr && pbr && tex >= 0 && tex < (int)pbr->size() ? (*pbr)[tex] : 0;
    glUniform1i(cached_pbr[slot], map ? 1 : 0);
    if (map) {
      glActiveTexture(GL_TEXTURE11);
      glBindTexture(GL_TEXTURE_2D, map);
      glActiveTexture(GL_TEXTURE0);
    }
  }
  // the detail material (EnhancedDetail.h) on unit 12 (tfrag3.frag's tex_T12); never on a cutout,
  // a blended draw or a decal
  static GLint cached_det[2][2] = {{-1, -1}, {-1, -1}};
  static GLuint cached_det_program[2] = {0, 0};
  if (cached_det_program[slot] != program) {
    cached_det_program[slot] = program;
    cached_det[slot][0] = glGetUniformLocation(program, "enh_detail");
    cached_det[slot][1] = glGetUniformLocation(program, "enh_detail_k");
    const GLint t12 = glGetUniformLocation(program, "tex_T12");
    if (t12 >= 0) {
      glUniform1i(t12, 12);
    }
  }
  if (cached_det[slot][0] >= 0) {
    const u8 id = detail && tex >= 0 && tex < (int)detail->size() && !(m & kEnhMatHoles) && !blended &&
                          !mode.get_decal()
                      ? (*detail)[tex]
                      : 0;
    enhanced_detail_bind(cached_det[slot][0], cached_det[slot][1], 12, id);
  }
}
