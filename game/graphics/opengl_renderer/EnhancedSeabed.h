#pragma once

#include "common/common_types.h"

#include "third-party/glad/include/glad/glad.h"

/*!
 * Enhanced: the sea bed under the whole sea (Jak 1). The game draws its mid ocean as an opaque plane
 * before the levels, so past the near ocean's cells (~24 m) nothing under the water is ever drawn: the
 * sea cut the sand along the ground's straight triangle edges. The levels' ground under the sea is drawn
 * once more, alone, into a target of its own (clipped just above the sea), and the shallows are blended
 * from it by the water's depth, near and far alike (EnhancedPost::draw_shallows).
 */
struct EnhancedSeabed {
  GLuint fbo = 0, color = 0, depth = 0;
  int w = 0, h = 0;
  bool active = false;  // this frame's levels draw into it
  bool drawn = false;   // something is in it
  bool shown = false;   // this frame's shallows were drawn from it: what comes later may use it too
};
extern EnhancedSeabed g_enhanced_seabed;

// before the levels (after the mid ocean): cleared
void enhanced_seabed_start(int w, int h);
// around a ground tree's second draw, its shader set up; false: not wanted
bool enhanced_seabed_begin(GLuint program);
void enhanced_seabed_end(GLuint program);
// the near ocean's program (ocean_common, active): on: none of it over ground above the sea; off: as the game
void enhanced_seabed_mask(GLuint program, bool on);
// the same uniforms for a program drawn after the shallows (the sprites), the depth on a texture unit
void enhanced_seabed_uniforms(GLuint program, bool on, int unit);
