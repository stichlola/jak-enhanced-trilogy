#version 410 core

// Enhanced: the sea bed through the shallows (EnhancedSeabed.h), blended over the game's sea

out vec4 color;
in vec2 tex_coord;

uniform sampler2D bed_color;
uniform sampler2D bed_depth;        // 0: no ground under the sea there
uniform sampler2D far_depth;        // right after the mid/far ocean
uniform sampler2DArray near_depth;  // the scene before the near ocean (0) and with its surface (1)
uniform vec4 proj;                  // a, b, fx, fy (see enh_ssao.frag)
uniform vec3 right_view;
uniform vec3 up_view;
uniform vec3 fwd_view;
uniform vec3 cam_pos;
uniform float seconds;
uniform float night;
uniform int fill_pass;  // 1, 2: only the depth of the sea's surface put right, see main

uniform float tune_shallow_clear = 2.2;  // m: the bed's share falls to a third at this depth
uniform float tune_shallow_wave = 0.10;  // m: how far the edge wanders in and out (off the triangles)
uniform float tune_shallow_foam = 0.55;  // the foam at the edge
uniform vec3 tune_shallow_tint = vec3(0.42, 1.04, 1.06);  // the bed under a meter or more of water
uniform float tune_shallow_dbg = 0.0;    // 1: the water's depth, 2: where it's the near ocean

float hash(vec2 p) {
  vec3 q = fract(vec3(p.xyx) * 0.1031);
  q += dot(q, q.yzx + 33.33);
  return fract((q.x + q.y) * q.z);
}

float noise(vec2 p) {
  vec2 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(hash(i), hash(i + vec2(1, 0)), f.x),
             mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), f.x), f.y);
}

vec3 view_pos(float d) {
  float z = proj.y / (d * 2.0 - 1.0 - proj.x);
  vec2 ndc = tex_coord * 2.0 - 1.0;
  return vec3(ndc.x * z / proj.z, ndc.y * z / proj.w, z);
}

// where the sea stands now, m: level (0), coming and going with small waves. The edge is where the sand
// crosses this, so it follows neither the near ocean's cells nor its waves' big triangles
float sea_level(vec2 at) {
  float wave = noise(at * 0.45 + seconds * 0.12) * 0.6 + noise(at * 1.7 - seconds * 0.2) * 0.4;
  return tune_shallow_wave * ((wave - 0.5) * 1.4 + 0.35 * sin(seconds * 0.7 + at.x * 0.3 + at.y * 0.2));
}

void main() {
  gl_FragDepth = 0.0;
  float bed = texture(bed_depth, tex_coord).r;
  if (bed <= 1e-7 || cam_pos.y < 0.0) {
    discard;
  }
  vec3 b = view_pos(bed);
  vec2 at = (vec2(dot(right_view, b), dot(fwd_view, b)) + cam_pos.xz) / 4096.0;
  float ground = (dot(up_view, b) + cam_pos.y) / 4096.0;
  float level = sea_level(at);
  float depth = level - ground;
  float dist = length(b) / 4096.0;

  if (fill_pass != 0) {
    // the depth of the sea's surface put right for the composite. 1: the near ocean's mesh leaves whole
    // cells out along the beaches though the sand there lies under the sea: filled; 2: where a wave of
    // that mesh stands over sand above the level: none
    if (dist > 90.0 || (fill_pass == 1) != (depth > 0.0)) {
      discard;
    }
    if (fill_pass == 2) {
      gl_FragDepth = bed;  // (the ground itself: not water, and no change where it was dry)
    } else {
      vec2 ndc = tex_coord * 2.0 - 1.0;
      float down = min(dot(up_view, vec3(ndc.x / proj.z, ndc.y / proj.w, 1.0)), -1e-6);
      float z = (level * 4096.0 - cam_pos.y) / down;
      gl_FragDepth = 0.5 * (proj.x + proj.y / z + 1.0);
    }
    color = vec4(0.0);
    return;
  }

  float scene = texture(near_depth, vec3(tex_coord, 0.0)).r;
  float surf = texture(near_depth, vec3(tex_coord, 1.0)).r;
  float far_sea = texture(far_depth, tex_coord).r;
  bool near_sea = abs(surf - scene) > 1e-7;
  bool mid_sea = abs(scene - far_sea) <= 1e-7;
  // (something in front of the ground: a rock, a hut, Jak or a fish in the water: as the game shows it)
  if (!mid_sea && b.z - view_pos(scene).z > 0.05 * 4096.0 + 0.003 * b.z) {
    discard;
  }
  if (depth <= 0.0 && !near_sea && !mid_sea) {
    discard;  // dry sand
  }
  // (far off only over the sea the game drew: the fill ends there)
  if (dist > 90.0 && !near_sea && !mid_sea) {
    discard;
  }
  float d = depth;
  // (seen at a low angle the light goes through more water)
  float slant = 1.0 / max(-dot(normalize(b), up_view), 0.2);
  float way = max(d, 0.0) * mix(1.0, slant, 0.25);
  float share = exp(-way / tune_shallow_clear);
  // (all ours in the first half meter: over the cells the game left out there's only its dry sand)
  share = mix(1.0, share, smoothstep(0.4, 1.4, way));
  // the wet sand, then turquoise as the water takes the red out
  vec3 c = texture(bed_color, tex_coord).rgb;
  // (as dark at the edge as the composite's wet sand on the dry side. The sand's yellow goes too: times
  // turquoise it turned green)
  float under = 1.0 - exp(-way / 0.6);
  float l = dot(c, vec3(0.3, 0.59, 0.11));
  float wet = 1.0 - smoothstep(0.0, 0.3, ground - 0.085);
  wet *= step(0.0, depth);  // (above the edge the composite wets it)
  c = mix(c * mix(vec3(1.0), vec3(0.64, 0.64, 0.66), wet * wet), l * tune_shallow_tint, under);
  // a thin torn line of foam where the water ends, and a fainter one behind it
  float lace = smoothstep(0.3, 0.7, noise(at * 5.0 + seconds * 0.15) * 0.6 + noise(at * 11.0 - seconds * 0.1) * 0.4);
  float line = smoothstep(0.0, 0.025, d) * (1.0 - smoothstep(0.03, 0.11, d));
  float second = smoothstep(0.17, 0.22, d) * (1.0 - smoothstep(0.23, 0.3, d)) * 0.45;
  float foam = (line + second) * mix(0.35, 1.0, lace) * tune_shallow_foam * (1.0 - smoothstep(60.0, 160.0, dist));
  c = mix(c, vec3(0.93, 0.97, 0.95) * mix(1.0, 0.25, night), foam);
  color = vec4(c, max(share, foam));
  if (tune_shallow_dbg > 1.5) {
    color = vec4(near_sea ? 1.0 : 0.0, 0.2, near_sea ? 0.0 : 1.0, 1.0);
  } else if (tune_shallow_dbg > 0.5) {
    color = vec4(vec3(clamp(depth / 5.0, 0.0, 1.0)), 1.0);
  }
}
