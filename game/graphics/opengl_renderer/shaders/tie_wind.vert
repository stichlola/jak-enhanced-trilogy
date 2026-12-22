#version 410 core

layout (location = 0) in vec3 position_in;
layout (location = 1) in vec3 tex_coord_in;
layout (location = 2) in int time_of_day_index;

uniform vec4 hvdf_offset;
uniform mat4 camera;
uniform float fog_constant;
uniform float fog_min;
uniform float fog_max;
uniform sampler1D tex_T10; // note, sampled in the vertex shader on purpose.
uniform int decal;
// Enhanced: the leaves flutter (Tie3::render_tree_wind): xyz the tree's foot (world, m), w how far
// (game units, 0 = still); in the tree's own space, more the higher up its first 2 m
uniform vec4 enh_tie_flutter;
uniform float enh_tie_time;
// Enhanced: the leaves swing from the trunk's axis (Tie3::render_tree_wind): xy the wind's
// direction in the tree's own xz (game units per meter), z meters per meter of reach (0 = none)
uniform vec4 enh_tie_frond;
// Enhanced: tune_tie_wind's paint (Tie3::render_tree_wind): x 1 weights, 2 how far each vertex
// moves (0: none), y the trunk shear (m per m), z the origin's height over the foot (m), w 1 = leaves
uniform vec4 enh_tie_paint;

// Enhanced: a detailed model stands in for this instance up to here (Tie3::render_tree_wind): the
// band it hands over in (game units from the camera, 0 = none), and the instance's place there
uniform vec2 enh_tie_band = vec2(0.0);
uniform mat4 enh_tie_inst;
out vec3 enh_tie_pos;  // from the camera

out vec4 fragment_color;
out vec3 tex_coord;
out float fogginess;

void main() {
  vec3 p = position_in;
  if (enh_tie_flutter.w > 0.0) {
    float t = enh_tie_time;
    vec2 wp = enh_tie_flutter.xz + position_in.xz / 4096.0;
    // (m from the trunk's axis: a palm's crown has its origin up where the fronds grow, so the
    // fronds hang below it)
    float r = length(position_in.xz) / 4096.0;
    float f = clamp(max(position_in.y / 4096.0, r) * 0.5, 0.0, 1.0) * enh_tie_flutter.w;
    p += vec3(sin(t * 6.1 + wp.x * 1.7 + wp.y * 1.3), sin(t * 7.3 + wp.x * 1.1 - wp.y * 1.9) * 0.6,
              sin(t * 5.3 - wp.x * 1.4 + wp.y * 1.6)) * f;
    if (enh_tie_frond.z > 0.0) {
      // as tfrag3.vert's leaves: pushed downwind and bobbing, the farther out the more (one phase
      // per tree, from its origin, so a frond doesn't stretch)
      float ph = enh_tie_flutter.x * 0.37 + enh_tie_flutter.z * 0.29;
      float push = sin(t * 1.7 + ph) * 0.5 + sin(t * 2.9 + ph * 1.7) * 0.3 + 0.35;
      float bob = sin(t * 2.3 + ph * 1.3) * 0.6 + sin(t * 3.7 - ph) * 0.4;
      p.xz += enh_tie_frond.xy * push * r * enh_tie_frond.z;
      p.y += bob * 0.6 * r * enh_tie_frond.z * 4096.0;
    }
  }
  enh_tie_pos = enh_tie_band.y > 0.0 ? (enh_tie_inst * vec4(p, 1.0)).xyz : vec3(0.0);
  vec4 transformed = -camera[3];
  transformed -= camera[0] * p.x;
  transformed -= camera[1] * p.y;
  transformed -= camera[2] * p.z;
  float Q = fog_constant / transformed.w;

  fogginess = 255 - clamp(-transformed.w + hvdf_offset.w, fog_min, fog_max);

  // perspective divide!
  transformed.xyz *= Q;
  // offset
  transformed.xyz += hvdf_offset.xyz;
  // correct xy offset
  transformed.xy -= (2048.);
  // correct z scale
  transformed.z /= (8388608);
  transformed.z -= 1;
  // correct xy scale
  transformed.x /= (256);
  transformed.y /= -(128);
  // hack
  transformed.xyz *= transformed.w;
  // scissoring area adjust
  transformed.y *= SCISSOR_ADJUST * HEIGHT_SCALE;
  gl_Position = transformed;

  // time of day lookup
  fragment_color = texelFetch(tex_T10, time_of_day_index, 0);
  // color adjustment
  fragment_color *= 2;
  fragment_color.a *= 2;

  if (decal == 1) {
    // tfrag/tie always use TCC=RGB, so even with decal, alpha comes from fragment.
    fragment_color.xyz = vec3(1.0, 1.0, 1.0);
  }

  if (enh_tie_paint.x > 0.5) {
    // as tfrag3.vert's: >= 20 red by how far the vertex moves (30 cm), the trunk's lean included;
    // 10..19 the weights, trunks green by height, leaves blue by their reach (0..4 m)
    float y_m = position_in.y / 4096.0;
    float lean = enh_tie_paint.y * (y_m + enh_tie_paint.z);
    vec3 own = (p - position_in) / 4096.0;
    float moved = sqrt(dot(own, own) + lean * lean) / 0.3;
    bool leaf = enh_tie_paint.w > 0.5;
    float r = length(position_in.xz) / 4096.0;
    float h = clamp(y_m + enh_tie_paint.z, 0.0, 12.0);
    fragment_color.xyz = enh_tie_paint.x > 1.5
        ? vec3(min(moved, 1.0) * 2.0, leaf ? 0.15 : 0.5, 0.0)
        : (leaf ? vec3(0.0, 0.0, 0.3 + 1.7 * min(r / 4.0, 1.0))
                : vec3(0.0, 0.15 + 0.85 * h / 12.0, 0.0));
  }

  tex_coord = tex_coord_in;
}