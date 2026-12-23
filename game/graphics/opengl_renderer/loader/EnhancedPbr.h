#pragma once

// Enhanced: true PBR's companion maps (scripts/enhanced/pbr_maps.py): per HD texture, a map at half its
// size with the tangent-space normal (R, G) and a roughness offset (B, 0.5 = the material class's own).
// Read on the loader thread with the level, put on the GPU with its textures, bound per draw on
// texture unit 11 (tfrag3.frag) or 1 (merc2.frag). None without HD textures.

#include <vector>

#include "common/common_types.h"
#include "common/custom_data/Tfrag3Data.h"
#include "common/versions/versions.h"

#include "game/graphics/opengl_renderer/loader/common.h"

// the switch (JAK_ENHANCED_PBR=0, menu "True PBR"); the maps stay loaded either way
extern bool g_enhanced_pbr;

// the maps of a level's textures, from disk (any thread); empty entries where there are none
std::vector<EnhPbrPixels> enhanced_pbr_read(const tfrag3::Level& level);

// the next texture's map on the GPU (after its texture: lev.enh_pbr follows lev.textures). Returns the
// bytes uploaded
int enhanced_pbr_upload_next(LevelData& lev);

// a level texture's map and character material by its GL name, for the renderers that draw from VRAM
// addresses (Generic2: Jak 3's cloth); null for a texture that isn't a level's
struct EnhancedTexPbr {
  GLuint map = 0;
  u8 char_mat = 0;  // EnhancedCharMaterial
};
const EnhancedTexPbr* enhanced_pbr_of(GLuint tex);
// the level's textures are going away
void enhanced_pbr_forget(const LevelData& lev);

// the map of an animated texture slot that is a character's part (Jak's face, hair and arms, blended
// toward Dark Jak's every frame: they aren't level textures), by the slot's name; 0: none
GLuint enhanced_pbr_anim_slot(int slot);
// reads them all, with the common level: not at the first draw, which has its texture bound already
// (the upload unbinds it) and shouldn't wait for the disk
void enhanced_pbr_load_anim_slots(GameVersion version);

// every map read for the level on the GPU at once (the common level, loaded before play)
void enhanced_pbr_upload_all(LevelData& lev);
