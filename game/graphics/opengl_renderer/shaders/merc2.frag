#version 410 core

layout (location = 0) out vec4 color;
layout (location = 1) out vec4 enh_normal_out;  // Enhanced: world normal, a = 0 for none
layout (location = 2) out vec4 enh_albedo_out;  // Enhanced: texture color before the baked light, a: that light / 2 (0: none)
in vec4 vtx_color;
in vec2 vtx_st;
in float fog;

uniform sampler2D tex_T0;
uniform sampler2D tex_relief;  // Enhanced: a remade texture's own relief map (docs/ai-textures.md)

uniform vec4 fog_color;
uniform int ignore_alpha;
uniform vec4 light_dir0_fade;
uniform vec4 light_dir1_fade_en;

uniform int decal_enable;

uniform int gfx_hack_no_tex;

in vec3 vtx_nrm;
in vec3 vtx_key;
in vec3 vtx_view;
in vec3 vtx_key_color;
in vec3 enh_ambient;
in vec3 enh_pos;
uniform mat3 enh_world_to_view;
uniform vec2 enh_rim_spec;  // Enhanced: rim light, highlight strength (0 = vanilla)
uniform float enh_wet;      // Enhanced: rain on the characters (0 = dry)
uniform float tune_cloth_wet_body = 1.0;  // the worn cloth wet as the simulated (0: the skin's glint on it too)
uniform int enh_cloth;      // Enhanced: see-through cloth, shown as the game draws it (no post)
uniform float enh_char;     // Enhanced: strength of the relief and materials (0 = off, as without them)
uniform int enh_mat;        // Enhanced: the part's material (EnhancedMaterials.h; 0 = as without it)
uniform int enh_sleeve;     // Enhanced: skin with blue fabric painted beside it (Jak's arm): wet as cloth there
uniform int enh_lava;       // Enhanced: lava (Jak 1's lakes and falls are models): the composite keeps its light at night
uniform float enh_eye_lid;  // Enhanced: an eye's eyelid reaches down to this v of its texture (0 = open)
uniform int enh_relief;     // Enhanced: tex_relief is 0 none, 1 a normal map, 2 a height map,
                            // 3 a PBR map; +4: 1 or 2 lit as PBR, with the material's own roughness

const int MAT_SKIN = 1;
const int MAT_HAIR = 2;
const int MAT_METAL = 3;
const int MAT_LEATHER = 4;
const int MAT_CLOTH = 5;
const int MAT_FUR = 6;
const int MAT_EYE = 7;
const int MAT_LENS = 8;
const int MAT_LAMP = 9;  // a lamp, a lit sign on a prop: written 0.2 long, the composite lights it at night
// the relief's height per material: faces have lines painted on them, glass has none
uniform float enh_fade_in = 1.0;  // Enhanced: the level just drawn dithers in (Merc2, fg.fade_in)
float enh_fade_dither() {
  ivec2 p = ivec2(gl_FragCoord.xy) & 3;
  // (tfrag3.frag's 4x4 Bayer matrix, by bit math)
  int q = p.x ^ p.y;
  int m = ((q & 1) << 3) | ((p.y & 1) << 2) | (q & 2) | ((p.y & 2) >> 1);
  return (float(m) + 0.5) / 16.0;
}
const float BUMP_K[10] = float[10](0.0, 0.6, 1.0, 0.7, 1.0, 1.0, 1.0, 0.0, 0.0, 0.0);
// true PBR (enh_relief 3): the maps' relief on characters, the roughness per material (default, skin,
// hair, metal, leather, cloth, fur, eye, lens, lamp) and how far the map moves it, the reflectance
// head-on (metal: its own color)
const float PBR_CHAR_K = 1.0;
const float PBR_CHAR_R[10] = float[10](0.55, 0.5, 0.45, 0.3, 0.45, 0.85, 0.8, 0.1, 0.05, 0.5);
const float PBR_CHAR_F0[10] = float[10](0.04, 0.028, 0.046, 1.0, 0.04, 0.04, 0.04, 0.025, 0.04, 0.04);
const float PBR_CHAR_SPEC = 1.1;

// GGX (Trowbridge-Reitz), Smith visibility (Schlick-GGX), Schlick Fresnel: the highlight's share
// of the light (times n.l), for the view-space n, l, v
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

// cloth in the rain (the same as generic.frag's, for the simulated): it drinks the water, darker and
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

void main() {
  enh_albedo_out = vec4(0.0);
  // (here, ahead of the discard: derivatives aren't defined for the pixels it drops)
  vec2 st_dx = dFdx(vtx_st);
  vec2 st_dy = dFdy(vtx_st);
  vec3 p_dx = -dFdx(enh_pos);
  vec3 p_dy = -dFdy(enh_pos);
  if (enh_fade_in < 1.0 && enh_fade_in <= enh_fade_dither()) {
    discard;
  }

  vec4 T0 = vec4(1.0);
  if (gfx_hack_no_tex == 0) {
    T0 = texture(tex_T0, vtx_st);
    // all merc is tcc=rgba and modulate
    if (decal_enable == 0) {
      color = vtx_color * T0 * 2;
    } else {
      color = T0;
    }
    color.a *= 2;
  } else {
    color.rgb = vtx_color.rgb;

    if (decal_enable == 0) {
      color.a = vtx_color.a * 2;
    } else {
      color.a = 1;
    }
  }

  if (light_dir1_fade_en.w > 0) {
    color.a = light_dir0_fade.w;
  } else if (light_dir1_fade_en.w < 0) {
    color.a *= light_dir0_fade.w;
  }


  if (ignore_alpha == 0 && color.w < 0.128) {
    discard;
  }

  // Enhanced: relief from the texture's brightness, the height 1.2 cm at its most (Mikkelsen's
  // derivative bump). World space, tilting the smooth normal by bump_g; each of the three heights is
  // its own fetch, so a pixel's slope isn't shared with its 2x2 block
  vec3 bump_g = vec3(0.0);
  int relief = enh_relief & 3;
  float pbr_r = enh_relief > 4 ? 0.5 : -1.0;  // (the PBR map's roughness, 0.5 = the material's own; -1: none)
  float nrm_len = length(vtx_nrm);
  if (enh_char > 0.0 && (enh_mat > 0 || relief != 0) && gfx_hack_no_tex == 0 && decal_enable == 0 &&
      nrm_len > 0.1) {
    // (none far off, where it would only shimmer: 8 to 25 m. None at a cutout's edge either: its
    // see-through texels hold any color)
    float k = enh_char * (relief != 0 ? 1.0 : BUMP_K[enh_mat]) * (1.0 - smoothstep(32768.0, 102400.0, length(enh_pos))) *
              (ignore_alpha != 0 ? 1.0 : smoothstep(0.064, 0.2, T0.a));
    if (k > 0.001) {
      const vec3 lum = vec3(0.3, 0.59, 0.11);
      vec3 N = transpose(enh_world_to_view) * (vtx_nrm / nrm_len);
      vec3 r1 = cross(p_dy, N);
      vec3 r2 = cross(N, p_dx);
      float det = dot(p_dx, r1);
      if (abs(det) > 0.01) {
        if (relief == 1 || relief == 3) {
          // a normal map: the picture's axes on the surface (v runs down the picture, green up it)
          vec3 m = textureGrad(tex_relief, vtx_st, st_dx, st_dy).xyz * 2.0 - 1.0;
          if (relief == 3) {
            // (the HD texture's PBR map, EnhancedPbr.h: x, y, the roughness in b; z rebuilt, the
            // relief scaled by the part's material)
            pbr_r = m.z * 0.5 + 0.5;
            m.xy *= PBR_CHAR_K * BUMP_K[enh_mat > 0 && enh_mat < 10 ? enh_mat : 0] + (enh_mat == 0 ? PBR_CHAR_K * 0.7 : 0.0);
            m.z = sqrt(max(1.0 - dot(m.xy, m.xy), 0.05));
          }
          vec3 axis_u = (r1 * st_dx.x + r2 * st_dy.x) * sign(det);
          vec3 axis_v = (r1 * st_dx.y + r2 * st_dy.y) * sign(det);
          float axis_k = inversesqrt(max(max(dot(axis_u, axis_u), dot(axis_v, axis_v)), 1e-12));
          vec3 w = normalize(axis_u * axis_k * m.x - axis_v * axis_k * m.y + N * max(m.z, 0.05));
          bump_g = (N - w / max(dot(w, N), 0.2)) * k;
        } else {
          // the heights: the map's own, or the picture's brightness
          float h0, hx, hy;
          if (relief == 2) {
            h0 = textureGrad(tex_relief, vtx_st, st_dx, st_dy).r;
            hx = textureGrad(tex_relief, vtx_st + st_dx, st_dx, st_dy).r;
            hy = textureGrad(tex_relief, vtx_st + st_dy, st_dx, st_dy).r;
          } else {
            // (from a softer read of the picture, over a wider step: its finest marks and noise are
            // paint, not shape, as relief they crumpled smooth parts like paper)
            vec2 sx = st_dx * 3.0, sy = st_dy * 3.0;
            h0 = dot(textureGrad(tex_T0, vtx_st, sx, sy).rgb, lum);
            hx = dot(textureGrad(tex_T0, vtx_st + sx, sx, sy).rgb, lum);
            hy = dot(textureGrad(tex_T0, vtx_st + sy, sx, sy).rgb, lum);
            hx = h0 + (hx - h0) / 3.0;
            hy = h0 + (hy - h0) / 3.0;
          }
          // (1.2 cm = 49 game units; the positions are in game units too, so this is a plain slope)
          bump_g = ((hx - h0) * r1 + (hy - h0) * r2) * 49.0 * k / det;
        }
        bump_g -= N * dot(bump_g, N);
        // (held back: at grazing angles a pixel spans so much that the slope explodes. A normal map
        // says outright how steep it means to be)
        float g_max = relief == 1 || relief == 3 ? 1.5 : 0.6;
        float g_len = length(bump_g);
        if (g_len > g_max) {
          bump_g *= g_max / g_len;
        }
      }
    }
  }
  // the bumped normal in the view space the lights are in
  vec3 nb = normalize(vtx_nrm / nrm_len - enh_world_to_view * bump_g);

  // Enhanced: the normal for the post pass (world), as the levels write it: the smooth one (view
  // space here) where it stays near the triangle's own face, else the face's
  {
    vec3 f = cross(p_dx, p_dy);
    float flen = length(f);
    vec3 sn = transpose(enh_world_to_view) * vtx_nrm;
    float len = length(sn);
    vec3 n = vec3(0.0);
    if (flen > 0.0) {
      f /= flen;
      float d = len > 0.1 ? dot(sn / len, f) : 0.0;
      // (blended, not switched: a hard switch drew the lights' highlights as sharp patches)
      n = len > 0.1 ? normalize(mix(f, sn / len * sign(d), smoothstep(0.6, 0.85, abs(d)))) : f;
    }
    // (0.45 long: a character, so the composite spares it the land's late-afternoon deepening and
    // the sun relight's dark side; the game lights characters by its own lights)
    // (cloth is one face, seen from both sides: its normal always toward the camera, from behind too)
    if (enh_cloth != 0 && flen > 0.0 && dot(n, transpose(enh_world_to_view) * normalize(vtx_view)) < 0.0) {
      n = -n;
    }
    // (with the relief. It's raised along the model's outside: n may be the other way, see sign(d))
    if (flen > 0.0 && bump_g != vec3(0.0)) {
      n = normalize(n - bump_g * (dot(n, sn) < 0.0 ? -1.0 : 1.0));
    }
    // (0.52: see-through cloth, the composite puts the game's own color back over it; 0.36: a
    // character kept dry, enh_wet < 0: hover vehicles, the composite's rain skips it; 0.48: lava)
    enh_normal_out = flen > 0.0 ? vec4(n * (enh_mat == MAT_LAMP ? 0.2 : (enh_cloth != 0 ? 0.52 : (enh_wet < 0.0 ? 0.36 : (enh_lava != 0 ? 0.48 : 0.45)))) * 0.5 + 0.5, 1.0) : vec4(0.0);
  }

  // Enhanced: the relief in the key light, where the surface isn't already turned away from it
  if (bump_g != vec3(0.0) && length(vtx_key) > 0.01) {
    vec3 n = normalize(vtx_nrm);
    vec3 l = normalize(vtx_key);
    float key_lum = min(dot(clamp(vtx_key_color, 0.0, 1.5), vec3(0.3, 0.59, 0.11)) * 1.5, 1.0);
    color.rgb *= 1.0 + clamp(dot(nb, l) - dot(n, l), -0.35, 0.35) * 0.9 * key_lum *
                           smoothstep(-0.4, 0.2, dot(n, l));
  }

  // Enhanced: a rim of the key light around the silhouette, brighter on the lit side, and a soft
  // highlight (Blinn) from it. The relief goes into the highlight and the soft light past the
  // terminator; the rims keep the smooth normal, they draw the silhouette and would only sparkle
  if (decal_enable == 0 && (enh_rim_spec.x > 0.0 || enh_rim_spec.y > 0.0) && length(vtx_key) > 0.01) {
    vec3 n = normalize(vtx_nrm);
    vec3 v = normalize(vtx_view);
    vec3 l = normalize(vtx_key);
    float ndl = max(dot(n, l), 0.0);
    float rim = pow(1.0 - clamp(abs(dot(n, v)), 0.0, 1.0), 3.0) * (0.35 + 0.65 * ndl);
    float ndl_b = max(dot(nb, l), 0.0);
    // what each material makes of the highlight and of the soft light below
    float c = clamp(enh_char, 0.0, 1.0);
    float sp_pow = 40.0, sp_k = 1.0, wrap_k = 1.0;
    vec3 sp_col = 0.3 + 0.7 * color.rgb;
    vec3 wrap_tint = vec3(1.0, 0.55, 0.4);
    vec3 albedo = clamp(T0.rgb * 2.0, 0.0, 1.0);
    if (c > 0.0) {
      if (enh_mat == MAT_SKIN) {  // soft and broad, and the light scatters further under it
        sp_pow = mix(40.0, 14.0, c);
        sp_k = mix(1.0, 0.55, c);
        wrap_k = mix(1.0, 1.9, c);
        wrap_tint = mix(wrap_tint, vec3(1.0, 0.45, 0.3), c);
      } else if (enh_mat == MAT_HAIR) {  // the strands' own highlight comes below
        sp_k = mix(1.0, 0.25, c);
      } else if (enh_mat == MAT_METAL) {  // tight, bright, the metal's own color
        sp_pow = mix(40.0, 90.0, c);
        sp_k = mix(1.0, 1.7, c);
        sp_col = mix(sp_col, albedo * 1.3 + 0.05, c);
        wrap_k = mix(1.0, 0.5, c);
      } else if (enh_mat == MAT_LEATHER) {
        sp_pow = mix(40.0, 26.0, c);
        sp_k = mix(1.0, 0.8, c);
        wrap_k = mix(1.0, 0.8, c);
      } else if (enh_mat == MAT_CLOTH) {
        sp_pow = mix(40.0, 12.0, c);
        sp_k = mix(1.0, 0.15, c);
        wrap_k = mix(1.0, 1.1, c);
      } else if (enh_mat == MAT_FUR) {
        sp_pow = mix(40.0, 10.0, c);
        sp_k = mix(1.0, 0.1, c);
        wrap_k = mix(1.0, 1.25, c);
      } else if (enh_mat == MAT_LENS) {  // glass: a small hard glint of pure light
        sp_pow = mix(40.0, 220.0, c);
        sp_k = mix(1.0, 2.2, c);
        sp_col = mix(sp_col, vec3(1.0), c);
        wrap_k = mix(1.0, 0.3, c);
      } else if (enh_mat == MAT_EYE) {
        sp_pow = mix(40.0, 90.0, c);
        sp_k = mix(1.0, 0.5, c);
        sp_col = mix(sp_col, vec3(1.0), c);
        wrap_k = mix(1.0, 0.5, c);
      }
    }
    float spec = pow(max(dot(nb, normalize(l + v)), 0.0), sp_pow) * ndl_b;
    vec3 key = clamp(vtx_key_color, 0.0, 1.5);
    if (pbr_r >= 0.0 && c > 0.0) {
      // true PBR (the HD texture's map): GGX from the key light, the roughness the material's own
      // moved by the map's, metal tinted by its color; the light it reflects leaves the diffuse
      int mi = enh_mat >= 0 && enh_mat < 10 ? enh_mat : 0;
      float rough = clamp(PBR_CHAR_R[mi] + (pbr_r - 0.5) * 0.6, 0.04, 1.0);
      vec3 f0 = enh_mat == MAT_METAL ? albedo * 0.9 + 0.05 : vec3(PBR_CHAR_F0[mi]);
      float fv = pow(1.0 - clamp(abs(dot(nb, v)), 0.0, 1.0), 5.0);
      color.rgb *= 1.0 - (max(1.0 - rough, PBR_CHAR_F0[mi]) - PBR_CHAR_F0[mi]) * fv * (enh_mat == MAT_METAL ? 0.0 : 1.0) * c;
      vec3 g = pbr_ggx(nb, l, v, rough, f0) * 3.14159 * PBR_CHAR_SPEC;
      g /= 1.0 + max(g.r, max(g.g, g.b)) * 0.4;
      color.rgb += key * (rim * enh_rim_spec.x * 0.5) + key * g * enh_rim_spec.y * c;
      color.rgb += key * spec * enh_rim_spec.y * sp_k * sp_col * (1.0 - c);
    } else {
      color.rgb += key * (rim * enh_rim_spec.x * 0.5 + spec * enh_rim_spec.y * sp_k * sp_col);
    }
    // soft light past the terminator, warm like light scattered under skin and cloth (the game's
    // own light stops hard where the surface turns away)
    float wrap = clamp((dot(nb, l) + 0.45) / 1.45, 0.0, 1.0) - ndl_b;
    color.rgb += color.rgb * key * wrap * wrap_tint * 0.35 * enh_rim_spec.x * wrap_k;
    // and the shadow side catches the sky: a cool rim from the ambient light
    float back = pow(1.0 - clamp(abs(dot(n, v)), 0.0, 1.0), 2.5) * (1.0 - ndl);
    color.rgb += clamp(enh_ambient, 0.0, 1.0) * back * 0.35 * enh_rim_spec.x;

    // and what only some materials have
    if (c > 0.0 && enh_mat > 0) {
      float nv = clamp(abs(dot(nb, v)), 0.0, 1.0);
      vec3 amb = clamp(enh_ambient, 0.0, 1.0);
      // a sky to reflect: dark below the horizon, toward the key light's color above. (the ambient
      // light and key color are all this shader knows of what's around)
      vec3 sky_r = reflect(-v, nb);
      float sky_up = dot(sky_r, enh_world_to_view * vec3(0.0, 1.0, 0.0));
      vec3 sky = mix(amb * 0.5, mix(amb, key, 0.6) * 1.2, smoothstep(-0.2, 0.6, sky_up));
      float wrapped = clamp((dot(nb, l) + 0.5) / 1.5, 0.0, 1.0);
      if (enh_mat == MAT_HAIR) {
        // Kajiya-Kay: a band across the strands, which run along the texture's v (the tangent from
        // its derivative, in the view space). Two lobes: the light's own, and a broader one colored
        // by the hair, shifted toward the root. Where v has no direction here, the plain highlight
        vec3 r1 = enh_world_to_view * cross(p_dy, transpose(enh_world_to_view) * nb);
        vec3 r2 = enh_world_to_view * cross(transpose(enh_world_to_view) * nb, p_dx);
        vec3 t = r1 * st_dx.y + r2 * st_dy.y;
        float t_len = length(t);
        if (t_len > 0.0) {
          t /= t_len;
          vec3 h = normalize(l + v);
          float th1 = dot(normalize(t + nb * 0.12), h);
          float th2 = dot(normalize(t - nb * 0.2), h);
          float strand = pow(max(1.0 - th1 * th1, 0.0), 60.0) * 0.8;
          vec3 strand2 = (0.4 + 0.6 * albedo) * pow(max(1.0 - th2 * th2, 0.0), 14.0) * 0.45;
          color.rgb += key * wrapped * (strand + strand2) * enh_rim_spec.y * c;
        }
      } else if (enh_mat == MAT_METAL) {
        float f = 0.3 + 0.7 * pow(1.0 - nv, 3.0);
        color.rgb = color.rgb * (1.0 - 0.15 * c) + sky * (albedo * 0.85 + 0.1) * f * 0.6 * enh_rim_spec.y * 2.0 * c;
      } else if (enh_mat == MAT_LEATHER) {
        color.rgb += sky * (albedo * 0.5 + 0.1) * pow(1.0 - nv, 3.0) * 0.5 * c;
      } else if (enh_mat == MAT_CLOTH || enh_mat == MAT_FUR) {
        // the fibers along the edge catch the light from behind them
        float sheen = pow(1.0 - nv, enh_mat == MAT_FUR ? 2.0 : 3.0) * (0.3 + 0.7 * wrapped);
        color.rgb += key * (0.25 + 0.75 * albedo) * sheen * (enh_mat == MAT_FUR ? 0.5 : 0.3) * enh_rim_spec.x * c;
      } else if (enh_mat == MAT_LENS) {
        float f = 0.04 + 0.96 * pow(1.0 - nv, 5.0);
        color.rgb += sky * (0.25 + f) * 0.8 * c;
      }
    }
  }

  // Enhanced: wet in the rain: darker cloth and skin, a tight bright highlight from the key light
  // and the grey sky caught on what faces up and at grazing angles
  if (decal_enable == 0 && enh_wet > 0.0 && length(vtx_key) > 0.01) {
    vec3 n = nb;
    vec3 v = normalize(vtx_view);
    vec3 l = normalize(vtx_key);
    // cloth by its material, or the blue of a painted sleeve (Dark Jak's skin beside it stays under 1.25)
    float cloth = enh_mat == MAT_CLOTH ? 1.0 :
                  enh_sleeve != 0 ? smoothstep(1.25, 1.4, (T0.b + 0.01) / (T0.r + 0.01)) : 0.0;
    cloth *= clamp(tune_cloth_wet_body, 0.0, 1.0);
    vec3 fabric = vec3(0.0);
    if (cloth > 0.0) {
      fabric = wet_cloth(color.rgb, n, l, v, clamp(vtx_key_color, 0.0, 1.5), clamp(enh_ambient, 0.0, 1.0),
                         pbr_r >= 0.0 ? pbr_r : 0.5, min(enh_wet, 1.0));
    }
    float ndl = max(dot(n, l), 0.0);
    float fres = pow(1.0 - clamp(abs(dot(n, v)), 0.0, 1.0), 4.0);
    color.rgb *= 1.0 - 0.22 * enh_wet;
    float spec = pow(max(dot(n, normalize(l + v)), 0.0), 120.0) * ndl;
    color.rgb += clamp(vtx_key_color, 0.0, 1.5) * spec * 0.9 * enh_wet;
    color.rgb += (clamp(enh_ambient, 0.0, 1.0) * 0.6 + 0.06) * fres * 0.5 * enh_wet;
    color.rgb = mix(color.rgb, fabric, cloth);
  }

  // Enhanced: live eyes. The eye's mesh spans its whole texture, u and v 0..1 (the EyeRenderer's
  // picture, or the eye's own), v downward and u the same way on both eyes, so one spot in the UVs
  // catches the same light in both. Below the eyelid only: the lid is painted into the texture and
  // closes over all this when he blinks
  if (enh_char > 0.0 && enh_mat == MAT_EYE && length(vtx_key) > 0.01) {
    float c = clamp(enh_char, 0.0, 1.0);
    vec2 e = vtx_st - 0.5;
    float px = max(length(st_dx), length(st_dy));
    float open = smoothstep(enh_eye_lid, enh_eye_lid + 0.06, vtx_st.y);
    // depth: darker toward the eye's corners and in the shade of the upper lid
    float depth = (1.0 - 0.35 * smoothstep(0.3, 0.72, length(e))) *
                  (1.0 - 0.3 * (1.0 - smoothstep(0.0, 0.18, vtx_st.y - enh_eye_lid)));
    color.rgb *= mix(1.0, depth, c * open);
    vec3 key = clamp(vtx_key_color, 0.0, 1.5);
    vec3 amb = clamp(enh_ambient, 0.0, 1.0);
    vec3 n = normalize(vtx_nrm);
    vec3 v = normalize(vtx_view);
    // the sky faintly on the eye's wet surface
    float up = dot(reflect(-v, n), enh_world_to_view * vec3(0.0, 1.0, 0.0));
    vec3 sky = mix(amb * 0.5, mix(amb, key, 0.5), smoothstep(-0.2, 0.6, up));
    color.rgb += sky * pow(1.0 - clamp(abs(dot(n, v)), 0.0, 1.0), 3.0) * 0.35 * c * open;
    // the catchlight, upper right on the iris. Smaller than a pixel from afar: fainter, not blinking
    const float r = 0.07;
    float soft = max(0.02, px);
    float spot = (1.0 - smoothstep(r - soft, r + soft, length(vtx_st - vec2(0.6, 0.36)))) *
                 min(1.0, (r / max(px, 0.0001)) * (r / max(px, 0.0001)));
    color.rgb += (key * 1.2 + amb * 0.25) * spot * c * open;
  }

   color.xyz = mix(color.xyz, fog_color.rgb, clamp(fog_color.a * fog, 0, 1));
}
