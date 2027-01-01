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
uniform float snow_open;  // how bright the baked light is on the ground around, on average (0..1)

uniform float tune_snow_white = 0.92;
uniform float tune_snow_grain = 1.0;
uniform float tune_snow_relief = 1.3;  // how strongly its slopes catch or lose the light

// (on integers: a fract() of large whole numbers repeats every few cells, a weave over the snow)
float hash(vec2 p) {
  uvec2 q = uvec2(ivec2(p)) * uvec2(1597334673u, 3812015801u);
  uint h = (q.x ^ q.y) * 1597334673u;
  return float(h >> 8) / 16777215.0;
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

// the snow's top on the untouched ground, and how far the trails press it down
float top_at(vec2 p, bool near) {
  vec2 hc = ground_at(p, near);
  return hc.x + snow_depth * hc.y;
}

void main() {
  vec2 p = enh_world.xz;
  vec2 hole = abs(p - ring_hole.xy);
  if (enh_bad > 0.01 || max(hole.x, hole.y) < ring_hole.z) {
    discard;
  }
  vec2 e = abs(p - near_grid.xy - near_grid.z * 0.5);
  float away = length(enh_pos) / 4096.0, flat_away = length(enh_pos.xz) / 4096.0;
  float fine = max(e.x, e.y) < near_grid.z * 0.5 - 1.0 ? 1.0 - smoothstep(13.0, 21.0, flat_away) : 0.0;
  bool near = fine > 0.5;
  vec2 ground = ground_at(p, near);
  if (fine > 0.0 && fine < 1.0) {
    vec2 other = ground_at(p, !near);
    if (abs(other.x - ground.x) < 0.5) {
      ground.y = mix(ground.y, other.y, near ? 1.0 - fine : fine);
    }
  }
  float hold = ground.y, trail = trail_at(p);
  // (a triangle stretched between two heights, as from a ledge to its foot: no snow hangs there)
  vec4 h4 = near ? textureGather(snow_near, (p - near_grid.xy) / near_grid.z, 0)
                 : textureGather(snow_far, (p - far_grid.xy) / far_grid.z, 0);
  float lo = min(min(h4.x, h4.y), min(h4.z, h4.w)), hi = max(max(h4.x, h4.y), max(h4.z, h4.w));
  if (hi - lo > max(0.35, (near ? near_grid.w : far_grid.w) * 1.6) + 0.5 * snow_depth ||
      enh_world.y > hi + 1.4 * snow_depth || enh_world.y < lo - 0.3) {
    discard;
  }
  float d = snow_depth * hold * trail;
  // (its thin rim is ragged, not a line)
  // (out where it ends it thins out the same way, into the white coat)
  if (snow_depth * hold * (1.0 - smoothstep(95.0, 148.0, flat_away)) < 0.02 + 0.03 * vnoise(p * 9.0)) {
    discard;
  }
  // the shape: the ground's slopes over a whole cell either side (finer, each cell of the grid shows
  // as a facet), the trails' over 3 cm or a pixel
  float w = max(near ? near_grid.w : far_grid.w, away * 0.002), wt = max(0.03, away * 0.002);
  // (blended over the change of grid)
  vec2 g2 = vec2(top_at(p - vec2(w, 0.0), near) - top_at(p + vec2(w, 0.0), near),
                 top_at(p - vec2(0.0, w), near) - top_at(p + vec2(0.0, w), near)) / (2.0 * w);
  g2 += snow_depth * hold *
        vec2(trail_at(p - vec2(wt, 0.0)) - trail_at(p + vec2(wt, 0.0)),
             trail_at(p - vec2(0.0, wt)) - trail_at(p + vec2(0.0, wt))) / (2.0 * wt);
  vec3 n = normalize(vec3(g2.x, 1.0, g2.y));
  // its grain, gone where it would be finer than a pixel
  float g = tune_snow_grain * (1.0 - smoothstep(6.0, 22.0, away));
  vec2 q = p * 34.0;
  vec2 bump = vec2(vnoise(q + vec2(0.7, 0.0)) - vnoise(q - vec2(0.7, 0.0)),
                   vnoise(q + vec2(0.0, 0.7)) - vnoise(q - vec2(0.0, 0.7)));
  n = normalize(n + vec3(bump.x, 0.0, bump.y) * 0.08 * g);

  vec3 light = textureLod(snow_light, (p - far_grid.xy) / far_grid.z, 0.0).rgb * 2.0;
  // (snow lies in the open: some of the ground's color cast goes, its brightness stays)
  float l = dot(light, vec3(0.3, 0.59, 0.11));
  light = mix(vec3(l), light, 0.35);
  // (what's in a block with a hut's dark floor lies out in the open all the same)
  light *= max(1.0, 1.9 * snow_open / max(l, 0.02));
  // (rolled off below white: Haven's baked light alone filled it, and no slope or track showed)
  l = dot(light, vec3(0.3, 0.59, 0.11));
  float lb = 1.35 * l;
  light *= (lb > 0.48 ? 0.48 + 0.2 * (1.0 - exp((0.48 - lb) / 0.2)) : lb) / max(l, 1e-3);
  // (and wind-packed patches, a little duller than the fresh snow)
  light *= 0.9 + 0.1 * smoothstep(0.25, 0.75, 0.65 * vnoise(p * 0.45) + 0.35 * vnoise(p * 2.1));
  // the light on its slopes against that on the flat, and less of it down in a print
  float flat_light = 0.5 + 0.6 * max(enh_sun.y, 0.0);
  float shape = (0.5 + 0.6 * max(dot(n, enh_sun), 0.0)) / flat_light;
  shape = clamp(1.0 + (shape - 1.0) * tune_snow_relief, 0.68, 1.35);
  float deep = clamp(1.0 - trail, 0.0, 1.0) * smoothstep(0.02, 0.2, snow_depth * hold);
  vec3 white = mix(vec3(1.0, 0.995, 0.98), vec3(0.80, 0.88, 1.0), clamp(1.0 - shape + 0.6 * deep, 0.0, 1.0));
  vec3 c = white * tune_snow_white * light * shape * (1.0 - 0.12 * deep);
  c *= 0.97 + 0.06 * vnoise(p * 60.0) * g;

  // (enh_composite brightens the snow where it faces up: the steep sides of a print or a heap too)
  c *= mix(1.6, 1.0, smoothstep(0.35, 0.6, n.y));

  // (0.9525 long: enh_composite knows the lying snow by it, between the sand's 0.9 and the plants' 0.97)
  enh_normal_out = vec4(0.9525 * n * 0.5 + 0.5, 1.0);
  enh_albedo_out = vec4(0.0);
  color = vec4(c, 0.5);
  color.xyz = mix(color.xyz, fog_color.rgb, clamp(fogginess * fog_color.a, 0, 1));
}
