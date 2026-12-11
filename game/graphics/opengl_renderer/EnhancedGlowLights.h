#pragma once

// Glow lights: surfaces painted as light (lava, eco, glowing crystals, lamp and neon textures) light
// what's around them. The levels' static geometry (tfrag and tie, world-space vertices kept on the
// CPU by the loader) is scanned once per level load for the draws whose texture is in a per-game
// table of glowing texture names; their triangles are gathered into cells a few meters wide, and
// each cell big enough becomes a point light above its surface, colored by the texture's bright
// texels. The composite's light list takes them as candidates like the lamps (same steady tracks:
// fade in/out, hysteresis), flagged so they light softly, cast no shadow and draw no halo.

#include <vector>

#include "common/common_types.h"

struct LevelData;

struct EnhancedGlowSource {
  float pos[3];     // world, game units (lifted off the surface)
  float color[3];   // hue at full value (max channel 1)
  float radius;     // game units
  float strength;   // light, before the settings
  u8 kind;          // the table entry's kind (EnhancedGlowKind)
};

enum EnhancedGlowKind : u8 { kGlowLava = 0, kGlowEco = 1, kGlowCrystal = 2, kGlowLamp = 3, kGlowNeon = 4 };

// The glowing surfaces of one level (game 0..2), built from its CPU-side geometry. With
// JAK_ENHANCED_GLOW_DUMP=1 every texture the level's tfrag and tie draw is logged first (name,
// triangles, bright color, share of near-white texels): finding the table's names.
std::vector<EnhancedGlowSource> enhanced_glow_scan(const LevelData* lev, int game);
