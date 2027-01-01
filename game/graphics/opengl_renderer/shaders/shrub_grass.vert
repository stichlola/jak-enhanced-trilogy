#version 410 core

// Enhanced: dense grass (EnhancedGrass), in the manner of Ghost of Tsushima's: no meshes, every
// blade is made here from the instance and vertex numbers. The fields are cut into tiles; each
// tile drawn has a level of detail (how many blades, how many segments each). The blades of a
// tile are the first ones of one evenly spread sequence (R2), so a lower level is a subset of a
// higher one: across a level's edge the extra blades shrink away (and the rest widen), nothing
// pops. A blade: a curved strip, wide at the foot, pointed, leaning and bending in the wind's
// travelling gusts, pushed aside by Jak; shrub.frag colors it like the game's grass.

layout (location = 0) in vec4 tile;  // its corner x, z (game units), its level of detail, -

uniform vec4 hvdf_offset;
uniform float fog_constant;
uniform float fog_min;
uniform float fog_max;
uniform vec4 cam_trans;
uniform mat4 pc_camera;
uniform sampler1D tex_T10;  // the level's time of day colors
uniform sampler2D tex_T3;   // the field's floor heights (r, game units; far below: no floor), how lush (g, 0..1)

uniform int enh_blades;         // blades per tile at this level of detail
uniform int enh_segs;           // segments per blade (2 segs + 1 vertices)
uniform float enh_tile;         // tile side (game units)
uniform vec4 enh_field;         // the heights' corner x, z, their side (game units), the water's height
uniform vec4 enh_zone;          // the field's middle x, z, its radius (game units), density 0..1
uniform vec3 enh_counts;        // blades per tile at the three levels
uniform vec3 enh_reach;         // how far each level reaches (game units)
uniform int enh_tod;            // a time of day color of the game's grass there
uniform vec3 enh_base_rgb;      // and its own color
uniform float enh_time;
uniform float enh_wind;
uniform vec4 enh_player;        // Jak (game units), the push's radius
uniform vec4 enh_pushers[8];    // the others near him (enemies, passers-by, vehicles), w: radius
uniform int enh_pusher_count;
uniform sampler2D tex_T4;       // the crush map (EnhancedScenery): where the grass still lies
uniform vec4 enh_crush;         // its corner (world x, z), its size (game units), on
uniform vec4 enh_style;         // the painted grass's look: its height, its blades' width, the wind's bend (times the usual); w: the shore (game units of height above the water's line over which the grass thins and shortens; 0: a hard line)
uniform vec3 enh_grass_color;   // its green
uniform vec3 enh_grass_dry;     // its drier tips
uniform float tune_grass_ground_sat = 1.2;  // (tuning: the floor color's saturation for the blades)
uniform vec4 enh_grass_ground;  // ground-class fields: a tint over the floor's color (rgb), w: how much the blades take each spot's color (the field's b, packed)
// Jak 1's lawns (0: the other games' fields): how bright the blades are over their floor, those whose
// floor isn't in view, their saturation, their ceiling: past it the bright green clipped to yellow
uniform vec4 enh_lawn = vec4(0.0);
uniform vec3 tune_grass_lawn_tint = vec3(1.0);  // (tuning: times the floor's color)
uniform float tune_grass_lawn_blur = 0.01;  // (tuning: their floor's color blurred over this share of the screen's height)
uniform float tune_grass_lawn_steep = 1.6;  // (tuning: the steepest floor they grow on, its rise over its run)
uniform float tune_grass_lawn_up = 0.85;  // (tuning: their normals toward the floor's: lit by the post nearly as the floor)
uniform float tune_grass_lawn_widen = 4.0;  // (tuning: how much wider the far blades get at most, for the ones left out)
uniform float tune_grass_lawn_far = 1.0;  // (tuning: their floor's color blurred more with the distance, past 25 m)
uniform float tune_grass_lawn_blue = 1.25;  // (tuning: how much bluer than their floor's texture the color under them may be; more: a rock's)
uniform float tune_grass_lawn_yellow = 1.05;  // (tuning: how much redder than the lawn around a spot is)
uniform float enh_screen;            // ground-class fields: the frame so far copied (1: blades take the floor's color as drawn under their foot)
uniform sampler2D enh_scene_color;   // its color, mipmapped
uniform sampler2D enh_scene_depth;   // its depth
uniform sampler2D enh_scene_normal;  // its normals (their length: the post's material tag)
uniform float tune_grass_scr_gain = 1.4;  // (tuning: the blades' tips over the floor's color: their mean as bright as the floor, 0.95-1.0)
uniform float tune_grass_scr_lod = 2.5;   // (tuning: how blurred the floor's color is taken, mip level)
uniform float tune_grass_scr_far = 0.8;   // (tuning: the tips' gain at 60 m and more, times scr_gain: seen from the side they cover the feet)
uniform float tune_grass_scr_tol = 1.0;   // (tuning: meters along the view the foot's floor may be off)
uniform float tune_grass_scr_foot = 0.45;  // (tuning: the blades' feet, darker in the grass around)
uniform float tune_grass_scr_sat = 0.85;  // (tuning: the floor color's saturation in the blades, 1: as drawn; the post reddens orange blades)
uniform float tune_grass_ground_up = 0.0; // (tuning: the blades' normals toward the floor's, 1: lit as the floor)
uniform float tune_grass_scr_dbg = 0.0;  // (tuning: 1 green = floor seen, red = hidden; 2 the floor's color alone)
// v2: no grid showing. Each tile's sequence turned one of 8 ways and every blade jittered (no rows,
// no seams at the 4 m tiles); patches from a rotated noise texture at scales that aren't the tiles'
// (and a large one: height, density, tone); clumps on a rotated grid; each blade its own reach
// (thinning out continuously, no rings at the levels' edges); wind gusts as rolling noise; the
// ground-class blades' color bilinear, their feet less dark
uniform float tune_grass_v2 = 1.0;        // (tuning: 1 the v2 grass, 0 the old one)
uniform float tune_grass_lod_near = 18.0;  // (tuning: m, v2: how far the densest blades reach)
uniform float tune_grass_clump = 0.12;    // (tuning: v2: how far the blades are drawn into their clump)
uniform float tune_grass_clump_ground = 0.1;  // (tuning: and the short ground-class blades)
uniform float tune_grass_v2_foot = 0.65;  // (tuning: v2: the ground-class blades' feet, times their color)
uniform float tune_grass_v2_gain = 0.9;   // (tuning: v2: the ground-class blades' screen color, times scr_gain)
uniform float tune_grass_v2_up = 0.5;     // (tuning: v2: the ground-class blades' normals toward the floor's)
uniform float tune_grass_v2_spot = 0.72;  // (tuning: v2: the ground-class blades' baked color (feet hidden or off screen), times: as bright as the screen's)
// variety (the painted meadows, v2): by area, from large rotated noises blended smoothly: low
// lawn-like patches and tall lush ones, drifts of other kinds (thin wispy blades, broad ones, seed
// heads, a few tiny flowers), dry straw streaks, warmer/cooler greens, the sway's amount; each
// blade its own thickness and flutter
uniform float tune_grass_low = 0.14;      // (tuning: the lawns' height where they end, toward a path: times the full one)
uniform float tune_grass_variety = 1.0;     // (tuning: 1 the meadows varied by area, 0 as plain v2, 2 debug paint: lawn red, lush blue, between green, dry yellow; tips: wispy white, broad black, seed head orange, flower magenta)
uniform float tune_grass_var_lawn = 0.55;   // (tuning: variety: the grass's height in the short lawn patches, times)
uniform float tune_grass_var_lush = 1.5;    // (tuning: variety: and in the tall lush ones)
uniform float tune_grass_var_kinds = 1.0;   // (tuning: variety: how many wispy / broad / seed-head blades, times)
uniform float tune_grass_var_flowers = 1.0; // (tuning: variety: how many flowers, times)
uniform float tune_grass_var_dry = 0.8;     // (tuning: variety: the dry streaks' strength)
uniform sampler2D enh_noise;    // smooth noise, 4 channels, tiling every 32 units (EnhancedGrass make_gl)
uniform float enh_snow;  // snow lying (0..1): white from the blades' tips down
uniform float enh_ground_class;  // 1: a ground-class field (the level's own grassy floor)

out vec4 fragment_color;
out vec3 tex_coord;
out float fogginess;
out vec3 enh_normal;
out vec3 enh_pos;
flat out int enh_lod_kind;
flat out vec2 enh_xfade;

uint hash(uint x) {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

float rnd(uint a, uint b) {
  return float(hash(a * 0x9E3779B1u ^ hash(b + 0x632BE5ABu)) >> 8) * (1.0 / 16777216.0);
}

// smooth value noise (patches)
float vnoise(vec2 p) {
  vec2 i = floor(p);
  vec2 f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  uvec2 c = uvec2(ivec2(i) + 32768);
  float a = rnd(c.x, c.y), b = rnd(c.x + 1u, c.y);
  float d = rnd(c.x, c.y + 1u), e = rnd(c.x + 1u, c.y + 1u);
  return mix(mix(a, b, f.x), mix(d, e, f.x), f.y);
}

// (v2) the noise texture: 4 independent smooth noises, a feature per unit of q
vec4 nz(vec2 q) {
  return texture(enh_noise, q * (1.0 / 32.0));
}
const mat2 kRotA = mat2(0.7986, 0.6018, -0.6018, 0.7986);  // 37 degrees
const mat2 kRotB = mat2(0.3256, 0.9455, -0.9455, 0.3256);  // 71 degrees
const mat2 kRotC = mat2(0.8572, -0.5150, 0.5150, 0.8572);  // -31 degrees (the clumps' grid)

// (v2) a blade's reach by its rank in the sequence (0 first .. 1 last): the levels' reaches at the
// ranks where their blades end, log-interpolated between; and back: the rank reaching d
vec4 reach_logs() {
  return log(vec4(enh_reach.z, enh_reach.y, enh_reach.x, tune_grass_lod_near * 4096.0));
}
float reach_of(float r) {
  vec4 R = reach_logs();
  float k2 = enh_counts.z / enh_counts.x, k1 = enh_counts.y / enh_counts.x;
  float l = r < k2   ? mix(R.x, R.y, r / k2)
            : r < k1 ? mix(R.y, R.z, (r - k2) / (k1 - k2))
                     : mix(R.z, R.w, (r - k1) / (1.0 - k1));
  return exp(l);
}
float rank_of(float d) {
  vec4 R = reach_logs();
  float k2 = enh_counts.z / enh_counts.x, k1 = enh_counts.y / enh_counts.x;
  float l = log(max(d, 1.0));
  float r = l >= R.y   ? k2 * (R.x - l) / (R.x - R.y)
            : l >= R.z ? k2 + (k1 - k2) * (R.y - l) / (R.y - R.z)
                       : k1 + (1.0 - k1) * (R.z - l) / max(R.z - R.w, 1e-3);
  return clamp(r, 0.0, 1.0);
}

float floor_at(vec2 xz) {
  return texture(tex_T3, (xz - enh_field.xy) / enh_field.z).r;
}

// the floor's drop within the half meter of heights around a spot
float floor_step(vec2 xz) {
  vec4 h = textureGather(tex_T3, (xz - enh_field.xy) / enh_field.z, 0);
  return max(max(h.x, h.y), max(h.z, h.w)) - min(min(h.x, h.y), min(h.z, h.w));
}

void hide() {
  gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
  fragment_color = vec4(0.0);
  tex_coord = vec3(0.0);
  fogginess = 0.0;
  enh_normal = vec3(0.0, 1.0, 0.0);
  enh_pos = vec3(0.0);
  enh_lod_kind = 0;
  enh_xfade = vec2(0.0);
}

vec4 to_clip(vec3 world) {
  vec3 vert = world - cam_trans.xyz;
  vec4 p = -pc_camera[3];
  p -= pc_camera[0] * vert.x;
  p -= pc_camera[1] * vert.y;
  p -= pc_camera[2] * vert.z;
  p.y *= SCISSOR_ADJUST * HEIGHT_SCALE;
  return p;
}

void main() {
  const float m = 4096.0;
  int b = gl_InstanceID % enh_blades;
  uvec2 tid = uvec2(ivec2(floor(tile.xy / enh_tile)) + 100000);
  uint seed = hash(tid.x * 7919u + tid.y);

  // where: the R2 sequence from the tile's own start (its first blades evenly spread)
  vec2 start = vec2(rnd(seed, 1u), rnd(seed, 2u));
  vec2 uv = fract(start + float(b) * vec2(0.7548776662, 0.5698402910));
  uint bs = hash(seed ^ uint(b) * 0x27d4eb2du);
  bool v2 = tune_grass_v2 > 0.5;
  bool gc = enh_ground_class > 0.5;
  float clump_h = 1.0, clump_tone = 1.0;
  vec2 clump_lean = vec2(0.0);
  if (v2) {
    // (the tile's sequence turned one of 8 ways, then each blade jittered by about its spacing
    // among the blades before it: the R2 rows and the tiles' seams gone, its subsets still spread)
    uint sym = hash(seed ^ 0x51ed27u);
    if ((sym & 1u) != 0u) uv = uv.yx;
    if ((sym & 2u) != 0u) uv.x = 1.0 - uv.x;
    if ((sym & 4u) != 0u) uv.y = 1.0 - uv.y;
    uv = fract(uv + (vec2(rnd(bs, 11u), rnd(bs, 12u)) - 0.5) * 0.7 / sqrt(float(b) + 1.0));
  }
  vec2 xz = tile.xy + uv * enh_tile;
  if (v2) {
    // clumps: a point in each cell of a rotated grid, the blade drawn toward the nearest of the four
    // cells around it, taking some of its height, lean and tone
    float cell = gc ? 0.6 : 0.9;
    vec2 cq = kRotC * (xz / m) / cell;
    vec2 cb = floor(cq - 0.5);
    float best = 1e9;
    vec2 cc = cq;
    uint cs = 0u;
    for (int k = 0; k < 4; k++) {
      vec2 ci = cb + vec2(float(k & 1), float(k >> 1));
      uvec2 u = uvec2(ivec2(ci) + 1048576);
      uint hc = hash(u.x * 0x8da6b343u ^ hash(u.y + 0x68e31da4u));
      vec2 p = ci + 0.15 + 0.7 * vec2(float(hc & 0xffffu), float(hc >> 16u)) * (1.0 / 65535.0);
      float dd = dot(p - cq, p - cq);
      if (dd < best) {
        best = dd;
        cc = p;
        cs = hc;
      }
    }
    vec2 cw = transpose(kRotC) * cc * cell * m;
    xz = mix(xz, cw, gc ? tune_grass_clump_ground : tune_grass_clump);
    clump_h = mix(0.7, 1.3, rnd(cs, 1u));
    clump_tone = mix(0.88, 1.12, rnd(cs, 2u));
    float cy = 6.2831853 * rnd(cs, 3u);
    clump_lean = vec2(cos(cy), sin(cy)) * rnd(cs, 4u) * 0.4;
  }

  // the floor: none, under the water, or too steep (Jak 1's lawns have banks and steps of their own:
  // bare bands across them; but they end at cliffs too: blades hung in the air before the rock,
  // between the edge's height and that of the floor far below): no blade
  float y = floor_at(xz);
  float e = 0.35 * m;
  float yx = floor_at(xz + vec2(e, 0.0)), yz = floor_at(xz + vec2(0.0, e));
  if (y < -1e6 || yx < -1e6 || yz < -1e6 || y < enh_field.w + 0.12 * m ||
      length(vec2(yx - y, yz - y)) / e > (enh_lawn.x > 0.0 ? tune_grass_lawn_steep : 0.75) ||
      (enh_lawn.x > 0.0 && floor_step(xz) > tune_grass_lawn_steep * 0.71 * m)) {
    hide();
    return;
  }

  // how much grass here: as lush as the field says (painted, or thinning toward its edge), with a
  // ragged border, and in patches
  vec2 wm = xz / m;
  float lush, patchy, dense;
  // (toward the zone's water line it thins and shortens as at a painted edge: the line is a height,
  // and on a slope the full tall grass ended along it as a carpet cut with a knife. A noise moves
  // the line up the bank by as much again: ragged, not a contour of the map)
  float shore = 1.0;
  float big_h = 1.0, big_tone = 1.0, dryness;
  if (v2) {
    // (rotated, at scales that aren't the 4 m tiles' or each other's: no square patches)
    vec4 nA = nz(kRotA * wm / 35.0 + vec2(3.1, 7.7));   // large: height, density, tone
    vec4 nB = nz(kRotB * wm / 5.3 + vec2(11.3, 2.9));   // patches
    vec4 nC = nz(kRotA * wm / 1.7 + vec2(5.9, 13.1));   // their finer octave
    vec4 nD = nz(kRotB * wm / 11.0 + vec2(1.7, 9.4));  // the ragged border
    if (enh_style.w > 0.0) {
      shore = smoothstep(0.0, enh_style.w, y - enh_field.w - 0.12 * m - (nD.g * 0.7 + nC.a * 0.3) * enh_style.w);
    }
    lush = texture(tex_T3, (xz - enh_field.xy) / enh_field.z).g * shore + (nD.r * 0.7 + nC.b * 0.3 - 0.5) * 0.35;
    patchy = nB.r * 0.65 + nC.r * 0.35;
    dryness = nB.g * 0.65 + nC.g * 0.35;
    big_h = mix(0.75, 1.25, smoothstep(0.2, 0.8, nA.r));
    big_tone = 1.0 + (nA.b - 0.5) * 0.4;
    // (the lawns: low blades nearly all the way to the bare ground)
    dense = (gc ? smoothstep(0.0, 0.2, lush) : smoothstep(0.05, 0.4, lush)) * smoothstep(0.0, 0.25, patchy + 0.2) *
            mix(0.7, 1.0, smoothstep(0.25, 0.75, nA.g)) * enh_zone.w;
  } else {
    if (enh_style.w > 0.0) {
      shore = smoothstep(0.0, enh_style.w, y - enh_field.w - 0.12 * m - vnoise(wm / 11.0 + 31.0) * enh_style.w);
    }
    lush = texture(tex_T3, (xz - enh_field.xy) / enh_field.z).g * shore + (vnoise(wm / 9.0) - 0.5) * 0.3;
    patchy = vnoise(wm / 4.0 + 17.0);
    dryness = vnoise(wm / 7.0 + 3.0);
    dense = smoothstep(0.05, 0.4, lush) * smoothstep(0.0, 0.25, patchy + 0.2) * enh_zone.w;
  }
  // variety (meadows): the area's masks, from three noises at scales that aren't each other's or
  // the tiles', rotated differently, each stretched (two smooth noises averaged bunch around 0.5:
  // without it the lawns and lush patches would hardly ever be there); the middle one stretched
  // into streaks, the fine one breaking the others' borders
  bool var = v2 && !gc && tune_grass_variety > 0.5;
  float v_lawn = 0.0, v_lush = 0.0, v_dz = 0.0;
  vec4 vA = vec4(0.5), vB = vec4(0.5), vC = vec4(0.5);
  if (var) {
    vA = nz(kRotC * wm / 16.0 + vec2(17.3, 4.1));  // r lawn..lush, g wispy, b broad, a heads
    vec2 qb = kRotA * wm;
    vB = nz(vec2(qb.x / 30.0, qb.y / 4.0) + vec2(2.3, 21.7));  // r dry streaks, g hue, b sway
    vC = nz(kRotB * wm / 6.1 + vec2(9.1, 27.3));
    float hn = smoothstep(0.3, 0.7, vA.r * 0.7 + vC.r * 0.3);
    v_lawn = 1.0 - smoothstep(0.3, 0.46, hn);
    v_lush = smoothstep(0.54, 0.7, hn);
    v_dz = smoothstep(0.6, 0.74, vB.r * 0.85 + vC.b * 0.15) * tune_grass_var_dry;
    // (the short lawn denser: it covers the sand)
    dense = min(dense * mix(1.0, 1.4, v_lawn), 1.0);
  }
  if (rnd(bs, 3u) > dense) {
    hide();
    return;
  }

  // the levels of detail: this blade's reach (by its place in the sequence), shrinking out over
  // the last part of it; the fewer blades farther, the wider each
  vec3 cam = cam_trans.xyz;
  float d = length(vec3(xz.x, y, xz.y) - cam);
  float keep, widen;
  if (v2) {
    // (each blade its own reach along one curve through the levels' (and a little shorter by
    // chance): the grass thins out blade by blade, no ring where a level ends; the rest widen as
    // many as are gone)
    float reach = reach_of((float(b) + 0.5) / enh_counts.x) * mix(0.85, 1.0, rnd(bs, 10u));
    keep = 1.0 - smoothstep(reach * 0.8, reach, d);
    widen = clamp(1.0 / max(rank_of(d * 1.15), 1e-3), 1.0,
                  enh_lawn.x > 0.0 ? tune_grass_lawn_widen : enh_counts.x / enh_counts.z);
  } else {
    float reach = float(b) < enh_counts.z ? enh_reach.z : float(b) < enh_counts.y ? enh_reach.y : enh_reach.x;
    keep = 1.0 - smoothstep(reach * 0.75, reach, d);
    // (as many blades shrink away at an edge as the rest widen by: the cover the same across it, no
    // ring where the denser grass ends)
    widen = mix(1.0, enh_counts.x / enh_counts.y, smoothstep(enh_reach.x * 0.75, enh_reach.x, d)) *
            mix(1.0, enh_counts.y / enh_counts.z, smoothstep(enh_reach.y * 0.75, enh_reach.y, d));
  }
  if (keep <= 0.0) {
    hide();
    return;
  }

  // variety (meadows): the area's look and this blade's kind
  float v_h = 1.0, v_w = 1.0, v_sway = 1.0, v_flut = 1.0, v_lag = 0.0, v_dry = 0.0;
  float v_head = 0.0;  // the head's width (game units; 0: a plain pointed blade)
  float v_head_t = 1.0;  // where along the blade it starts
  float v_hf = 0.0;  // how much of the head's shape (fading out before the blades drop to 2 segments)
  float v_foot = 0.35;  // the foot's shade, times the tip's
  vec3 v_tint = vec3(1.0), v_head_c = vec3(0.0);
  int kind = 0;  // 0 plain, 1 wispy, 2 broad, 3 seed head, 4 flower
  if (var) {
    float lawn = v_lawn;
    v_h = mix(1.0, tune_grass_var_lawn, lawn) * mix(1.0, tune_grass_var_lush, v_lush);
    // (the kinds' share of the blades by area (each mask stretched too), then each blade picks by
    // its own chance; no thin wispy blades in the short lawn: it would show the sand)
    float kk = tune_grass_var_kinds;
    float fa = smoothstep(0.3, 0.7, vA.a * 0.8 + vC.a * 0.2);
    float p_flower = ((1.0 - smoothstep(0.12, 0.32, fa)) * 0.15 + 0.006) * mix(0.3, 1.0, lawn) * tune_grass_var_flowers;
    float p_seed = smoothstep(0.68, 0.88, fa) * 0.3 * (1.0 - lawn) * kk;
    float p_wisp = smoothstep(0.6, 0.85, smoothstep(0.3, 0.7, vA.g * 0.8 + vC.g * 0.2)) * 0.5 * (1.0 - lawn) * kk;
    float p_broad = smoothstep(0.6, 0.85, smoothstep(0.3, 0.7, vA.b * 0.8 + vC.b * 0.2)) * 0.5 * kk;
    float pk = rnd(bs, 20u);
    kind = pk < p_flower                    ? 4
           : pk < p_flower + p_seed         ? 3
           : rnd(bs, 21u) < p_wisp          ? 1
           : rnd(bs, 22u) < p_broad         ? 2 : 0;
    // (dry streaks: most blades in them straw, the others half; warmer or cooler greens; the
    // lawn lighter and fresher against a deeper lush green, about the plain grass's brightness on
    // the whole; the sway's amount by area)
    v_dry = clamp(v_dz * 1.4 - rnd(bs, 23u) * 0.7, 0.0, 1.0);
    v_tint = mix(vec3(0.94, 1.0, 1.04), vec3(1.05, 1.0, 0.92), smoothstep(0.25, 0.75, vB.g)) *
             mix(vec3(1.0), vec3(0.72, 0.84, 0.8), v_lush) * mix(vec3(1.0), vec3(1.08, 1.22, 0.88), lawn);
    v_foot = mix(mix(0.35, 0.5, lawn), 0.29, v_lush);
    v_sway = mix(0.7, 1.35, smoothstep(0.2, 0.8, vB.b));
    v_w = mix(0.75, 1.3, rnd(bs, 24u)) * mix(1.0, 2.0, lawn);  // (the short lawn wider: it still covers the sand)
    v_flut = mix(0.75, 1.3, rnd(bs, 25u));
    v_lag = rnd(bs, 26u) * 0.8;  // m behind the gust
    // (the heads fade into plain blades before their tiles drop to 2 segments, no pop)
    v_hf = 1.0 - smoothstep(enh_reach.y * 0.55, enh_reach.y * 0.85, d);
    v_h *= mix(1.0, 0.9, v_dry);
    if (kind == 1) {  // thin wispy blades, taller, lighter, swaying more and faster
      v_w *= 0.5;
      v_h *= 1.15;
      v_sway = min(v_sway * 1.3, 1.6);
      v_flut *= 1.3;
      v_tint *= vec3(1.06, 1.06, 0.97);
    } else if (kind == 2) {  // broad blades, shorter, deeper, stiffer
      v_w *= 1.8;
      v_h *= 0.8;
      v_sway *= 0.65;
      v_flut *= 0.7;
      v_tint *= vec3(0.9, 0.97, 0.95);
    } else if (kind == 3) {  // a thin stalk over the grass, a long seed head
      v_w *= mix(1.0, 0.4, v_hf);
      v_h *= mix(1.0, 1.35, v_hf);
      v_sway *= 1.2;
      v_head = 0.022 * m;
      v_head_t = 0.74;
      v_head_c = mix(vec3(0.62, 0.5, 0.3), vec3(0.78, 0.68, 0.42), rnd(bs, 27u));
    } else if (kind == 4) {  // a tiny flower just above the grass around
      v_w *= mix(1.0, 0.35, v_hf);
      v_h *= mix(1.0, 1.2, v_hf);  // (its head just over the grass around)
      v_head = 0.055 * m;
      v_head_t = 0.88;
      float fc = rnd(bs, 27u);
      v_head_c = fc < 0.45 ? vec3(1.0, 0.97, 0.9) : fc < 0.8 ? vec3(1.0, 0.82, 0.22) : vec3(0.78, 0.62, 1.0);
    }
    if (enh_segs < 4 || v_hf <= 0.0) {
      v_head = 0.0;  // (far: too few segments for a head, a plain blade)
    }
  }

  // the blade: tall where it's lush, shorter toward the edge
  float h0 = mix(0.55, 1.25, rnd(bs, 4u)) * mix(0.6, 1.2, patchy) *
             (gc ? mix(tune_grass_low, 1.15, smoothstep(0.15, 1.0, lush)) : mix(0.35, 1.15, smoothstep(0.1, 0.9, lush))) *
             m * enh_style.x;
  float h, w;
  if (v2) {
    // (a blade going away thins rather than shrinks: the field's height stays the same)
    h0 *= big_h * mix(1.0, clump_h, 0.5) * v_h;
    h = h0 * mix(0.4, 1.0, keep);
    w = mix(0.045, 0.075, rnd(bs, 5u)) * widen * keep * m * enh_style.y * v_w;
    v_head *= sqrt(widen) * keep;
  } else {
    h = h0 * keep;
    w = mix(0.045, 0.075, rnd(bs, 5u)) * widen * m * enh_style.y;
  }
  float yaw = 6.2831853 * rnd(bs, 6u);
  vec2 face = vec2(cos(yaw), sin(yaw));  // the blade's flat side faces this way
  // (turned a little toward the camera: edge on, a blade is a hairline)
  vec2 to_cam = normalize(cam.xz - xz + 1e-3);
  face = normalize(mix(face, to_cam * sign(dot(face, to_cam) + 1e-4), 0.35));
  vec2 side = vec2(-face.y, face.x);

  // its lean: its own, the wind's gusts rolling across the field, a flutter; pushed by Jak
  vec2 wind_dir = normalize(vec2(0.8, 0.6));
  float flutter = sin(enh_time * 5.3 * v_flut + rnd(bs, 7u) * 6.2832) * 0.08;
  if (var) {
    // (the tall lush grass also swings slowly, each blade its own beat)
    flutter += sin(enh_time * mix(1.3, 2.0, rnd(bs, 28u)) + rnd(bs, 29u) * 6.2832) * 0.07 * v_lush;
  }
  vec2 lean;
  if (v2) {
    // (gusts: two noises rolling downwind at different speeds, irregular fronts, no stripes; the
    // short grass hardly bends, it flutters)
    vec2 gw = wm - wind_dir * v_lag;  // (variety: each blade a little behind the gust, its own way)
    float g1 = nz(kRotB * (gw / 14.0 - wind_dir * enh_time * 0.35)).a;
    float g2 = nz(kRotA * (gw / 4.5 - wind_dir * enh_time * 0.9) + vec2(7.3, 1.1)).a;
    float gust = smoothstep(0.25, 0.8, g1) * mix(0.55, 1.3, g2);
    float tall = mix(0.3, 1.0, smoothstep(0.25, 0.9, h0 / m));
    lean = face * (rnd(bs, 8u) - 0.5) * 0.8 + clump_lean * 0.5 +
           wind_dir * (gust * gust * 0.7 * tall + flutter) * enh_wind * enh_style.z * v_sway;
  } else {
    float gust = 0.5 + 0.5 * sin(dot(wm, wind_dir) / 1.6 - enh_time * 2.1 + vnoise(wm / 6.0) * 4.0);
    lean = face * (rnd(bs, 8u) - 0.5) * 0.8 + wind_dir * (gust * gust * 0.7 + flutter) * enh_wind * enh_style.z;
  }
  if (enh_player.w > 0.0) {
    // (tall grass: parted over a wider ring than the tufts' push)
    for (int i = -1; i < enh_pusher_count; i++) {
      vec4 pusher = i < 0 ? enh_player : enh_pushers[i];
      vec2 away = xz - pusher.xz;
      float near = (1.0 - smoothstep(pusher.w * 0.5, pusher.w * 1.6, length(away))) *
                   (1.0 - smoothstep(1.0 * m, 2.5 * m, abs(y - pusher.y)));
      lean += normalize(away + 1e-3) * near * 1.6;
    }
    // and lying where someone went through a little while ago, rising back over a few seconds
    if (enh_crush.w > 0.0) {
      vec2 cuv = (xz - enh_crush.xy) / enh_crush.z;
      if (all(greaterThan(cuv, vec2(0.0))) && all(lessThan(cuv, vec2(1.0)))) {
        vec3 cr = texture(tex_T4, cuv).xyz;
        float lie = length(cr.xy) * (1.0 - smoothstep(1.5, 3.0, abs(cr.z - y / m)));
        lean += cr.xy / max(length(cr.xy), 1e-4) * lie * 1.4;
      }
    }
  }
  float bend = min(length(lean), 1.4);
  vec2 lean_dir = bend > 1e-3 ? lean / length(lean) : face;

  // the vertex: segment row t along the blade, left or right (the tip: one point)
  int row = gl_VertexID / 2;
  float t = float(min(row, enh_segs)) / float(enh_segs);
  float s = row >= enh_segs ? 0.0 : (gl_VertexID % 2 == 0 ? -1.0 : 1.0);
  float width = w * pow(1.0 - t, 0.75);
  bool in_head = false;
  if (v_head > 0.0) {
    // (a head: the stalk's rows up to where it starts, the last row before the tip its widest)
    int sr = enh_segs - 2;
    float th = row <= sr ? float(row) / float(sr) * v_head_t : row < enh_segs ? mix(v_head_t, 1.0, 0.5) : 1.0;
    float wh = row <= sr ? w * (1.0 - 0.4 * th) : row < enh_segs ? v_head : 0.0;
    if (kind == 4 && row < enh_segs && row == sr) {
      wh = max(wh, v_head * 0.5);  // (petals: the flower a round blob, not a diamond)
    }
    // (toward the far fade, back to the plain blade's rows)
    t = mix(t, th, v_hf);
    width = mix(width, wh, v_hf);
    in_head = row > sr;
  }
  // (a quadratic arc: rising, bending over toward the lean; shorter as it bends)
  float rise = h * t * (1.0 - 0.35 * bend * t);
  vec2 over = lean_dir * h * 0.6 * bend * t * t;
  vec3 world = vec3(xz.x + over.x + side.x * s * width * 0.5, y + rise - 0.02 * m,
                    xz.y + over.y + side.y * s * width * 0.5);
  // its normal: the flat side, tipped back as it bends, and rounded across (lit like a blade, not a
  // card)
  vec3 n = normalize(vec3(face.x, 0.0, face.y) + vec3(0.0, 0.9 * bend * t + 0.25, 0.0) -
                     vec3(lean_dir.x, 0.0, lean_dir.y) * 0.3 * bend);
  n = normalize(n + vec3(side.x, 0.0, side.y) * s * 0.45);

  vec3 vert = world - cam;
  vec4 transformed = -pc_camera[3];
  transformed -= pc_camera[0] * vert.x;
  transformed -= pc_camera[1] * vert.y;
  transformed -= pc_camera[2] * vert.z;
  fogginess = 255 - clamp(-transformed.w + hvdf_offset.w, fog_min, fog_max);
  transformed.y *= SCISSOR_ADJUST * HEIGHT_SCALE;
  gl_Position = transformed;

  // the color: deep at the foot (the grass around shades it), fresh green up the blade, patches
  // of drier yellow-green, each blade its own shade
  // (a deep, saturated green: the composite turns the desert's olive and yellow-greens to sand,
  // a strong green it leaves alone; dry yellow-green tips in some patches)
  // (toned down from the painted green toward a natural, slightly warm one: it read as highlighter)
  vec3 green = mix(vec3(dot(enh_grass_color, vec3(0.3, 0.59, 0.11))), enh_grass_color, 0.6) * vec3(1.05, 0.88, 0.8);
  vec3 dry = mix(vec3(dot(enh_grass_dry, vec3(0.3, 0.59, 0.11))), enh_grass_dry, 0.7) * vec3(1.0, 0.92, 0.85);
  float floor_bg = -1.0;  // (the floor's own blue over its green, from its texture)
  if (enh_grass_ground.w > 0.0) {
    // (the floor's own color under the blade, as drawn: the blades come out its tone)
    ivec2 sz = textureSize(tex_T3, 0);
    vec4 acc = vec4(0.0);
    if (v2) {
      // (bilinear between the half meter spots, a little off the blade's own: no squares of color)
      vec2 jx = (vec2(rnd(bs, 13u), rnd(bs, 14u)) - 0.5) * 0.5 * m;
      vec2 p = (xz + jx - enh_field.xy) / enh_field.z * vec2(sz) - 0.5;
      ivec2 i0 = ivec2(floor(p));
      vec2 f = p - floor(p);
      for (int k = 0; k < 4; k++) {
        ivec2 o = ivec2(k & 1, k >> 1);
        float pk = texelFetch(tex_T3, clamp(i0 + o, ivec2(0), sz - 1), 0).b;
        if (pk > 0.5) {
          uint u = uint(pk + 0.5);
          float wt = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y) + 1e-4;
          acc += vec4(vec3(float(u & 255u), float((u >> 8u) & 255u), float((u >> 16u) & 255u)) / 127.5 * wt, wt);
        }
      }
    } else {
      ivec2 ti = clamp(ivec2(floor((xz - enh_field.xy) / enh_field.z * vec2(sz))), ivec2(0), sz - 1);
      float pk = texelFetch(tex_T3, ti, 0).b;
      if (pk > 0.5) {
        uint u = uint(pk + 0.5);
        acc = vec4(vec3(float(u & 255u), float((u >> 8u) & 255u), float((u >> 16u) & 255u)) / 127.5, 1.0);
      }
    }
    if (acc.w > 0.0) {
      vec3 c = acc.rgb / acc.w;
      floor_bg = c.b / max(c.g, 1e-3);
      float gs = enh_lawn.x > 0.0 ? enh_lawn.z : tune_grass_ground_sat;
      c = max(mix(vec3(dot(c, vec3(0.3, 0.59, 0.11))), c, gs), 0.0) * enh_grass_ground.rgb;
      green = mix(green, c, enh_grass_ground.w);
      // (Jak 1's lawns stay green, their dry spots only a lighter green: straw isn't in its palette)
      dry = mix(dry, enh_lawn.x > 0.0 ? c * vec3(1.15, 1.08, 1.0) : min(c * 1.25 + 0.04, vec3(2.0)), enh_grass_ground.w);
    }
  }
  vec3 tipc = mix(green, dry, smoothstep(0.45, 0.85, dryness) * 0.6 * t);
  vec3 albedo;
  if (v2) {
    // (each blade its own shade, less so on the short ground-class grass: no dark dots)
    tipc *= (gc ? mix(0.9, 1.1, rnd(bs, 9u)) : mix(0.8, 1.15, rnd(bs, 9u))) * big_tone * mix(1.0, clump_tone, 0.5);
    tipc *= !gc ? vec3(1.0) : enh_lawn.x > 0.0 ? tune_grass_lawn_tint * enh_lawn.y : vec3(tune_grass_v2_spot);
    if (var) {
      // (the area's tint; in a dry streak toward straw, more so up the blade)
      float lum = dot(tipc, vec3(0.3, 0.59, 0.11));
      vec3 straw = max(dry, vec3(lum)) * vec3(1.06, 0.97, 0.75);
      tipc = mix(tipc * v_tint, straw, v_dry * (0.45 + 0.5 * t));
    }
    albedo = mix(tipc * (gc ? tune_grass_v2_foot : v_foot), tipc, pow(t, 0.6));
    if (in_head) {
      // (the seed head, the flower: its own color, about as bright as the grass's tips)
      float lum = max(dot(green, vec3(0.3, 0.59, 0.11)), 0.02);
      // (a flower a little brighter, held to a plain albedo: it reads, but never glows at night)
      vec3 hc = kind == 4 ? v_head_c * clamp(lum * 2.5, 0.12, 0.35) : v_head_c * lum * 1.4;
      albedo = mix(albedo, hc, v_hf);
    }
    if (var && tune_grass_variety > 1.5) {
      // (debug paint: the areas, and the kinds at the tips)
      vec3 dc = mix(mix(vec3(0.05, 0.3, 0.05), vec3(0.4, 0.02, 0.02), v_lawn), vec3(0.02, 0.05, 0.45), v_lush);
      dc = mix(dc, vec3(0.45, 0.4, 0.02), clamp(v_dz * 1.25, 0.0, 1.0));
      vec3 kc = kind == 1 ? vec3(0.5) : kind == 2 ? vec3(0.0) : kind == 3 ? vec3(0.5, 0.2, 0.0) : vec3(0.5, 0.0, 0.5);
      albedo = kind > 0 && t > 0.55 ? kc : dc;
    }
  } else {
    tipc *= mix(0.75, 1.2, rnd(bs, 9u));
    albedo = mix(tipc * 0.35, tipc, pow(t, 0.6));
  }
  vec4 tod = texelFetch(tex_T10, enh_tod, 0);
  // (the host tree's colors give the hour's light, not their own tint: a dry desert shrub's would
  // make the grass straw)
  float base = max(dot(enh_base_rgb, vec3(0.2126, 0.7152, 0.0722)), 0.05);
  fragment_color = vec4(albedo * 2.2 * vec3(base) * tod.rgb * 4.0, 0.5);

  float ground_seen = 0.0, ground_tag = 0.0;
  if (enh_screen > 0.0) {
    // the floor as drawn under the blade's foot (the frame before the grass): where it's in view
    // and not hidden behind something nearer (its depth within a meter or so of the foot's along
    // the view), the blade takes its color
    vec3 foot = vec3(xz.x, y, xz.y);
    // (Jak 1's lawns: more farther off, a pixel of the small copy is meters of floor there)
    vec3 dir = normalize(foot - cam) * tune_grass_scr_tol * m * (enh_lawn.x > 0.0 ? 1.0 + d / (15.0 * m) : 1.0);
    vec4 c0 = to_clip(foot);
    vec4 cn = to_clip(foot - dir), cf = to_clip(foot + dir);
    float seen = 0.0;
    vec3 floor_c = vec3(0.0);
    float floor_tag = 0.0;
    if (c0.w > 0.0 && cn.w > 0.0) {
      vec2 suv = c0.xy / c0.w * 0.5 + 0.5;
      // (a foot just off the screen's edge (the near blades at its bottom): the floor at the edge)
      vec2 inside = clamp(suv, vec2(0.002), vec2(0.998));
      float off = length(suv - inside);
      if (off < 0.12) {
        float ds = texture(enh_scene_depth, inside).r;
        float dn = cn.z / cn.w * 0.5 + 0.5, df = cf.z / cf.w * 0.5 + 0.5;
        float lo = min(dn, df), hi = max(dn, df);
        float pad = (hi - lo) * 0.25;
        seen = off > 0.0 ? 1.0 - smoothstep(0.06, 0.12, off)
                         : smoothstep(lo - pad, lo, ds) * (1.0 - smoothstep(hi, hi + pad, ds));
        suv = inside;
        float blur = enh_lawn.x > 0.0 ? max(log2(float(textureSize(enh_scene_color, 0).y) * tune_grass_lawn_blur), 0.0) +
                                            tune_grass_lawn_far * max(log2(d / (25.0 * m)), 0.0)
                                      : tune_grass_scr_lod;
        floor_c = textureLod(enh_scene_color, suv, blur).rgb;
        if (enh_lawn.x > 0.0) {
          // (not from the red flowers in front of the lawns: orange blades along the beds; and the
          // yellow of the flowers painted on the floor toward the lawn's green around them)
          float ry = floor_c.r / max(floor_c.g, 1e-3);
          vec3 wide = textureLod(enh_scene_color, suv, blur + 2.0).rgb;
          seen *= 1.0 - smoothstep(1.15, 1.5, ry);
          floor_c.r *= min(1.0, tune_grass_lawn_yellow * wide.r / max(wide.g, 1e-3) / max(ry, 1e-3));
        }
        if (enh_lawn.x > 0.0 && floor_bg >= 0.0) {
          // (nor from the rocks on them, lower than the depths' tolerance: pale blue blades around
          // Jak II's. The floor's own blue, in the hour's light, is the most a blade takes)
          float want = floor_bg * tod.b / max(tod.g, 1e-3) + 0.1;
          float bg = floor_c.b / max(floor_c.g, 1e-3) + 0.1;
          // (its hue then, not its brightness: at dusk the floor itself turns bluer than this, and blades
          // that gave it up glowed yellow over a dark lawn)
          vec3 own = tipc / max(dot(tipc, vec3(0.3, 0.59, 0.11)), 1e-3);
          floor_c = mix(floor_c, own * dot(floor_c, vec3(0.3, 0.59, 0.11)),
                        smoothstep(tune_grass_lawn_blue, tune_grass_lawn_blue * 1.35, bg / want) * 0.7);
          floor_c.b = min(floor_c.b, floor_c.g * max(want * tune_grass_lawn_blue - 0.1, 0.0));
        }
        floor_tag = length(texture(enh_scene_normal, suv).rgb * 2.0 - 1.0);
      }
    }
    ground_seen = seen;
    ground_tag = floor_tag;
    if (seen > 0.0) {
      // (shrub.frag tones foliage down, 0.62 of its saturation and 0.92 of it: undone here, so the
      // blades come out the floor's own tone)
      float l = dot(floor_c, vec3(0.3, 0.59, 0.11));
      vec3 pre = enh_lawn.x > 0.0
                     ? max(vec3(l) + (floor_c - vec3(l)) * enh_lawn.z, vec3(0.0))
                     : max(vec3(l) + (floor_c - vec3(l)) * tune_grass_scr_sat / 0.62, vec3(0.0)) / 0.92;
      // (seen from the side farther away, the tips cover the darker feet: less gain there)
      float gain = tune_grass_scr_gain * mix(1.0, tune_grass_scr_far, smoothstep(15.0 * m, 60.0 * m, d));
      vec3 sc;
      if (v2) {
        vec3 tip = pre * gain * tune_grass_v2_gain * mix(0.9, 1.1, rnd(bs, 9u)) * big_tone *
                   mix(1.0, clump_tone, 0.5) * mix(1.0, 1.08, smoothstep(0.45, 0.85, dryness) * t);
        if (enh_lawn.x > 0.0) {
          tip *= enh_lawn.x * tune_grass_lawn_tint;
        }
        sc = mix(tip * tune_grass_v2_foot, tip, pow(t, 0.6));
      } else {
        vec3 tip = pre * gain * mix(0.8, 1.15, rnd(bs, 9u)) *
                   mix(1.0, 1.12, smoothstep(0.45, 0.85, dryness) * t);
        sc = mix(tip * tune_grass_scr_foot, tip, pow(t, 0.6));
      }
      fragment_color.rgb = mix(fragment_color.rgb, sc, seen * min(enh_screen, 1.0));
    }
    // (lit by the post like the floor they stand on: their normals toward the floor's)
    vec3 fn = normalize(vec3(-(yx - y) / e, 1.0, -(yz - y) / e));
    n = normalize(mix(n, fn, enh_lawn.x > 0.0 ? tune_grass_lawn_up
                             : v2 ? max(tune_grass_ground_up, tune_grass_v2_up) : tune_grass_ground_up));
    if (enh_lawn.x > 0.0) {
      // (and turned to the eye as far as need be: the post flips a normal seen from behind, and the
      // blades of a lawn above the eye would be lit from below)
      vec3 eye = normalize(cam - foot);
      n = normalize(n + eye * max(0.08 - dot(n, eye), 0.0));
    }
    if (tune_grass_scr_dbg > 1.5) {
      fragment_color.rgb = floor_c;
    } else if (tune_grass_scr_dbg > 0.5) {
      fragment_color.rgb = vec3(1.0 - seen, seen, 0.0) * 0.5;
    }
  }

  if (enh_lawn.x > 0.0) {
    // (Jak 1's lawns: under their ceiling, then shrub.frag's toning undone whole, below zero if need
    // be: held at zero as above, the little blue of their vivid greens came out pale)
    vec3 w = fragment_color.rgb * min(1.0, enh_lawn.w / max(max(fragment_color.r, fragment_color.g), 1e-3));
    vec3 l = vec3(dot(w, vec3(0.3, 0.59, 0.11)));
    fragment_color.rgb = (l + (w - l) / 0.62) / 0.92;
  }

  if (enh_snow > 0.0) {
    // snow caught on the blades: their tips first, each blade a little sooner or later than the next
    // (only its color is told here: enh_composite gives it the lying snow's brightness)
    float low = 1.0 - 1.45 * enh_snow + 0.35 * (rnd(bs, 31u) - 0.5);
    float caught = smoothstep(low, low + 0.3, t) * smoothstep(0.12, 0.3, enh_snow);
    float l = dot(fragment_color.rgb, vec3(0.3, 0.59, 0.11));
    fragment_color.rgb = mix(fragment_color.rgb, vec3(0.94, 0.98, 1.02) * max(l * 1.5, 0.05), caught);
  }

  tex_coord = vec3(0.5, 0.5, 1.0);
  enh_normal = n;
  enh_pos = vert;
  enh_lod_kind = 0;
  enh_xfade = vec2(0.0);
  if (ground_seen > 0.5) {
    enh_xfade = vec2(ground_tag, 0.0);  // (shrub.frag: the floor's material tag for these blades)
  }
}
