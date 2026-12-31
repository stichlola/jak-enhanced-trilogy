#version 410 core

layout (location = 0) out vec4 color;
layout (location = 1) out vec4 enh_normal_out;  // Enhanced: world normal, a = 0 for none
layout (location = 2) out vec4 enh_albedo_out;  // Enhanced: texture color before the baked light, a: that light / 2 (0: none)
in vec3 enh_normal;
in vec3 enh_pos;  // world position (relative to the camera where known)
flat in int enh_lod_kind;  // Enhanced: 1 the game's proto, 2 its detailed model (EnhancedScenery)
uniform vec2 enh_lod;      // the crossfade between them, distance from the camera (0, 0 = off)
uniform float enh_time;    // seconds (unused: the dithers stay put)
uniform vec3 enh_model_avg;  // the detailed model's texture, averaged (its far look: the proto's flat one)
// Enhanced: a detailed model's copy swapping to its next simpler version (x: how far through,
// y: +1 the incoming one, -1 the outgoing one, 0 no swap). The two draw complementary pixels of
// one noise, so together they're whole: no hole, no double, and the TAA blends the grain away
flat in vec2 enh_xfade;

in vec4 fragment_color;
in vec3 tex_coord;
in float fogginess;
uniform sampler2D tex_T0;

uniform float alpha_min;
uniform float alpha_max;
uniform vec4 fog_color;

uniform int gfx_hack_no_tex;
uniform float enh_foliage;  // Enhanced: 1 on grass and leaves (cutout draws)
uniform float enh_stone;    // Enhanced: 1 on a stone's detailed model (tagged rock: a normal 0.75 long)
uniform float enh_rock;     // Enhanced: 1: a Jak 1 rock's model, in the game's own rock texture (EnhancedScenery)
uniform sampler2D enh_rock_tex;
uniform vec4 cam_trans;
uniform float enh_wet;      // Enhanced: how soaked they are (rain), 0..1
uniform float enh_tag_len;  // Enhanced: the normal's length (the post's material tag) when set, else the usual
uniform float enh_own_normal;  // Enhanced: 1: the vertices' normals as they are, not the faces' (blades lit as their floor)

// the smooth normal from the vertices where it stays within ~35 degrees of the triangle's own
// face (curved surfaces), else the face's (hard edges a shared strip vertex would round off)
vec4 enh_pack_normal(vec3 n) {
  vec3 f = cross(dFdx(enh_pos), dFdy(enh_pos));
  float flen = length(f);
  float len = length(n);
  if (flen > 0.0 && (enh_own_normal < 0.5 || len <= 0.1)) {
    f /= flen;
    if (len > 0.1) {
      n /= len;
      float d = dot(n, f);
      // (blended, not switched: a hard switch drew the lights' highlights as sharp patches)
      n = normalize(mix(f, n * sign(d), smoothstep(0.6, 0.85, abs(d))));
    } else {
      n = f;
    }
  } else if (len > 0.1) {
    n /= len;
  } else {
    return vec4(0.0);
  }
  // (grass and bushes 0.97 long: their pale sunlit tips aren't taken for a torch's flame)
  // (a ground-class grass field's blades: the floor's own tag, so the post lights them as the floor)
  // (shrub_grass.vert hands the floor's in enh_xfade.x, its y 0: no crossfade)
  float tag = enh_tag_len > 0.0 ? (enh_xfade.y == 0.0 && enh_xfade.x > 0.1 ? enh_xfade.x : enh_tag_len)
                                : (enh_stone > 0.5 ? 0.75 : 0.97);
  return vec4(n * tag * 0.5 + 0.5, 1.0);
}

// the game's rock texture laid over the model from the three sides, its strata level in the world
// (6 x 3 m, about what the game's own rocks have), times the model's own cracks and hollows
vec3 enh_rock_color(vec3 model) {
  vec3 p = (enh_pos + cam_trans.xyz) / 4096.0;
  vec3 w = pow(abs(normalize(enh_normal)), vec3(4.0));
  w /= w.x + w.y + w.z;
  vec2 k = vec2(1.0 / 6.0, 1.0 / 3.0);
  vec3 c = texture(enh_rock_tex, p.zy * k).rgb * w.x + texture(enh_rock_tex, p.xz * k).rgb * w.y +
           texture(enh_rock_tex, p.xy * k + 0.37).rgb * w.z;
  const vec3 luma = vec3(0.3, 0.59, 0.11);
  return c * clamp(dot(model, luma) / max(dot(enh_model_avg, luma), 0.02), 0.35, 1.25);
}

// a 4x4 ordered dither threshold for the pixel (fixed: shifted each frame it shimmered, the
// TAA doesn't settle cutout foliage)
float enh_dither() {
  ivec2 p = ivec2(gl_FragCoord.xy) & 3;
  int m[16] = int[16](0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5);
  return fract((float(m[p.y * 4 + p.x]) + 0.5) / 16.0);
}

uniform float enh_fade_in = 1.0;  // a level just drawn: 0 -> 1 over half a second (no pop-in)

void main() {
  enh_albedo_out = vec4(0.0);
  if (enh_fade_in < 1.0 && enh_fade_in <= enh_dither()) {
    discard;
  }
  // Enhanced: the detailed model near the camera, the game's proto beyond, dithered across the
  // band (each pixel shows one or the other)
  if (enh_lod_kind != 0 && enh_lod.y > 0.0) {
    float far = smoothstep(enh_lod.x, enh_lod.y, length(enh_pos));
    if ((far > enh_dither()) != (enh_lod_kind == 1)) {
      discard;
    }
  }
  if (enh_xfade.y != 0.0) {
    // interleaved gradient noise: spread like blue noise, no grid to see (the 4x4 ordered dither
    // showed one); fixed in place (moved each frame the swapping tufts shimmered)
    float n = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    if ((n < enh_xfade.x) != (enh_xfade.y > 0.0)) {
      discard;
    }
  }
  enh_normal_out = enh_pack_normal(enh_normal);
  if (gfx_hack_no_tex == 0) {
    vec4 T0 = texture(tex_T0, tex_coord.xy);
    if (enh_rock > 0.5) {
      T0.rgb = enh_rock_color(T0.rgb);
    }
    if (enh_lod_kind == 2 && enh_lod.y > 0.0 && enh_rock < 0.5) {
      // the model's light and dark streaks fade out toward the far end, where the game's evenly
      // colored proto takes over
      T0.rgb = mix(T0.rgb, enh_model_avg, 0.6 * smoothstep(enh_lod.y * 0.4, enh_lod.y, length(enh_pos)));
    }
    color = fragment_color * T0;
    enh_albedo_out = vec4(T0.rgb, clamp(dot(fragment_color.rgb, vec3(0.3, 0.59, 0.11)) * 0.5, 1.0 / 255.0, 0.6));  // (a < 1: alpha 1 is tfrag3.frag's PBR-coded albedo)
  } else {
    color = fragment_color;
  }

  if (color.a < alpha_min || color.a > alpha_max) {
    discard;
  }

  // Enhanced: grass and leaves a natural green, not a vivid yellow-green (it read as highlighter)
  if (enh_foliage > 0.5) {
    color.xyz = mix(vec3(dot(color.xyz, vec3(0.3, 0.59, 0.11))), color.xyz, 0.62) * 0.92;
  }

  // Enhanced: soaked in the rain: grass and leaves darker and deeper in color (dry straw turns
  // brown-green), stones and props darker (the post pass adds their wet sheen)
  if (enh_wet > 0.0) {
    float w = enh_wet * (enh_foliage > 0.5 ? 1.0 : 0.7);
    if (enh_foliage > 0.5) {
      // (deeper at nearly the same brightness: the squared color of an already dark blade is black)
      float l = dot(color.xyz, vec3(0.3, 0.59, 0.11));
      vec3 deep = color.xyz * color.xyz / max(l, 0.02);
      color.xyz = mix(color.xyz, deep, 0.4 * w) * (1.0 - 0.18 * w);
    } else {
      color.xyz = mix(color.xyz, color.xyz * color.xyz * 1.8, 0.5 * w) * (1.0 - 0.22 * w);
    }
  }

  color.xyz = mix(color.xyz, fog_color.rgb, clamp(fogginess * fog_color.a, 0, 1));
}
