#version 410 core

// Enhanced: snow with a thickness (EnhancedSnow): white, in the light the ground there has, its own
// relief from the grids and the trails pressed into it

layout (location = 0) out vec4 color;
layout (location = 1) out vec4 enh_normal_out;
layout (location = 2) out vec4 enh_albedo_out;

in float fogginess;
in vec3 enh_pos;
in vec3 enh_world;
in float enh_bad;

uniform sampler2D snow_near;
uniform sampler2D snow_far;
uniform sampler2D snow_trail;
uniform sampler2D snow_light;  // the baked light at this hour, over the far grid
uniform vec4 near_grid;
uniform vec4 far_grid;
uniform vec4 trail_grid;
uniform float snow_depth;
uniform vec3 ring_hole;  // the finer grid's middle x, z, half its side (m)
uniform vec4 fog_color;
uniform vec3 enh_sun;

uniform float tune_snow_white = 0.92;
uniform float tune_snow_grain = 1.0;
uniform float tune_snow_relief = 1.8;  // how strongly its slopes catch or lose the light

float hash(vec2 p) {
  p = fract(p * vec2(123.34, 456.21));
  p += dot(p, p + 45.32);
  return fract(p.x * p.y);
}

float vnoise(vec2 p) {
  vec2 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(hash(i), hash(i + vec2(1.0, 0.0)), f.x),
             mix(hash(i + vec2(0.0, 1.0)), hash(i + vec2(1.0, 1.0)), f.x), f.y);
}

float trail_at(vec2 p) {
  vec2 tuv = (p - trail_grid.xy) / trail_grid.z;
  if (trail_grid.w <= 0.0 || any(lessThan(tuv, vec2(0.002))) || any(greaterThan(tuv, vec2(0.998)))) {
    return 1.0;
  }
  return textureLod(snow_trail, p / trail_grid.z, 0.0).r * trail_grid.w;
}

vec2 ground_at(vec2 p, bool near) {
  return near ? textureLod(snow_near, (p - near_grid.xy) / near_grid.z, 0.0).xy
              : textureLod(snow_far, (p - far_grid.xy) / far_grid.z, 0.0).xy;
}

float surface(vec2 p, bool near) {
  vec2 hc = ground_at(p, near);
  return hc.x + snow_depth * hc.y * trail_at(p);
}

void main() {
  vec2 p = enh_world.xz;
  vec2 hole = abs(p - ring_hole.xy);
  if (enh_bad > 0.01 || max(hole.x, hole.y) < ring_hole.z) {
    discard;
  }
  vec2 e = abs(p - near_grid.xy - near_grid.z * 0.5);
  bool near = max(e.x, e.y) < near_grid.z * 0.5 - 1.0;
  float hold = ground_at(p, near).y, trail = trail_at(p);
  float d = snow_depth * hold * trail;
  // (its thin rim is ragged, not a line)
  if (snow_depth * hold < 0.02 + 0.03 * vnoise(p * 9.0)) {
    discard;
  }
  float away = length(enh_pos) / 4096.0;
  // the shape: slopes over the width of a pixel at least, 3 cm near
  float w = max(near ? 0.03 : 0.25, away * 0.002);
  vec3 n = normalize(vec3(surface(p - vec2(w, 0.0), near) - surface(p + vec2(w, 0.0), near), 2.0 * w,
                          surface(p - vec2(0.0, w), near) - surface(p + vec2(0.0, w), near)));
  // its grain, gone where it would be finer than a pixel
  float g = tune_snow_grain * (1.0 - smoothstep(6.0, 22.0, away));
  vec2 q = p * 34.0;
  vec2 bump = vec2(vnoise(q + vec2(0.7, 0.0)) - vnoise(q - vec2(0.7, 0.0)),
                   vnoise(q + vec2(0.0, 0.7)) - vnoise(q - vec2(0.0, 0.7)));
  n = normalize(n + vec3(bump.x, 0.0, bump.y) * 0.16 * g);

  vec3 light = textureLod(snow_light, (p - far_grid.xy) / far_grid.z, 0.0).rgb * 2.0;
  // (snow lies in the open: some of the ground's color cast goes, its brightness stays)
  float l = dot(light, vec3(0.3, 0.59, 0.11));
  light = mix(vec3(l), light, 0.6);
  // the light on its slopes against that on the flat, and less of it down in a print
  float flat_light = 0.5 + 0.6 * max(enh_sun.y, 0.0);
  float shape = (0.5 + 0.6 * max(dot(n, enh_sun), 0.0)) / flat_light;
  shape = clamp(1.0 + (shape - 1.0) * tune_snow_relief, 0.4, 1.35);
  float deep = clamp(1.0 - trail, 0.0, 1.0) * smoothstep(0.02, 0.2, snow_depth * hold);
  vec3 white = mix(vec3(1.0, 0.995, 0.98), vec3(0.80, 0.88, 1.0), clamp(1.0 - shape + 0.6 * deep, 0.0, 1.0));
  vec3 c = white * tune_snow_white * light * shape * (1.0 - 0.35 * deep);
  c *= 0.97 + 0.06 * vnoise(p * 60.0) * g;

  enh_normal_out = vec4(n * 0.5 + 0.5, 1.0);
  enh_albedo_out = vec4(0.0);
  color = vec4(c, 0.5);
  color.xyz = mix(color.xyz, fog_color.rgb, clamp(fogginess * fog_color.a, 0, 1));
}
