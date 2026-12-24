#version 410 core


layout (location = 0) out vec4 color;
layout (location = 1) out vec4 enh_normal_out;  // Enhanced: only the cloth writes it
uniform int enh_cloth;  // Enhanced: Jak 3's cloth: 1 marked for the post (the 0.52 tag), 2 shaded as the body too
in vec2 tex_coord;

uniform float alpha_reject;
uniform float color_mult;
uniform vec4 fog_color;
in float fog;
in vec4 fragment_color;

flat in uvec2 tex_info;

uniform int gfx_hack_no_tex;
uniform uint warp_sample_mode;

uniform sampler2D tex_T0;

// Enhanced: the cloth's true PBR (EnhancedCloth.h), as merc2.frag's for the body it's on, in world space
in vec3 enh_pos;
in vec3 enh_nrm;
uniform sampler2D tex_relief;  // the texture's PBR map (EnhancedPbr.h)
uniform int enh_relief;        // 1: it has one
uniform int enh_mat;           // EnhancedCharMaterial
uniform float enh_cloth_tag;   // the normal's length in the target
uniform vec3 enh_key_dir;
uniform vec3 enh_key_color;
uniform vec3 enh_ambient;
uniform vec2 enh_rim_spec;
uniform float enh_char;
uniform float enh_wet;               // rain on its wearer, as merc2.frag's (0: dry)
uniform float tune_cloth_wet = 1.0;  // the wet look (0: none, dry cloth on a wet body)
// (as merc2.frag's)
const float PBR_CHAR_R[10] = float[10](0.55, 0.5, 0.45, 0.3, 0.45, 0.85, 0.8, 0.1, 0.05, 0.5);
const float PBR_CHAR_F0[10] = float[10](0.04, 0.028, 0.046, 1.0, 0.04, 0.04, 0.04, 0.025, 0.04, 0.04);
const float PBR_CHAR_SPEC = 1.1;
const float BUMP_K[10] = float[10](0.7, 0.6, 1.0, 0.7, 1.0, 1.0, 1.0, 0.0, 0.0, 0.0);

vec3 pbr_ggx(vec3 n, vec3 l, vec3 v, float rough, vec3 f0) {
  float ndl = max(dot(n, l), 0.0);
  float ndv = max(abs(dot(n, v)), 1e-3);
  vec3 h = normalize(l + v);
  float ndh = max(dot(n, h), 0.0);
  float a = max(rough * rough, 0.002);
  float a2 = a * a;
  float dd = ndh * ndh * (a2 - 1.0) + 1.0;
  float D = a2 / (3.14159 * dd * dd);
  float kk = a * 0.5;
  float vis = 0.25 / ((ndl * (1.0 - kk) + kk) * (ndv * (1.0 - kk) + kk));
  vec3 F = f0 + (1.0 - f0) * pow(1.0 - max(dot(v, h), 0.0), 5.0);
  return D * vis * F * ndl;
}

// cloth in the rain (the same as merc2.frag's): it drinks the water, darker and
// deeper in color than wet skin, and shines broadly and softly along the folds. Lit only by the light
// there is, with a ceiling: nothing of its own to glow with at night
vec3 wet_cloth(vec3 c, vec3 n, vec3 l, vec3 v, vec3 key, vec3 amb, float rough_map, float wet) {
  const vec3 lum = vec3(0.3, 0.59, 0.11);
  vec3 deep = c * c;
  deep *= dot(c, lum) / max(dot(deep, lum), 1e-4);
  c = mix(c, deep, 0.25 * wet) * (1.0 - 0.3 * wet);
  vec3 g = pbr_ggx(n, l, v, clamp(0.5 + (rough_map - 0.5) * 0.4, 0.35, 0.7), vec3(0.04)) * 3.14159;
  g /= 1.0 + max(g.r, max(g.g, g.b));
  float graze = pow(1.0 - clamp(abs(dot(n, v)), 0.0, 1.0), 3.0);
  return c + (key * g + amb * graze * 0.2) * wet;
}

// the lit color with the relief, highlight and rims merc2.frag gives the body; nb: the bumped normal
vec3 cloth_shade(vec3 c, vec3 T0, vec3 p_dx, vec3 p_dy, vec2 st_dx, vec2 st_dy, out vec3 nb) {
  vec3 v = normalize(-enh_pos);
  vec3 f = cross(p_dx, p_dy);
  float f_len = length(f), n_len = length(enh_nrm);
  f = f_len > 0.0 ? f / f_len : v;
  f *= dot(f, v) < 0.0 ? -1.0 : 1.0;
  // (one face seen from both sides: always the side toward the camera)
  vec3 n = n_len > 0.1 ? enh_nrm / n_len : f;
  n *= dot(n, f) < 0.0 ? -1.0 : 1.0;
  nb = n;
  float rough_map = 0.5;
  int mi = clamp(enh_mat, 0, 9);
  float k = enh_char * (1.0 - smoothstep(32768.0, 102400.0, length(enh_pos)));
  if (enh_relief != 0 && k > 0.001) {
    vec3 m = textureGrad(tex_relief, tex_coord, st_dx, st_dy).xyz * 2.0 - 1.0;
    rough_map = m.z * 0.5 + 0.5;
    m.xy *= 0.45 * BUMP_K[mi];  // (less than the body's: at the full slope the sheet looked crumpled)
    m.z = sqrt(max(1.0 - dot(m.xy, m.xy), 0.05));
    vec3 r1 = cross(p_dy, n);
    vec3 r2 = cross(n, p_dx);
    float det = dot(p_dx, r1);
    if (abs(det) > 0.01) {
      vec3 axis_u = (r1 * st_dx.x + r2 * st_dy.x) * sign(det);
      vec3 axis_v = (r1 * st_dx.y + r2 * st_dy.y) * sign(det);
      float axis_k = inversesqrt(max(max(dot(axis_u, axis_u), dot(axis_v, axis_v)), 1e-12));
      vec3 w = normalize(axis_u * axis_k * m.x - axis_v * axis_k * m.y + n * max(m.z, 0.05));
      vec3 g = (n - w / max(dot(w, n), 0.2)) * k;
      g -= n * dot(g, n);
      float g_len = length(g);
      nb = normalize(n - g * (g_len > 1.5 ? 1.5 / g_len : 1.0));
    }
  }
  if (length(enh_key_dir) < 0.01) {
    return c;
  }
  vec3 l = normalize(enh_key_dir);
  vec3 key = clamp(enh_key_color, 0.0, 1.5);
  vec3 albedo = clamp(T0 * 2.0, 0.0, 1.0);
  float ck = clamp(enh_char, 0.0, 1.0);
  float ndl = max(dot(n, l), 0.0), ndl_b = max(dot(nb, l), 0.0);
  float key_lum = min(dot(key, vec3(0.3, 0.59, 0.11)) * 1.5, 1.0);
  c *= 1.0 + clamp(dot(nb, l) - dot(n, l), -0.35, 0.35) * 0.9 * key_lum * smoothstep(-0.4, 0.2, dot(n, l));
  float edge = 1.0 - clamp(abs(dot(n, v)), 0.0, 1.0);
  float rim = pow(edge, 3.0) * (0.35 + 0.65 * ndl);
  float rough = clamp(PBR_CHAR_R[mi] + (rough_map - 0.5) * 0.6, 0.04, 1.0);
  vec3 f0 = mi == 3 ? albedo * 0.9 + 0.05 : vec3(PBR_CHAR_F0[mi]);
  float fv = pow(1.0 - clamp(abs(dot(nb, v)), 0.0, 1.0), 5.0);
  c *= 1.0 - (max(1.0 - rough, PBR_CHAR_F0[mi]) - PBR_CHAR_F0[mi]) * fv * (mi == 3 ? 0.0 : 1.0) * ck;
  vec3 g = pbr_ggx(nb, l, v, rough, f0) * 3.14159 * PBR_CHAR_SPEC;
  g /= 1.0 + max(g.r, max(g.g, g.b)) * 0.4;
  c += key * (rim * enh_rim_spec.x * 0.5) + key * g * enh_rim_spec.y * ck;
  // the soft light past the terminator, the sky on the shadow side, the fibers' sheen
  float wrap = clamp((dot(nb, l) + 0.45) / 1.45, 0.0, 1.0) - ndl_b;
  c += c * key * wrap * vec3(1.0, 0.55, 0.4) * 0.35 * enh_rim_spec.x;
  c += clamp(enh_ambient, 0.0, 1.0) * pow(edge, 2.5) * (1.0 - ndl) * 0.35 * enh_rim_spec.x;
  if (mi == 5) {
    float wrapped = clamp((dot(nb, l) + 0.5) / 1.5, 0.0, 1.0);
    float sheen = pow(1.0 - clamp(abs(dot(nb, v)), 0.0, 1.0), 3.0) * (0.3 + 0.7 * wrapped);
    c += key * (0.25 + 0.75 * albedo) * sheen * 0.3 * enh_rim_spec.x * ck;
  }
  float wet = clamp(enh_wet * tune_cloth_wet, 0.0, 1.0);
  return wet > 0.0 ? wet_cloth(c, nb, l, v, key, clamp(enh_ambient, 0.0, 1.0), rough_map, wet) : c;
}

vec4 sample_tex(vec2 coord, uint unit) {
  return texture(tex_T0, coord);
}

void main() {
  // (ahead of the discard: derivatives aren't defined for the pixels it drops)
  vec3 p_dx = dFdx(enh_pos), p_dy = dFdy(enh_pos);
  vec2 st_dx = dFdx(tex_coord), st_dy = dFdy(tex_coord);
  // 0x1 is tcc
  // 0x2 is decal
  // 0x4 is fog

  if (warp_sample_mode == 1 || gfx_hack_no_tex == 0) {
    vec4 T0 = sample_tex(tex_coord.xy, tex_info.x);
    if ((tex_info.y & 1u) == 0) {
      if ((tex_info.y & 2u) == 0) {
        // modulate + no tcc
        color.rgb = fragment_color.rgb * T0.rgb;
        color.a = fragment_color.a;
      } else {
        // decal + no tcc
        color.rgb = T0.rgb * 0.5;
        color.a = fragment_color.a;
      }
    } else {
      if ((tex_info.y & 2u) == 0) {
        // modulate + tcc
        color = fragment_color * T0;
      } else {
        // decal + tcc
        color.rgb = T0.rgb * 0.5;
        color.a = T0.a;
      }
    }
    color *= 2;
  } else {
    if ((tex_info.y & 1u) == 0) {
      if ((tex_info.y & 2u) == 0) {
        // modulate + no tcc
        color.rgb = fragment_color.rgb;
        color.a = fragment_color.a * 2;
      } else {
        // decal + no tcc
        color.rgb = vec3(1);
        color.a = fragment_color.a * 2;
      }
    } else {
      if ((tex_info.y & 2u) == 0) {
        // modulate + tcc
        color = fragment_color;
      } else {
        // decal + tcc
        color.rgb = vec3(0.5);
        color.a = 1.0;
      }
    }
  }
  color.rgb *= color_mult;

  if (color.a < alpha_reject) {
    discard;
  }
  // Enhanced: Jak 3's cloth: a 0.52 long normal marks it (its direction unused)
  enh_normal_out = enh_cloth != 0 ? vec4(0.5, 0.5 + 0.26, 0.5, 1.0) : vec4(0.0);
  if (enh_cloth == 2) {
    vec3 nb;
    color.rgb = cloth_shade(color.rgb, gfx_hack_no_tex == 0 ? texture(tex_T0, tex_coord).rgb : vec3(0.5),
                            p_dx, p_dy, st_dx, st_dy, nb);
    enh_normal_out = vec4(nb * enh_cloth_tag * 0.5 + 0.5, 1.0);
  }
  if ((tex_info.y & 4u) != 0) {
    color.xyz = mix(color.xyz, fog_color.rgb, clamp(fog_color.a * fog, 0, 1));
  }
}
