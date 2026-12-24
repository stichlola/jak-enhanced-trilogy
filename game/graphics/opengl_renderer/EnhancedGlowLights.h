#pragma once

// Glow lights: surfaces painted as light (lava, eco, glowing crystals, lamp and neon textures) light
// what's around them. The levels' static geometry (tfrag and tie, world-space vertices kept on the
// CPU by the loader) is scanned once per level load for the draws whose texture is in a per-game
// table of glowing texture names; their triangles are gathered into cells a few meters wide, and
// each cell big enough becomes a point light above its surface, colored by the texture's bright
// texels. The composite's light list takes them as candidates like the lamps (same steady tracks:
// fade in/out, hysteresis), flagged so they light softly, cast no shadow and draw no halo.

#include <string>
#include <vector>

#include "common/common_types.h"

struct LevelData;

struct EnhancedGlowSource {
  float pos[3];     // world, game units (lifted off the surface)
  float color[3];   // hue at full value (max channel 1)
  float radius;     // game units
  float strength;   // light, before the settings
  u8 kind;          // the table entry's kind (EnhancedGlowKind)
  bool night_only;  // no light at all in full daylight (Jak II's street lamps)
  // Jak 1's lanterns: by day the glass's faint light as the other lamp textures', from dusk to dawn
  // one real lamp at its middle in its place (a halo, shadows, its light on the water)
  enum Part : u8 { kAlways, kDay, kLantern } part = kAlways;
};

enum EnhancedGlowKind : u8 { kGlowLava = 0, kGlowEco = 1, kGlowCrystal = 2, kGlowLamp = 3, kGlowNeon = 4 };

// The glowing surfaces of one level (game 0..2), built from its CPU-side geometry. With
// JAK_ENHANCED_GLOW_DUMP=1 every texture the level's tfrag and tie draw is logged first (name,
// triangles, bright color, share of near-white texels): finding the table's names.
std::vector<EnhancedGlowSource> enhanced_glow_scan(const LevelData* lev, int game);

// The signs. Haven's (the slums' posters and shop signs, the Baron's neon face, the Hip Hog's front; in
// Jak II also the market's shop neons, the billboards, the Praxis sign and the news tickers)
// are neither level geometry nor actors: flat turned sprites, a particle group each, of the pictures
// in the "<level>-sprite" pages. The scan above keeps the glowing ones' color by name; the sprite
// renderer hands over the quads it draws of them (enhanced_glow_sign_add), and once a frame they
// become a few steady lights (enhanced_glow_signs): merged by place (both faces of a sign, the neon's
// tubes), kept where they were first seen, held while the sign is off screen (the game doesn't draw
// it then), gone when it is in view and not drawn.
struct EnhancedSignPicture {
  float color[3];  // hue at full value
  float level;     // how much of it glows, 0..1
  float cover;     // how much of its quad it fills, 0..1 (a poster all of it, a neon's tubes a third)
};

// The glowing picture of this texture ("page/name"), null when it's not one.
const EnhancedSignPicture* enhanced_glow_sign_picture(const std::string& page_name);
// Goes up when the levels (and so the pictures and their textures) change: ask again.
u32& enhanced_glow_sign_generation();

// One quad of a sign: its middle (world), its sides (world, game units) and the sprite's color
// (0.5 = full, alpha too).
void enhanced_glow_sign_add(const EnhancedSignPicture& pic,
                            const float* pos,
                            const float* side_x,
                            const float* side_y,
                            const float* rgba);

struct EnhancedSignLight {
  float pos[3];
  float color[3];  // hue x strength
  float radius;
  double seen;  // when last drawn (s)
};

// A poster's quad as drawn (world, game units). The composite keeps the glow lights off its picture:
// it glows itself, and a light of one hue over it tinted the whole picture (a blue poster yellow under
// its own light). A sprite has no normal or depth of its own to tell its pixels by, so the quad goes
// to the composite (in the lights' uniform block, a mask of the quads in the light tiles). Not the
// neons: thin tubes, lit in their own hue.
struct EnhancedSignQuad {
  float pos[3];
  float half_x[3];
  float half_y[3];
  float keep;  // how much of the glow lights it keeps out, 0..1 (the sprite's alpha)
};
// The quads gathered by the last enhanced_glow_signs.
const std::vector<EnhancedSignQuad>& enhanced_glow_sign_quads();

// The signs' lights now, from the quads added since the last call. in_view(pos): well inside the
// picture, where the game draws a sign that is lit.
template <typename InView>
const std::vector<EnhancedSignLight>& enhanced_glow_signs(double time, InView&& in_view);

// (the steps of it: gather the frame's quads, then drop the ones put out)
std::vector<EnhancedSignLight>& enhanced_glow_signs_gather(double time);

template <typename InView>
const std::vector<EnhancedSignLight>& enhanced_glow_signs(double time, InView&& in_view) {
  auto& lights = enhanced_glow_signs_gather(time);
  for (size_t i = 0; i < lights.size();) {
    const double unseen = time - lights[i].seen;
    if (unseen < 0.0 || unseen > 120.0 || (unseen > 0.3 && in_view(lights[i].pos))) {
      lights[i] = lights.back();
      lights.pop_back();
    } else {
      i++;
    }
  }
  return lights;
}
