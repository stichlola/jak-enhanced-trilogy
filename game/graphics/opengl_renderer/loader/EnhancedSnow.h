#pragma once

#include <memory>
#include <vector>

#include "common/common_types.h"

#include "game/graphics/opengl_renderer/background/background_common.h"

struct EnhancedRtLevel;

// Enhanced: snow with a thickness. The topmost surface of the levels around the camera (their ray
// tracing hierarchies' triangles, seen from straight above) is kept as two grids of heights, fine near
// and coarse far, with how much snow each cell holds: none on steep ground, thinning out toward
// ledges, none under roofs (the roof is what's on top). A grid of triangles is drawn over it, and
// whoever walks through presses it down in a map of trails, filled again by new snow.

// the depths the menu offers, m at full cover (0: only the white coat of the composite)
constexpr float kSnowDepths[] = {0.f, 0.06f, 0.22f, 0.5f, 1.f};

struct EnhancedSnowFrame {
  std::vector<std::shared_ptr<EnhancedRtLevel>> levels;  // those the game shows
  float depth = 0.f;     // m, now, on open level ground
  float full = 0.f;      // m, once all of it has come
  float cover = 0.f;  // how much lies (0..1)
  float snowfall = 0.f;  // 0..1: fills the trails
  float dt = 0.f;        // s
};
// once a frame, from the post pass: the grids (built on a thread), the trails, how high Jak stands
void enhanced_snow_update(const EnhancedSnowFrame& frame);
// the camera of the frame's background (kept for the draw)
void enhanced_snow_camera(const GoalBackgroundCameraData& camera);
// into the 3D scene, after the solid background
void enhanced_draw_snow(SharedRenderState* render_state, ScopedProfilerNode& prof);
// m of snow at a place (game units), before anyone walked there; 0 when there is none
float enhanced_snow_depth_at(const float pos[3]);
// m of snow on open level ground now
float enhanced_snow_depth_now();

// how much of it lies, by the weather (0..1; the white coat's too, before it has any thickness)
float enhanced_snow_cover_now();
