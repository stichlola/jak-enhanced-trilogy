#version 410 core

// Jak Enhanced Trilogy: temporal anti-aliasing. The 3D world is drawn with a different sub-pixel jitter
// every frame (Shader.cpp); this pass blends the frame into the history of the frames before,
// reprojected with the camera's move, so each pixel averages several sample positions. The
// history is clipped to the colors around the pixel this frame (variance clipping in YCoCg), so
// what moves on its own (Jak, enemies, particles) doesn't leave trails.

uniform sampler2D tex_T0;  // this frame (jittered)
uniform sampler2D tex_T1;  // history
uniform sampler2D tex_T3;  // depth
uniform sampler2D tex_T4;  // the characters' motion vectors (uv offset to last frame; x >= 32: none)
uniform int has_motion = 0;
uniform float mv_stamp = -1.0;  // b of this frame's vectors (taa.motion_stamp), -1: none, all count
uniform float tune_taa_dbg = 0.0;  // 1: red where motion vectors were used (into the history too: a test view)
uniform vec4 proj;         // a, b, fx, fy (see enh_ssao.frag)
uniform vec2 texel;
uniform mat3 to_prev;      // view -> previous frame's view
uniform vec3 to_prev_offset;
uniform vec2 prev_f;       // previous fx, fy
uniform vec2 keep;         // history weight: still, fast
uniform int has_history;
uniform float tune_taa_off = 0.0;  // (test: this frame only, no history)
uniform float tune_dither = 1.0;   // dither the output to the 8-bit target (in steps; 0: off)
uniform float time_s;              // (turns the dither every frame)
// Variable rate shading, rebuilt (post.vrs_recon, EnhancedPostScene.cpp's vrs). Where the composite
// shaded one fragment for 2 or 4 pixels, that fragment was one of those pixels, another one each
// frame (vrs_px: 1 + the frame's turn 0..3; 0: off): only that pixel takes this frame, the others
// keep their history, so each pixel's history is made of its own samples alone and a still picture
// comes out as at full rate, with no 2x2 cells.
uniform usampler2D tex_T5;  // the shading rate per 16x16 tile: 0 1x1, 1 two wide, 2 two high, 3 2x2
uniform int vrs_px;
uniform vec2 vrs_tune;      // post.vrs_keep, post.vrs_clip

in vec2 tex_coord;
out vec4 color;

vec3 to_ycocg(vec3 c) {
  return vec3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b,
              -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}

vec3 from_ycocg(vec3 c) {
  return vec3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

// Catmull-Rom history fetch in 5 bilinear taps: stays sharp over many frames
vec3 history_at(vec2 uv) {
  vec2 size = 1.0 / texel;
  vec2 pos = uv * size;
  vec2 c1 = floor(pos - 0.5) + 0.5;
  vec2 f = pos - c1;
  vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
  vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
  vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
  vec2 w3 = f * f * (-0.5 + 0.5 * f);
  vec2 w12 = w1 + w2;
  vec2 tc0 = (c1 - 1.0) * texel;
  vec2 tc3 = (c1 + 2.0) * texel;
  vec2 tc12 = (c1 + w2 / w12) * texel;
  vec3 r = texture(tex_T1, vec2(tc12.x, tc0.y)).rgb * (w12.x * w0.y) +
           texture(tex_T1, vec2(tc0.x, tc12.y)).rgb * (w0.x * w12.y) +
           texture(tex_T1, vec2(tc12.x, tc12.y)).rgb * (w12.x * w12.y) +
           texture(tex_T1, vec2(tc3.x, tc12.y)).rgb * (w3.x * w12.y) +
           texture(tex_T1, vec2(tc12.x, tc3.y)).rgb * (w12.x * w3.y);
  float wsum = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
  return max(r / wsum, vec3(0.0));
}

// the history is RGBA16F, blitted into the 8-bit frame: a triangular +-1 step of interleaved
// gradient noise turned every frame, or the smooth average bands again in the sky and the shade
// (zero mean: what the history keeps of it averages out)
vec3 dither(vec3 c, float amount) {
  if (tune_dither <= 0.0) {
    return c;
  }
  vec2 fp = gl_FragCoord.xy + 5.588238 * mod(floor(time_s * 60.0), 64.0);
  float n1 = fract(52.9829189 * fract(dot(fp, vec2(0.06711056, 0.00583715))));
  float n2 = fract(52.9829189 * fract(dot(fp + vec2(47.0, 17.0), vec2(0.06711056, 0.00583715))));
  return c + (n1 + n2 - 1.0) * tune_dither * amount / 255.0;
}

vec3 dither(vec3 c) {
  return dither(c, 1.0);
}

void main() {
  vec2 uv = tex_coord;
  vec3 cur = texture(tex_T0, uv).rgb;
  if (has_history == 0 || tune_taa_off > 0.5) {
    color = vec4(dither(cur), 1.0);
    return;
  }

  // (variable rate shading: did this frame shade this pixel? In a coarse tile one pixel of each
  // pair along a coarse axis did: the one the frame's turn names)
  bool stale = false;
  float cell_px = 1.0;    // the pixels one fragment stood for
  vec2 span = vec2(1.0);  // and how far apart this frame's samples are (pixels)
  ivec2 away = ivec2(0);  // from the pixel its fragment shaded to this one (pixels)
  if (vrs_px > 0) {
    ivec2 px = ivec2(gl_FragCoord.xy);
    uint rate = texelFetch(tex_T5, px >> 4, 0).r;
    if (rate >= 1u && rate <= 3u) {
      // (as enh_composite.vert's vrs_at: a tile coarse along one axis takes each of the two pixels
      // every other frame, a 2x2 one goes round its four)
      int turn = vrs_px - 1;
      int odd = turn & 1;
      bool wide = rate != 2u;
      bool high = rate != 1u;
      int at_x = wide && high ? (turn == 1 || turn == 2 ? 1 : 0) : odd;
      away = ivec2(wide ? (px.x & 1) - at_x : 0, high ? (px.y & 1) - odd : 0);
      stale = away != ivec2(0);
      span = vec2(wide ? 2.0 : 1.0, high ? 2.0 : 1.0);
      cell_px = span.x * span.y;
    }
  }

  // the colors around this pixel: mean and spread, and the nearest depth (the edge of what's in
  // front decides where the pixel came from)
  // (in a coarse tile the picture holds each sample two pixels wide or high: the pixels next to
  // this one are its own sample again on one side and another on the other, a lopsided box that
  // pulled each pixel toward the far side of its pair. One sample from each fragment around
  // instead, span apart: the box is even again)
  // (a pixel the frame did not shade lies between its fragment's sample and the next one that way,
  // a pixel from each: its box is those samples and the ones beside them across, not the row or
  // column on the far side. All nine, a box centred on its fragment's sample, drew it toward that
  // one: the pixels of a pair alike again, a faint cell left (Haven port paving, the luma steps
  // inside the pairs over those across them: 0.94 at full rate, 0.91-0.93 with nine, 0.94-0.95
  // with these, by day and at 22h))
  // (here: this frame at a pixel it did not shade, halfway between its fragment's sample and the
  // next one that way (of 2 or 4 samples), which is where the pixel lies: the frame at half size,
  // smooth, no cells)
  vec3 m1 = vec3(0.0);
  vec3 m2 = vec3(0.0);
  float taps = 0.0;
  vec3 here = vec3(0.0);
  float d = 0.0;
  vec2 near_o = vec2(0.0);
  for (int y = -1; y <= 1; y++) {
    for (int x = -1; x <= 1; x++) {
      vec2 o = vec2(x, y) * texel;
      vec3 s = to_ycocg(texture(tex_T0, uv + o * span).rgb);
      float in_box = 1.0;
      if (stale) {
        float hx = x == 0 ? (away.x == 0 ? 1.0 : 0.5) : (x == away.x ? 0.5 : 0.0);
        float hy = y == 0 ? (away.y == 0 ? 1.0 : 0.5) : (y == away.y ? 0.5 : 0.0);
        here += s * (hx * hy);
        in_box = (away.x == 0 || hx > 0.0) && (away.y == 0 || hy > 0.0) ? 1.0 : 0.0;
      }
      m1 += s * in_box;
      m2 += s * s * in_box;
      taps += in_box;
      float dd = texture(tex_T3, uv + o).r;
      if (dd > d) {
        d = dd;
        near_o = o;
      }
    }
  }
  m1 /= taps;
  vec3 sigma = sqrt(max(m2 / taps - m1 * m1, vec3(0.0)));

  // where this pixel was last frame, if the world held still (the sky only turns with the camera)
  vec2 ndc = uv * 2.0 - 1.0;
  vec3 pp;
  if (d > 1e-7) {
    float z = proj.y / (d * 2.0 - 1.0 - proj.x);
    pp = to_prev * vec3(ndc.x * z / proj.z, ndc.y * z / proj.w, z) + to_prev_offset;
  } else {
    pp = to_prev * vec3(ndc.x / proj.z, ndc.y / proj.w, 1.0);
  }
  vec2 prev_uv = 0.5 * vec2(prev_f.x * pp.x, prev_f.y * pp.y) / pp.z + 0.5;
  // a character moving on its own: where its own bones put this point last frame (the nearest
  // pixel's around, as the depth above: its edge carries its motion)
  bool moved = false;
  if (has_motion != 0) {
    vec3 mvs = texture(tex_T4, uv + near_o).rgb;
    vec2 mv = mvs.rg;
    if (mv.x < 32.0 && (mv_stamp < 0.0 || abs(mvs.b - mv_stamp) < 0.5)) {
      prev_uv = uv + mv;
      pp.z = 1.0;
      moved = true;
    }
  }
  if (pp.z <= 0.0 || any(lessThan(prev_uv, vec2(0.0))) || any(greaterThan(prev_uv, vec2(1.0)))) {
    color = vec4(dither(stale ? from_ycocg(here) : cur), 1.0);
    return;
  }

  vec3 hist = to_ycocg(history_at(prev_uv));
  float speed = length((uv - prev_uv) / texel);
  // clip the history toward the mean, into the box the neighbourhood spans (1.25 sigmas)
  vec3 off = hist - m1;
  vec3 unit = abs(off) / max(sigma, vec3(8e-5));
  float out_s = max(unit.x, max(unit.y, unit.z));  // how far out the history lies, in sigmas
  float spread = 1.25;
  // Variable rate shading, rebuilt: a coarse tile's pixels. A still picture: a pixel this frame
  // did not shade keeps its history as it is, and the box, other pixels' samples alone, is wider
  // (vrs_tune.y more sigmas), so its own detail stays. Wider for the pixel the frame did shade
  // too: with the usual box for it alone, wherever the light changed by one to two sigmas (a neon
  // flickering, a soft shadow walking by, a faint edge moving) it was clipped and the other three
  // weren't, and it stood out from them, a 2-pixel lattice for a few frames. Not (changed, 0..1)
  // while the picture moves, a pixel a frame and up, or where the history lies far outside even
  // that box (something moved away from in front): there the usual box, and every pixel takes the
  // frame at the usual weight, the ones not shaded from between the samples around (here). Left
  // to their history those fell behind what changes as the picture moves (the vignette, a
  // highlight, the haze): the same lattice, a level strong in a turning view
  float changed = 0.0;
  if (cell_px > 1.5) {
    changed = max(clamp(speed, 0.0, 1.0), smoothstep(1.0, 2.0, out_s / (1.25 + vrs_tune.y)));
    spread += vrs_tune.y * (1.0 - changed);
  }
  if (out_s > spread) {
    hist = m1 + off * (spread / out_s);
  }
  if (tune_taa_dbg > 0.5) {
    float v = moved ? 1.0 : 0.0;
    color = vec4(mix(cur.ggg * 0.5, vec3(1.0, 0.0, 0.0), v), 1.0);
    return;
  }

  // keep less history when the pixel moves fast (it was resampled more, it blurs)
  float weight = mix(keep.x, keep.y, clamp(speed / 12.0, 0.0, 1.0));
  float fresh = 1.0;  // how much of a full frame's share this pixel takes (its dither with it)
  if (stale) {
    weight = mix(1.0, weight, changed);
    fresh = changed;
  } else if (cell_px > 1.5) {
    // (the pixel a coarse fragment shaded: in a still picture, once in 2 or 4 frames, so it keeps
    // less of its history each time. vrs_tune.x 0: a sample weighs as much as the other pixels', as
    // calm but 2 or 4 times slower to settle; 1: a frame does, as quick, each sample 2 or 4 times
    // heavier. Changed: the others take every frame too, the usual weight)
    weight = pow(weight, mix(mix(1.0, cell_px, vrs_tune.x), 1.0, changed));
  }
  // weighted by 1 / (1 + brightness) (Karis): a bright speck the jitter lands on in one frame of
  // several doesn't flash in and out (the shimmer of thin, far detail)
  vec3 cy = stale ? here : to_ycocg(cur);
  float wc = (1.0 - weight) / (1.0 + max(cy.x, 0.0));
  float wh = weight / (1.0 + max(hist.x, 0.0));
  vec3 c = (cy * wc + hist * wh) / max(wc + wh, 1e-5);
  // (a pixel that only keeps its history takes no new dither: it would pile up at full weight)
  color = vec4(dither(from_ycocg(c), fresh), 1.0);
}
