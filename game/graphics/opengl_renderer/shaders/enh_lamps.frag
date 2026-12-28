#version 430 core

// Jak Enhanced Trilogy: the lamps' light for the Performance preset (EnhancedPost::draw_lamps_lite).
//
// That preset makes no depth copy for the composite, so the composite's loop over the lights never
// ran and Haven's streets were black at night. This pass adds up the same lights (EnhLights and the
// light tiles) from a depth copy only it reads: the composite still takes the picture for one
// without depth, so its morning veil and its stars over the buildings stay away.
// The same falloff and wrap as the composite's lamps; no shadows (nor at Medium), no highlights, no
// glow in the air.
//
// It goes to the composite in the indirect light's place (unit 7, free without the occlusion), which
// does c += gi * (0.35 + c): divided by that here, a lamp lights as at Medium, c += (c + 0.12) * added.

uniform sampler2D tex_T0;          // the scene
uniform highp usampler2D tex_T28;  // the light tiles (enh_composite.frag, light_tile_read)
uniform sampler2D tex_T40;         // the scene's depth
uniform sampler2D tex_T41;         // the game's world normals (black: none this frame)

layout(std140, binding = 3) uniform EnhLights {  // (as enh_composite.frag's)
  vec4 light_pos[160];
  vec4 light_color[160];
  vec4 light_share[160];
  vec4 sign_quad[96];
  uvec4 light_fx_bits;
};
uniform vec4 proj;             // a, b, fx, fy (see enh_ssao.frag)
uniform mat3 view_to_world;
uniform vec3 up_view;
uniform float light_tiles_on;  // (enh_composite.frag's bits)
uniform int light_words;       // how many words of 32 lights are in use (1..5)
uniform float out_max;         // the light written as 1 (the picture's format ends there)
uniform float night;           // how dark the night is, though it isn't drawn darker here
uniform int spot_count;        // vehicles' headlights: view space + strength, the way they point
uniform vec4 spot_pos[8];
uniform vec4 spot_dir[8];
uniform vec4 lantern;          // Jak's lantern in the desert at night: view space, strength
uniform float tune_fire_floor = 3.0;  // (as enh_composite.frag's)
uniform float tune_fire_floor_gain = 0.3;
uniform float tune_glow_self = 1.0;
uniform float tune_night_lamp_cool = 1.0;
uniform float tune_night_lamp_lo = 0.15;
uniform float tune_night_lamp_hi = 0.9;
uniform float tune_lantern_halo = 0.07;

out vec4 color;

vec3 view_pos(vec2 uv, float d) {
  float z = proj.y / (d * 2.0 - 1.0 - proj.x);
  vec2 ndc = uv * 2.0 - 1.0;
  return vec3(ndc.x * z / proj.z, ndc.y * z / proj.w, z);
}

vec3 pos_at(ivec2 px, ivec2 size) {
  px = clamp(px, ivec2(0), size - 1);
  return view_pos((vec2(px) + 0.5) / vec2(size), max(texelFetch(tex_T40, px, 0).r, 1e-6));
}

// the surface's normal in view space, toward the camera: the game's own where it wrote one, else
// from the depth (the neighbor on each axis with the smaller jump)
vec3 normal_at(ivec2 px, ivec2 size, vec3 p) {
  vec4 g = texelFetch(tex_T41, min(px, textureSize(tex_T41, 0) - 1), 0);  // (none: 1x1, black)
  vec3 n = g.rgb * 2.0 - 1.0;
  if (g.a > 0.17 && dot(n, n) <= 1.04) {
    n = normalize(n * view_to_world);  // world -> view (transpose)
  } else {
    vec3 pr = pos_at(px + ivec2(1, 0), size), pl = pos_at(px - ivec2(1, 0), size);
    vec3 pu = pos_at(px + ivec2(0, 1), size), pd = pos_at(px - ivec2(0, 1), size);
    n = normalize(cross(abs(pr.z - p.z) < abs(p.z - pl.z) ? pr - p : p - pl,
                        abs(pu.z - p.z) < abs(p.z - pd.z) ? pu - p : p - pd));
  }
  return dot(n, p) > 0.0 ? -n : n;
}

float sq(float x) {
  return x * x;
}

void main() {
  color = vec4(0.0);
  ivec2 size = textureSize(tex_T40, 0);
  ivec2 px = ivec2(gl_FragCoord.xy);
  vec2 uv = (vec2(px) + 0.5) / vec2(size);
  float d = texelFetch(tex_T40, px, 0).r;
  vec3 added = vec3(0.0), own = vec3(1.0);
  float warm_add = 0.0, flat_add = 0.12;  // (a village's lanterns: enh_composite)

  if (d > 1e-7) {  // (0: the sky)
    vec3 p = view_pos(uv, d);
    // the lights that may reach this pixel: its tile's and its depth slice's together
    ivec2 lt = clamp(ivec2(uv * vec2(32.0, 18.0)), ivec2(0), ivec2(31, 17));
    int zb = clamp(int(floor(log2(max(p.z, 4096.0) / 4096.0) * 4.0)), 0, 31);
    int flags = int(light_tiles_on + 0.5);
    uvec4 ta = texelFetch(tex_T28, lt, 0);
    uvec4 tb = (flags & 8) != 0 ? texelFetch(tex_T28, lt + ivec2(0, 18), 0) : uvec4(0u);
    uint bits[5] = uint[5](ta.r, ta.a, tb.r, tb.g, tb.b);
    if ((flags & 4) != 0) {
      uvec4 za = texelFetch(tex_T28, ivec2(zb, 36), 0);
      bits[0] &= za.r;
      bits[1] &= za.g;
      bits[2] &= za.b;
      bits[3] &= za.a;
      if ((flags & 16) != 0) {
        bits[4] &= texelFetch(tex_T28, ivec2(zb, 37), 0).r;
      }
    }
    if ((bits[0] | bits[1] | bits[2] | bits[3] | bits[4]) != 0u || spot_count > 0) {
      vec3 n = normal_at(px, size, p);
      // (a lit sign's own picture isn't lit by the glow lights, its own among them: enh_composite)
      float glow_keep = 1.0;
      for (uint sbits = tb.a; sbits != 0u && tune_glow_self > 0.0; sbits &= sbits - 1u) {
        int si = findLSB(sbits) * 3;
        vec4 q = sign_quad[si];
        vec3 sx = sign_quad[si + 1].xyz;
        vec3 sy = sign_quad[si + 2].xyz;
        vec3 sn = cross(sx, sy);
        float den = dot(p, sn);
        if (den == 0.0) {
          continue;
        }
        float at = dot(q.xyz, sn) / den;
        vec3 sp = p * at - q.xyz;
        float edge = max(abs(dot(sp, sx)), abs(dot(sp, sy)));
        if (at > 0.0 && at < 1.005 + 820.0 / max(length(p), 1.0)) {
          glow_keep *= 1.0 - min(tune_glow_self, 1.0) * q.w * (1.0 - smoothstep(0.98, 1.02, edge));
        }
      }
      for (int w = 0; w < light_words; w++) {
        for (uint b = bits[w]; b != 0u; b &= b - 1u) {
          int i = findLSB(b) + 32 * w;
          vec4 lp = light_pos[i];
          vec4 lc = light_color[i];
          vec3 to = lp.xyz - p;
          float r = lp.w;
          // (a fire under a roof lights the floor further out: enh_composite)
          float fire_floor = 0.0;
          if (tune_fire_floor > 1.0 && abs(lc.a - 0.25) < 0.1) {
            fire_floor = smoothstep(0.6, 0.9, dot(n, up_view));
            r *= mix(1.0, min(tune_fire_floor, 3.0), fire_floor);
          }
          float d2 = dot(to, to);
          float k = 1.0 - d2 / (r * r);
          if (k <= 0.0) {
            continue;
          }
          k *= 1.0 + tune_fire_floor_gain * fire_floor;
          float ndl = dot(n, to) * inversesqrt(max(d2, 1.0));
          // (a lamp or a flash; a glowing surface, 1.25; a light Jak carries, 1)
          float lit = lc.a < 0.5 || lc.a > 1.5 ? clamp(ndl * 0.85 + 0.15, 0.0, 1.0)
                      : (lc.a > 1.1 ? clamp(ndl * 0.6 + 0.4, 0.0, 1.0) * glow_keep
                                    : clamp(ndl * 0.3 + 0.7, 0.0, 1.0));
          added += lc.rgb * (k * k * lit * 1.35);
          if (abs(lc.a - 0.1) < 0.04 || abs(lc.a - 1.3) < 0.02) {  // (1.3: a neon)
            warm_add += dot(lc.rgb, vec3(0.2126, 0.7152, 0.0722)) * (k * k * lit * 1.35);
          }
        }
      }
      // headlights: the cone and its dim spill (enh_composite, without their shadows)
      for (int i = 0; i < spot_count; i++) {
        vec3 to = spot_pos[i].xyz - p;
        float dist = length(to);
        float dm = dist / 4096.0;
        if (dm >= 100.0) {
          continue;
        }
        vec3 l = to / max(dist, 1.0);
        float facing = dot(-l, spot_dir[i].xyz);
        float cone = smoothstep(0.74, 0.95, facing) + 0.12 * smoothstep(0.4, 0.8, facing);
        float fall = 1.0 / (1.0 + dm * dm / 700.0) * (1.0 - smoothstep(65.0, 100.0, dm)) *
                     (0.4 + 0.6 * smoothstep(2.0, 12.0, dm));
        added += vec3(1.0, 0.9, 0.72) *
                 (cone * fall * clamp(dot(n, l) * 0.85 + 0.15, 0.0, 1.0) * spot_pos[i].w * 4.0);
      }
      // (many lamps together saturate softly. At night the faint outer part of a pool loses its hue
      // toward the moon's, near the lamp the surface shows its own color, warmer: enh_composite)
      warm_add = clamp(warm_add / max(dot(added, vec3(0.2126, 0.7152, 0.0722)), 1e-4), 0.0, 1.0);
      flat_add = mix(0.12, 0.03, night * warm_add);
      added /= 1.0 + mix(0.35, 0.8, night) * max(added.r, max(added.g, added.b));
      float l = dot(added, vec3(0.2126, 0.7152, 0.0722));
      float warm = mix(1.0, smoothstep(tune_night_lamp_lo, tune_night_lamp_hi, l),
                       tune_night_lamp_cool * night);
      warm = mix(warm, 1.0, warm_add);  // (a village's lanterns keep their hue: enh_composite)
      added = mix(l * vec3(0.86, 0.96, 1.12), added, warm);
      own = mix(own, vec3(1.3, 1.05, 0.72), night * warm);
    }
  }

  vec3 c = texelFetch(tex_T0, px, 0).rgb;
  vec3 light = added * (c * own + flat_add);

  // Jak's lantern bulb and its glow (enh_composite, without its dark casing), behind what's in front
  if (lantern.w > 0.0 && lantern.z > 0.5 * 4096.0) {
    vec2 luv = 0.5 * proj.zw * lantern.xy / lantern.z + 0.5;
    float r = length((uv - luv) * vec2(size));
    float core_px = max(2.0, 0.08 * 4096.0 * abs(proj.w) * 0.5 / lantern.z * float(size.y));
    float ld = texelFetch(tex_T40, clamp(ivec2(luv * vec2(size)), ivec2(0), size - 1), 0).r;
    float vis = ld <= 1e-7 || view_pos(luv, ld).z > lantern.z - 0.3 * 4096.0 ? 1.0 : 0.0;
    float bulb = exp(-sq(r / core_px)) * 2.2 * vis;
    float halo = exp(-r / (core_px * 4.0)) * 0.5 + exp(-r / (core_px * 16.0)) * tune_lantern_halo;
    light += (vec3(1.0, 0.82, 0.5) * bulb + vec3(1.0, 0.5, 0.18) * halo * (0.4 + 0.6 * vis)) * lantern.w;
  }

  color = vec4(light / (c + 0.35) / out_max, 1.0);
}
