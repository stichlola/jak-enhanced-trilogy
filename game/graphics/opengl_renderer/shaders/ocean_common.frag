#version 410 core

layout (location = 0) out vec4 color;
layout (location = 1) out vec4 enh_normal_out;  // Enhanced: world normal (the sea is level)
layout (location = 2) out vec4 enh_albedo_out;  // Enhanced: texture color before the baked light, a: that light / 2 (0: none)

in vec4 fragment_color;
in vec3 tex_coord;
uniform float color_mult;
uniform float alpha_mult;

uniform vec4 fog_color;
uniform int bucket;

in float fog;

uniform sampler2D tex_T0;

// Enhanced (Jak 1): the ground alone, up to some meters over the sea (EnhancedSeabed.h). The near ocean's
// waves rise over a meter: they stood over the low beaches, flashing triangles of water on dry sand
uniform sampler2D enh_bed_depth;
uniform vec4 enh_bed_proj;  // a, b, fx, fy (fx 0: off)
uniform vec4 enh_bed_up;    // the world's up in view space, the camera's height (game units)

uniform vec4 enh_bed_right;  // the world's x and z in view space; w: the camera's x and z (game units)
uniform vec4 enh_bed_fwd;
uniform float enh_bed_time;  // enh_shallows' seconds

// (where the sea stands now, m: enh_shallows' sea_level, the same numbers)
float bed_hash(vec2 p) {
  vec3 q = fract(vec3(p.xyx) * 0.1031);
  q += dot(q, q.yzx + 33.33);
  return fract((q.x + q.y) * q.z);
}

float bed_noise(vec2 p) {
  vec2 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(bed_hash(i), bed_hash(i + vec2(1, 0)), f.x),
             mix(bed_hash(i + vec2(0, 1)), bed_hash(i + vec2(1, 1)), f.x), f.y);
}

// how far the ground at this pixel stands over the sea's edge, m (-1e3: no ground, or off)
float ground_over_sea() {
  if (enh_bed_proj.z == 0.0) {
    return -1e3;
  }
  float d = texelFetch(enh_bed_depth, ivec2(gl_FragCoord.xy), 0).r;
  if (d <= 1e-7) {
    return -1e3;
  }
  float z = enh_bed_proj.y / (d * 2.0 - 1.0 - enh_bed_proj.x);
  vec2 ndc = gl_FragCoord.xy / vec2(textureSize(enh_bed_depth, 0)) * 2.0 - 1.0;
  vec3 b = vec3(ndc / enh_bed_proj.zw, 1.0) * z;
  float ground = (dot(enh_bed_up.xyz, b) + enh_bed_up.w) / 4096.0;
  if (dot(enh_bed_fwd.xyz, enh_bed_fwd.xyz) == 0.0) {
    return ground - 0.22;  // (an older build's uniforms)
  }
  vec2 at = (vec2(dot(enh_bed_right.xyz, b), dot(enh_bed_fwd.xyz, b)) +
             vec2(enh_bed_right.w, enh_bed_fwd.w)) / 4096.0;
  float t = enh_bed_time;
  float wave = bed_noise(at * 0.28 + t * 0.05) * 0.55 + bed_noise(at * 0.8 - t * 0.09) * 0.3 +
               bed_noise(at * 2.1 + t * 0.12) * 0.15;
  return ground - 0.13 * ((wave - 0.5) * 2.2 + 0.4 * sin(t * 0.7 + bed_noise(at * 0.12) * 9.0));
}

void main() {
  // (up to the sea's own edge: past it, a strip along the shore kept the sand's picture but the sea's
  // material, and the composite took its pale yellow for a flame)
  if (ground_over_sea() > 0.0) {
    discard;
  }
  enh_albedo_out = vec4(0.0);
  enh_normal_out = vec4(0.5, 1.0, 0.5, 1.0);
  vec4 T0 = texture(tex_T0, tex_coord.xy / tex_coord.z);
  if (bucket == 0) {
    color.rgb = fragment_color.rgb * T0.rgb;
    color.a = fragment_color.a;
    color.rgb = mix(color.rgb, fog_color.rgb, clamp(fog_color.a * fog, 0, 1));
  } else if (bucket == 1 || bucket == 2 || bucket == 4) {
    color = fragment_color * T0;
  } else if (bucket == 3) {
    color = fragment_color * T0;
    color.rgb = mix(color.rgb, fog_color.rgb, clamp(fog_color.a * fog, 0, 1));
  }

}
