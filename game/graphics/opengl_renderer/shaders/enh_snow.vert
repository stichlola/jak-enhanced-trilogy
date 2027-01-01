#version 410 core

// Enhanced: snow with a thickness (EnhancedSnow): a flat grid around the camera, each point raised to
// the ground's height plus the snow left on it. Lit, fogged and placed like enh_terrain.vert

layout (location = 0) in vec2 cell_in;

uniform vec4 hvdf_offset;
uniform float fog_constant;
uniform float fog_min;
uniform float fog_max;
uniform vec4 cam_trans;
uniform mat4 pc_camera;

uniform sampler2D snow_near;   // height (m), how much lies (0..1)
uniform sampler2D snow_far;
uniform sampler2D snow_trail;
uniform vec4 near_grid;        // corner x, z, side, a cell (m)
uniform vec4 far_grid;
uniform vec4 trail_grid;       // corner x, z, side (m), scale (0: none)
uniform float snow_depth;      // m
uniform vec3 ring;             // the grid's middle x, z, a quad (m)

out float fogginess;
out vec3 enh_pos;
out vec3 enh_world;  // m
out float enh_bad;   // over 0: across a step in the ground, or nothing there

// the ground and its snow in one of the two grids; bad: a step between the four cells around
vec2 look(sampler2D t, vec4 g, vec2 p, out float bad) {
  vec2 uv = (p - g.xy) / g.z;
  vec4 h = textureGather(t, uv, 0);
  float lo = min(min(h.x, h.y), min(h.z, h.w)), hi = max(max(h.x, h.y), max(h.z, h.w));
  // (a step between them is the fragments' matter: dropping the whole quad made the snow near every
  // ledge come and go as the finer ring reached it)
  bad = lo < -9e5 ? 1.0 : 0.0;
  return textureLod(t, uv, 0.0).xy;
}

void main() {
  vec2 p = ring.xy + cell_in * ring.z;
  float bad = 0.0;
  vec2 e = abs(p - near_grid.xy - near_grid.z * 0.5);
  float away = distance(p, cam_trans.xz / 4096.0);
  // (by the distance from the camera, not by the fine grid's edge, which jumps as it's built again)
  float fine = max(e.x, e.y) < near_grid.z * 0.5 - 1.0 ? 1.0 - smoothstep(13.0, 21.0, away) : 0.0;
  float bad_far = 0.0;
  vec2 hc = look(snow_far, far_grid, p, bad_far);
  if (fine > 0.0) {
    vec2 hn = look(snow_near, near_grid, p, bad);
    // (two heights, a ledge's and its foot's, aren't to be averaged)
    hc = bad_far > 0.0 || abs(hn.x - hc.x) > 0.5 ? (fine > 0.5 ? hn : hc) : mix(hc, hn, fine);
    bad = fine > 0.5 ? bad : bad_far;
  } else {
    bad = bad_far;
  }
  float trail = 1.0;
  vec2 tuv = (p - trail_grid.xy) / trail_grid.z;
  if (trail_grid.w > 0.0 && all(greaterThan(tuv, vec2(0.002))) && all(lessThan(tuv, vec2(0.998)))) {
    trail = textureLod(snow_trail, p / trail_grid.z, 0.0).r * trail_grid.w;
  }
  float d = snow_depth * hc.y * trail * (1.0 - smoothstep(95.0, 148.0, away));
  // (thinner than a finger: under the ground, the bare spots' own edge)
  float y = hc.x + d - 0.02 - 0.03 * smoothstep(20.0, 70.0, away);
  // never over the camera's own eye: it dips where the camera is low
  float eye = cam_trans.y / 4096.0 - 0.3;
  // (further out the deeper it is under: a low camera looks over the snow, not into it)
  float reach = mix(2.2, 8.0, clamp((y - eye) / 0.5, 0.0, 1.0));
  y = mix(y, min(y, max(eye, hc.x - 0.02)), 1.0 - smoothstep(0.35 * reach, reach, away));

  vec3 world = vec3(p.x, y, p.y);
  vec3 vert = world * 4096.0 - cam_trans.xyz;
  vec4 transformed = -pc_camera[3];
  transformed -= pc_camera[0] * vert.x;
  transformed -= pc_camera[1] * vert.y;
  transformed -= pc_camera[2] * vert.z;
  fogginess = 255 - clamp(-transformed.w + hvdf_offset.w, fog_min, fog_max);
  transformed.y *= SCISSOR_ADJUST * HEIGHT_SCALE;
  gl_Position = transformed;
  enh_pos = vert;
  enh_world = world;
  enh_bad = bad;
}
