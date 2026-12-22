#version 410 core

// Enhanced: a detailed model's far picture (shrub_imp.vert): the three nearest pictures of its
// atlas blended, lit by its normals atlas. Otherwise as shrub.frag (swaps, the game's protos
// taking over at the far end, rain, fog).

layout (location = 0) out vec4 color;
layout (location = 1) out vec4 enh_normal_out;  // world normal, a = 0 for none
layout (location = 2) out vec4 enh_albedo_out;  // Enhanced: texture color before the baked light, a: that light / 2 (0: none)

in vec4 fragment_color;
in float fogginess;
in vec3 enh_pos;
in vec2 enh_imp_local[3];
flat in vec2 enh_imp_cell[3];
flat in vec3 enh_imp_weight;
flat in mat3 enh_imp_turn;
flat in vec3 enh_imp_view;
flat in vec2 enh_xfade;
in float enh_imp_tip;

uniform sampler2D tex_T0;  // the pictures
uniform sampler2D tex_T1;  // their normals (the model's space, 0..1)
uniform float enh_imp_grid;
uniform int enh_imp_normals;  // 1 when there's a normals atlas
uniform vec2 enh_lod;
uniform float enh_time;
uniform float alpha_min;
uniform float alpha_max;
uniform vec4 fog_color;
uniform float enh_foliage;
uniform float enh_stone;  // 1 on a stone's (tagged rock: a normal 0.75 long)
uniform float enh_wet;

float noise() {
  return fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
}

uniform float enh_fade_in = 1.0;  // the level just drawn, or the placed objects coming back: 0 -> 1

void main() {
  enh_albedo_out = vec4(0.0);
  ivec2 p = ivec2(gl_FragCoord.xy) & 3;
  int m[16] = int[16](0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5);
  float dither = fract((float(m[p.y * 4 + p.x]) + 0.5) / 16.0);
  // (fading in with its level, on shrub.frag's dither: the same pixels as the level's own)
  if (enh_fade_in < 1.0 && enh_fade_in <= dither) {
    discard;
  }
  // the game's proto takes over at the far end (its own dither: shrub.frag's)
  if (enh_lod.y > 0.0) {
    if (smoothstep(enh_lod.x, enh_lod.y, length(enh_pos)) > dither) {
      discard;
    }
  }
  if (enh_xfade.y != 0.0 && (noise() < enh_xfade.x) != (enh_xfade.y > 0.0)) {
    discard;
  }

  vec4 T0 = vec4(0.0);
  vec3 n = vec3(0.0);
  float wsum = 0.0;
  for (int k = 0; k < 3; k++) {
    vec2 l = enh_imp_local[k];
    if (enh_imp_weight[k] <= 0.0 || abs(l.x) > 1.0 || abs(l.y) > 1.0) {
      continue;
    }
    // the atlas cell (the png loads top row first: v runs down from the bake's bottom-up rows)
    vec2 t = (enh_imp_cell[k] + l * 0.5 + 0.5) / enh_imp_grid;
    t.y = 1.0 - t.y;
    vec4 s = texture(tex_T0, t);
    // (by its alpha: a picture with nothing here takes none of the color, only of the alpha)
    T0 += vec4(s.rgb * s.a, s.a) * enh_imp_weight[k];
    if (enh_imp_normals != 0) {
      n += (texture(tex_T1, t).xyz * 2.0 - 1.0) * s.a * enh_imp_weight[k];
    }
    wsum += enh_imp_weight[k];
  }
  if (wsum <= 0.0) {
    discard;
  }
  T0.rgb /= max(T0.a, 1e-3);
  T0.a /= wsum;
  // (cut at half, where the pictures' mipmaps keep their coverage: lower, a point in any one of the
  // three pictures stays and the outline grows into all three views, bigger than the model)
  if (T0.a < 0.5) {
    discard;
  }
  // lit as the model: its normals, the side toward the camera (blades show both); without the
  // atlas, mostly up
  n = enh_imp_normals != 0 && dot(n, n) > 1e-4 ? normalize(n) : normalize(vec3(0.0, 0.8, 0.0) + enh_imp_view * 0.4);
  if (dot(n, enh_imp_view) < 0.0) {
    n = -n;
  }
  // (in the rain, turned toward the camera where it looks away: the post pass's wet sheen grows at
  // grazing angles, and here those are the outlines of the leaves in the picture: drawn in white)
  if (enh_wet > 0.0 && enh_stone < 0.5) {
    n = normalize(n + enh_imp_view * enh_wet * 1.2 * (1.0 - clamp(dot(n, enh_imp_view), 0.0, 1.0)));
  }
  // (0.97 long as shrub.frag's: not taken for a flame)
  enh_normal_out = vec4(normalize(enh_imp_turn * n) * (enh_stone > 0.5 ? 0.75 : 0.97) * 0.5 + 0.5, 1.0);

  color = fragment_color * T0;
  enh_albedo_out = vec4(T0.rgb, clamp(dot(fragment_color.rgb, vec3(0.3, 0.59, 0.11)) * 0.5, 1.0 / 255.0, 0.6));  // (a < 1: alpha 1 is tfrag3.frag's PBR-coded albedo)
  // a picture is a flat quad: none of the shade the model's blades (or a heap's stones) cast on each
  // other, deepest at its foot (the models nearer read dark, their far pictures cream puffs)
  // (less of it on a stone: its faces are in the picture, only the foot's contact shade is missing)
  color.xyz *= enh_stone > 0.5 ? mix(0.75, 1.0, smoothstep(0.0, 0.6, enh_imp_tip))
                               : mix(0.55, 0.95, smoothstep(0.0, 0.9, enh_imp_tip));
  if (color.a < alpha_min || color.a > alpha_max) {
    discard;
  }
  // (a natural green, as shrub.frag's)
  if (enh_foliage > 0.5) {
    color.xyz = mix(vec3(dot(color.xyz, vec3(0.3, 0.59, 0.11))), color.xyz, 0.62) * 0.92;
  }
  if (enh_wet > 0.0) {
    float w = enh_wet * (enh_foliage > 0.5 ? 1.0 : 0.7);
    color.xyz = mix(color.xyz, color.xyz * color.xyz * 1.8, 0.5 * w) * (1.0 - 0.22 * w);
  }
  color.xyz = mix(color.xyz, fog_color.rgb, clamp(fogginess * fog_color.a, 0, 1));
}
