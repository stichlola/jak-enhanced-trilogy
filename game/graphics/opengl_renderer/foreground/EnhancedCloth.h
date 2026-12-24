#pragma once

// Enhanced: Jak 3's simulated cloth (scarf, tunic, coat tails: prim strips drawn by Generic2) shaded as
// the merc bodies are. The game sends it colored per vertex, with no normals and no lights: the normals
// are rebuilt from the strips, the key light is the one Merc2 last drew the wearer with.

#include <vector>

#include "common/common_types.h"
#include "common/math/Vector.h"

struct EnhancedCharLight {
  math::Vector3f pos;      // world, about where the character stands
  math::Vector3f key_dir;  // world, toward the light
  math::Vector3f key_color;
  math::Vector3f ambient;
  bool dry;  // the rain skips it (Merc2's DRY: Jak piloting a hover vehicle), so its cloth too
};

// a character drawn this frame (Merc2; position and direction in the camera's axes)
void enhanced_char_light_add(u64 frame,
                             const math::Vector3f& view_pos,
                             const math::Vector3f& view_key_dir,
                             const math::Vector3f& key_color,
                             const math::Vector3f& ambient,
                             bool dry);
// the nearest one to a world position, in this frame or the last; null: none within 6 m
const EnhancedCharLight* enhanced_char_light_near(u64 frame, const math::Vector3f& pos);

// Smooth normals for triangle strips (UINT32_MAX restarts them) of vertices at `xyz` (stride in bytes),
// packed as GL_INT_2_10_10_10_REV into `packed` (same stride). Which side they're on is arbitrary but
// the same over a piece: the shader turns them toward the camera. Returns the vertices' center
math::Vector3f enhanced_strip_normals(const u32* indices,
                                      u32 count,
                                      const u8* xyz,
                                      u8* packed,
                                      size_t stride);
