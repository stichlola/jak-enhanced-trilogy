#include "EnhancedSnow.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <future>

#include "EnhancedRayTrace.h"

#include "common/log/log.h"

#include "game/graphics/enhanced_state.h"
#include "game/graphics/opengl_renderer/BucketRenderer.h"
#include "game/graphics/opengl_renderer/EnhancedPost.h"
#include "game/graphics/opengl_renderer/EnhancedTune.h"
#include "game/graphics/pipelines/opengl.h"

namespace {
constexpr float kMeter = 4096.f;
constexpr int kN[2] = {512, 768};             // cells a side
constexpr float kCell[2] = {0.125f, 0.5f};    // m
constexpr float kMove[2] = {10.f, 40.f};      // built again once the camera is this far off (m)
constexpr int kLightN = 64;                   // the light's cells a side, over the coarse grid
constexpr float kNone = -1e6f;                // m: nothing there
constexpr int kTrailN = 1024;
constexpr float kTrailCell = 0.04f;           // m
constexpr float kTrailFull = 200.f;           // an untouched cell (255: a rim pushed up over it)
constexpr int kGridN = 320;                   // quads a side of the drawn grid
constexpr float kRing[4] = {0.05f, 0.15f, 0.4f, 1.f};  // m a quad, near to far

struct Field {
  bool ok = false;
  int n = 0;           // cells a side
  int cx = 0, cz = 0;  // the corner, in cells (world)
  float cell = 0.f;
  float full = 0.f;    // the depth it's made for: deep snow goes over the small steps
  std::vector<float> hc;           // height (m), how much snow lies (0..1): two a cell
  std::vector<u32> light;          // coarse only: kLightN^2 x 8 palettes
  std::vector<u64> levels;         // (their addresses: what it was built from)
  float ms = 0.f;
};

float hash2(int x, int z) {
  u32 h = (u32)x * 374761393u + (u32)z * 668265263u;
  h = (h ^ (h >> 13)) * 1274126177u;
  return ((h ^ (h >> 16)) & 0xffff) / 65535.f;
}
float noise2(float x, float z) {
  const int ix = (int)std::floor(x), iz = (int)std::floor(z);
  float fx = x - ix, fz = z - iz;
  fx = fx * fx * (3.f - 2.f * fx);
  fz = fz * fz * (3.f - 2.f * fz);
  const float a = hash2(ix, iz), b = hash2(ix + 1, iz), c = hash2(ix, iz + 1), d = hash2(ix + 1, iz + 1);
  return (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fz;
}

// (on a thread: only the levels' own data, which their shared pointers keep)
Field build_field(std::vector<std::shared_ptr<EnhancedRtLevel>> levels, int cx, int cz, int which, float full) {
  const auto t0 = std::chrono::steady_clock::now();
  const int N = kN[which];
  Field f;
  f.n = N;
  f.cell = kCell[which];
  f.full = full;
  f.cx = cx;
  f.cz = cz;
  const float cell = f.cell * kMeter, inv = 1.f / cell;
  const float x0 = cx * cell, z0 = cz * cell, side = N * cell;
  // the two topmost surfaces: under leaves the ground is the second
  std::vector<float> top((size_t)N * N, kNone), second((size_t)N * N, kNone);
  std::vector<u32> tod((size_t)N * N, UINT32_MAX);  // level << 24 | color
  for (size_t l = 0; l < levels.size(); l++) {
    const auto& rt = *levels[l];
    f.levels.push_back((u64)levels[l].get());
    u32 stack[64];
    int sp = 0;
    if (!rt.nodes.empty()) {
      stack[sp++] = 0;
    }
    while (sp > 0) {
      const u32 ni = stack[--sp];
      const auto& n = rt.nodes[ni];
      if (n.max[0] < x0 || n.min[0] > x0 + side || n.max[2] < z0 || n.min[2] > z0 + side) {
        continue;
      }
      if (n.b == 0) {
        if (sp < 62) {
          stack[sp++] = n.a;
          stack[sp++] = ni + 1;
        }
        continue;
      }
      for (u32 i = n.a; i < n.a + n.b; i++) {
        const auto& t = rt.tris[i];
        const float ax = (t.v0[0] - x0) * inv - 0.5f, az = (t.v0[2] - z0) * inv - 0.5f;
        const float bx = t.e1[0] * inv, bz = t.e1[2] * inv, gx = t.e2[0] * inv, gz = t.e2[2] * inv;
        const float det = bx * gz - bz * gx;
        if (std::abs(det) < 1e-6f) {
          continue;  // a wall
        }
        const int xa = std::max(0, (int)std::ceil(ax + std::min({0.f, bx, gx})));
        const int xb = std::min(N - 1, (int)std::floor(ax + std::max({0.f, bx, gx})));
        const int za = std::max(0, (int)std::ceil(az + std::min({0.f, bz, gz})));
        const int zb = std::min(N - 1, (int)std::floor(az + std::max({0.f, bz, gz})));
        const float id = 1.f / det;
        for (int z = za; z <= zb; z++) {
          for (int x = xa; x <= xb; x++) {
            const float px = x - ax, pz = z - az;
            const float u = (px * gz - pz * gx) * id, v = (pz * bx - px * bz) * id;
            if (u < -1e-4f || v < -1e-4f || u + v > 1.0002f) {
              continue;
            }
            const float y = (t.v0[1] + t.e1[1] * u + t.e2[1] * v) / kMeter;
            const size_t c = (size_t)z * N + x;
            if (y > top[c]) {
              // (a decal or a second layer a few cm over the first is the same ground)
              if (y > top[c] + 0.6f) {
                second[c] = top[c];
              }
              top[c] = y;
              tod[c] = (u32)l << 24 | (t.tod & 0xffffff);
            } else if (y < top[c] - 0.6f && y > second[c]) {
              second[c] = y;
            }
          }
        }
      }
    }
  }
  auto at = [&](const std::vector<float>& a, int x, int z) {
    return a[(size_t)std::clamp(z, 0, N - 1) * N + std::clamp(x, 0, N - 1)];
  };
  // leaves: most cells around differ from their neighbors by more than a slope would. There the
  // ground below holds the snow that came through
  std::vector<u8> rough((size_t)N * N, 0);
  const float step = std::max(0.35f + 0.8f * full, f.cell * 1.2f);
  for (int z = 0; z < N; z++) {
    for (int x = 0; x < N; x++) {
      const float h = at(top, x, z);
      const float dx = std::abs(at(top, x - 1, z) + at(top, x + 1, z) - 2.f * h);
      const float dz = std::abs(at(top, x, z - 1) + at(top, x, z + 1) - 2.f * h);
      rough[(size_t)z * N + x] = std::max(dx, dz) > step;
    }
  }
  std::vector<int> sum((size_t)(N + 1) * (N + 1), 0);
  for (int z = 0; z < N; z++) {
    for (int x = 0; x < N; x++) {
      sum[(size_t)(z + 1) * (N + 1) + x + 1] = rough[(size_t)z * N + x] + sum[(size_t)z * (N + 1) + x + 1] +
                                               sum[(size_t)(z + 1) * (N + 1) + x] -
                                               sum[(size_t)z * (N + 1) + x];
    }
  }
  std::vector<float> h = top;
  std::vector<float> hold((size_t)N * N, 1.f);
  const int r = which == 0 ? 4 : 2;
  for (int z = 0; z < N; z++) {
    for (int x = 0; x < N; x++) {
      const int xa = std::max(x - r, 0), xb = std::min(x + r + 1, N), za = std::max(z - r, 0),
                zb = std::min(z + r + 1, N);
      const int s = sum[(size_t)zb * (N + 1) + xb] - sum[(size_t)za * (N + 1) + xb] -
                    sum[(size_t)zb * (N + 1) + xa] + sum[(size_t)za * (N + 1) + xa];
      const size_t c = (size_t)z * N + x;
      // (the ground itself, seen beside what hangs over it: a cable 30 m up over Haven's docks sent the
      // planks under it down to the sea's floor, two bare stripes along them)
      const auto ground = [&] {
        bool under = false;
        for (int qz = za; qz < zb; qz++) {
          for (int qx = xa; qx < xb; qx++) {
            const size_t q = (size_t)qz * N + qx;
            if (top[q] < top[c] - step) {
              return false;
            }
            under = under || std::abs(second[q] - top[c]) < 0.3f;
          }
        }
        return under;
      };
      if (s * 2 > (xb - xa) * (zb - za) && second[c] > kNone + 1.f && !ground()) {
        h[c] = second[c];
        hold[c] = 0.6f;
      }
    }
  }
  // what stands narrow over the ground (palm trunks, fences, beams, leaves the test above missed): a
  // heap of snow would hang on it like a sheet. Opened: the lowest, then the highest of it, within r;
  // where that's a step lower, the ground there is taken. Slopes and wide roofs stay
  {
    const int ro = which == 0 ? 6 : 2;  // (0.75 m, 1 m)
    auto pass = [&](std::vector<float>& a, bool low_of) {
      std::vector<float> line(N);
      for (int axis = 0; axis < 2; axis++) {
        for (int i = 0; i < N; i++) {
          for (int j = 0; j < N; j++) {
            float m = low_of ? 1e9f : -1e9f;
            for (int q = std::max(j - ro, 0); q <= std::min(j + ro, N - 1); q++) {
              const float v = axis ? a[(size_t)q * N + i] : a[(size_t)i * N + q];
              m = low_of ? std::min(m, v) : std::max(m, v);
            }
            line[j] = m;
          }
          for (int j = 0; j < N; j++) {
            (axis ? a[(size_t)j * N + i] : a[(size_t)i * N + j]) = line[j];
          }
        }
      }
    };
    std::vector<float> open = h;
    pass(open, true);
    pass(open, false);
    for (size_t c = 0; c < h.size(); c++) {
      if (h[c] > open[c] + step) {
        // (nothing under it, as leaves over the sea: none)
        h[c] = open[c];
        hold[c] *= 0.8f;
      }
    }
  }
  // the lowest of each cell and those around it: the ground goes on under the foot of the walls, and
  // thin posts go away
  std::vector<float> low((size_t)N * N);
  for (int z = 0; z < N; z++) {
    for (int x = 0; x < N; x++) {
      float m = at(h, x, z);
      const float here = m;
      for (int k = 0; k < 8 && m > kNone + 1.f; k++) {
        static const int d[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
        const float q = at(h, x + d[k][0], z + d[k][1]);
        // (a real step only: a slope stays where it is)
        if (q > kNone + 1.f && q < here - step) {
          m = std::min(m, q);
        }
      }
      low[(size_t)z * N + x] = m;
    }
  }
  // how much lies: less the steeper; none over a drop, growing back within the first half meter
  std::vector<float> dist((size_t)N * N, 1e3f);
  std::vector<float> slope((size_t)N * N, 0.f);
  for (int z = 0; z < N; z++) {
    for (int x = 0; x < N; x++) {
      const size_t c = (size_t)z * N + x;
      const float y = low[c];
      if (y < kNone + 1.f) {
        dist[c] = 0.f;
        continue;
      }
      float g[2] = {0.f, 0.f};
      bool drop = false;
      for (int a = 0; a < 2; a++) {
        float best = 0.f;
        int n = 0;
        for (int s = -1; s <= 1; s += 2) {
          const float q = a ? at(low, x, z + s) : at(low, x + s, z);
          if (q < y - step) {
            drop = true;
          } else if (q < y + step) {
            best += (q - y) * s;
            n++;
          }
        }
        g[a] = n ? best / (n * f.cell) : 0.f;
      }
      const float up = 1.f / std::sqrt(1.f + g[0] * g[0] + g[1] * g[1]);
      const float t = std::clamp((up - 0.5f) / 0.3f, 0.f, 1.f);
      slope[c] = t * t * (3.f - 2.f * t);
      if (drop || slope[c] < 0.05f) {
        dist[c] = 0.f;
      }
    }
  }
  // (the distance to such a place, over ground that is one with this: not up or down a step)
  for (int pass = 0; pass < 2; pass++) {
    auto relax = [&](int x, int z, int dx, int dz, float len) {
      const int qx = x + dx, qz = z + dz;
      if (qx < 0 || qz < 0 || qx >= N || qz >= N) {
        return;
      }
      const size_t c = (size_t)z * N + x, q = (size_t)qz * N + qx;
      if (std::abs(low[c] - low[q]) < step) {
        dist[c] = std::min(dist[c], dist[q] + len * f.cell);
      }
    };
    for (int z = 0; z < N; z++) {
      for (int x = 0; x < N; x++) {
        relax(x, z, -1, 0, 1.f);
        relax(x, z, 0, -1, 1.f);
        relax(x, z, -1, -1, 1.414f);
        relax(x, z, 1, -1, 1.414f);
      }
    }
    for (int z = N - 1; z >= 0; z--) {
      for (int x = N - 1; x >= 0; x--) {
        relax(x, z, 1, 0, 1.f);
        relax(x, z, 0, 1, 1.f);
        relax(x, z, 1, 1, 1.414f);
        relax(x, z, -1, 1, 1.414f);
      }
    }
  }
  f.hc.resize((size_t)N * N * 2);
  for (int z = 0; z < N; z++) {
    for (int x = 0; x < N; x++) {
      const size_t c = (size_t)z * N + x;
      const float e = std::clamp(dist[c] / 0.6f, 0.f, 1.f);
      const float wx = (cx + x + 0.5f) * f.cell, wz = (cz + z + 0.5f) * f.cell;
      const float drift = 0.78f + 0.3f * noise2(wx * 0.23f, wz * 0.23f) + 0.14f * noise2(wx * 0.9f, wz * 0.9f);
      f.hc[c * 2] = low[c];
      f.hc[c * 2 + 1] = low[c] < kNone + 1.f ? 0.f : slope[c] * std::sqrt(e) * hold[c] * drift;
    }
  }
  // the snow evens out what's under it: its full surface blurred along the ground (not across steps),
  // and how much lies made to match
  if (full > 0.02f) {
    const int rb = std::clamp((int)std::lround((0.15f + 0.8f * full) / f.cell), 1, 7);
    std::vector<float> t((size_t)N * N), t2((size_t)N * N);
    for (size_t c = 0; c < t.size(); c++) {
      t[c] = low[c] + full * f.hc[c * 2 + 1];
    }
    for (int pass = 0; pass < 4; pass++) {
      const size_t stride = pass & 1 ? N : 1;
      for (int z = 0; z < N; z++) {
        for (int x = 0; x < N; x++) {
          const size_t c = (size_t)z * N + x;
          const int j = pass & 1 ? z : x;
          float total = t[c], w = 1.f;
          for (int side = -1; side <= 1; side += 2) {
            size_t q = c;
            for (int k = 1; k <= rb; k++) {
              const int jj = j + side * k;
              if (jj < 0 || jj >= N) {
                break;
              }
              const size_t next = side > 0 ? q + stride : q - stride;
              if (std::abs(low[next] - low[q]) > step || f.hc[next * 2 + 1] <= 0.f) {
                break;
              }
              q = next;
              total += t[q];
              w += 1.f;
            }
          }
          t2[c] = total / w;
        }
      }
      t.swap(t2);
    }
    for (size_t c = 0; c < t.size(); c++) {
      float& k = f.hc[c * 2 + 1];
      if (k > 0.f) {
        // (the thin edges stay where they were)
        const float e = std::clamp(dist[c] / 0.6f, 0.f, 1.f);
        k += (std::clamp((t[c] - low[c]) / full, 0.1f, 1.5f) - k) * e;
      }
    }
  }
  if (which == 1) {
    // the baked light over the ground, by blocks: the mean of their cells' colors at each hour
    const int B = N / kLightN;
    f.light.assign((size_t)kLightN * kLightN * 8, 0);
    std::vector<u8> has((size_t)kLightN * kLightN, 0);
    for (int z = 0; z < kLightN; z++) {
      for (int x = 0; x < kLightN; x++) {
        u32 total[8][4] = {};
        u32 n = 0;
        for (int k = 0; k < B * B; k++) {
          const u32 id = tod[(size_t)(z * B + k / B) * N + x * B + k % B];
          if (id == UINT32_MAX) {
            continue;
          }
          const auto& pal = levels[id >> 24]->palettes;
          const size_t base = (size_t)(id & 0xffffff) * 8;
          if (base + 8 > pal.size()) {
            continue;
          }
          n++;
          for (int p = 0; p < 8; p++) {
            for (int c = 0; c < 4; c++) {
              total[p][c] += (pal[base + p] >> (8 * c)) & 0xff;
            }
          }
        }
        if (n) {
          has[(size_t)z * kLightN + x] = 1;
          for (int p = 0; p < 8; p++) {
            u32 v = 0;
            for (int c = 0; c < 4; c++) {
              v |= (total[p][c] / n) << (8 * c);
            }
            f.light[((size_t)z * kLightN + x) * 8 + p] = v;
          }
        }
      }
    }
    // (blocks with nothing take a neighbor's: no dark rims)
    for (int pass = 0; pass < 6; pass++) {
      const auto old = has;
      for (int z = 0; z < kLightN; z++) {
        for (int x = 0; x < kLightN; x++) {
          const size_t c = (size_t)z * kLightN + x;
          for (int k = 0; k < 4 && !has[c]; k++) {
            const int qx = x + (k == 0) - (k == 1), qz = z + (k == 2) - (k == 3);
            if (qx >= 0 && qz >= 0 && qx < kLightN && qz < kLightN && old[(size_t)qz * kLightN + qx]) {
              std::memcpy(&f.light[c * 8], &f.light[((size_t)qz * kLightN + qx) * 8], 32);
              has[c] = 1;
            }
          }
        }
      }
    }
  }
  f.ok = true;
  f.ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
  return f;
}

struct Snow {
  EnhancedSnowFrame frame;
  Field field[2];
  std::future<Field> job[2];
  GLuint field_tex[2] = {0, 0};
  GLuint light_tex = 0;
  tfrag3::PackedTimeOfDay light;
  std::vector<math::Vector<u8, 4>> light_now;
  std::vector<u8> trail;
  GLuint trail_tex = 0;
  int tx = 0, tz = 0;  // the trail map's corner, in its cells (world); wraps around
  bool trail_on = false, trail_dirty = false;
  float refill = 0.f;
  float last_step[2] = {0.f, 0.f};
  bool left = false, stepped = false;
  GLuint vao = 0, vbo = 0, ibo = 0;
  GoalBackgroundCameraData camera;
  bool camera_ok = false;
  float lift = 0.f;
} g_s;

int wrap(int v, int n) {
  v %= n;
  return v < 0 ? v + n : v;
}

// height and hold at a place (m); false: outside, or nothing there
bool sample(const Field& f, float x, float z, float* h, float* hold) {
  if (!f.ok) {
    return false;
  }
  const float fx = x / f.cell - f.cx - 0.5f, fz = z / f.cell - f.cz - 0.5f;
  const int ix = (int)std::floor(fx), iz = (int)std::floor(fz);
  if (ix < 0 || iz < 0 || ix >= f.n - 1 || iz >= f.n - 1) {
    return false;
  }
  const float wx = fx - ix, wz = fz - iz;
  const float* a = &f.hc[((size_t)iz * f.n + ix) * 2];
  const float* b = a + f.n * 2;
  if (std::min({a[0], a[2], b[0], b[2]}) < kNone + 1.f) {
    return false;
  }
  auto mix2 = [&](int k) {
    const float p = a[k] + (a[k + 2] - a[k]) * wx, q = b[k] + (b[k + 2] - b[k]) * wx;
    return p + (q - p) * wz;
  };
  *h = mix2(0);
  *hold = mix2(1);
  return true;
}

// how far someone sinks into d m of snow: to the ground in a little, less than a third of a lot
float sink(float d) {
  return d < 0.1f ? d : 0.1f + 0.22f * (1.f - std::exp(-(d - 0.1f) / 0.35f));
}

// press the trail map down (to: 0..1 of the depth left) where shape(dx, dz) says, 0..1; rim: pushed up
template <typename F>
void stamp(float x, float z, float radius, float to, F shape) {
  const int xa = (int)std::floor((x - radius) / kTrailCell), xb = (int)std::ceil((x + radius) / kTrailCell);
  const int za = (int)std::floor((z - radius) / kTrailCell), zb = (int)std::ceil((z + radius) / kTrailCell);
  for (int cz = std::max(za, g_s.tz); cz <= std::min(zb, g_s.tz + kTrailN - 1); cz++) {
    for (int cx = std::max(xa, g_s.tx); cx <= std::min(xb, g_s.tx + kTrailN - 1); cx++) {
      const float dx = (cx + 0.5f) * kTrailCell - x, dz = (cz + 0.5f) * kTrailCell - z;
      const float s = shape(dx, dz);  // 1 pressed .. 0 untouched, below 0: the rim
      u8& v = g_s.trail[(size_t)wrap(cz, kTrailN) * kTrailN + wrap(cx, kTrailN)];
      if (s > 0.f) {
        const float want = kTrailFull * (1.f + (to - 1.f) * std::min(s, 1.f));
        v = (u8)std::min((float)v, want);
      } else if (s < 0.f && v >= kTrailFull - 1.f) {
        v = (u8)std::max((float)v, kTrailFull - s * 55.f);
      }
    }
  }
  g_s.trail_dirty = true;
}

float smooth(float a, float b, float x) {
  const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
  return t * t * (3.f - 2.f * t);
}

void update_trails() {
  auto& s = g_s;
  const auto& pl = g_enhanced_player;
  if (!pl.valid) {
    return;
  }
  const float px = pl.pos[0] / kMeter, pz = pl.pos[2] / kMeter;
  const int tx = (int)std::floor(px / kTrailCell) - kTrailN / 2, tz = (int)std::floor(pz / kTrailCell) - kTrailN / 2;
  if (s.trail.empty() || !s.trail_on || std::abs(tx - s.tx) >= kTrailN || std::abs(tz - s.tz) >= kTrailN) {
    s.trail.assign((size_t)kTrailN * kTrailN, (u8)kTrailFull);
    s.tx = tx;
    s.tz = tz;
    s.trail_on = true;
    s.trail_dirty = true;
    s.stepped = false;
  }
  // the cells that came in: untouched
  while (s.tx != tx) {
    const int d = tx > s.tx ? 1 : -1, c = d > 0 ? s.tx + kTrailN : s.tx - 1;
    for (int z = 0; z < kTrailN; z++) {
      s.trail[(size_t)z * kTrailN + wrap(c, kTrailN)] = (u8)kTrailFull;
    }
    s.tx += d;
  }
  while (s.tz != tz) {
    const int d = tz > s.tz ? 1 : -1, c = d > 0 ? s.tz + kTrailN : s.tz - 1;
    std::memset(&s.trail[(size_t)wrap(c, kTrailN) * kTrailN], (u8)kTrailFull, kTrailN);
    s.tz += d;
  }
  // new snow fills them, over about four minutes of a heavy fall
  s.refill += s.frame.dt * s.frame.snowfall * kTrailFull / 240.f;
  if (s.refill >= 4.f) {
    const int up = (int)s.refill;
    s.refill -= up;
    for (auto& v : s.trail) {
      v = v < kTrailFull ? (u8)std::min<int>(v + up, (int)kTrailFull) : v > kTrailFull ? (u8)(v - 1) : v;
    }
    s.trail_dirty = true;
  }
  const float d = enhanced_snow_depth_at(pl.pos);
  const float mx = px - s.last_step[0], mz = pz - s.last_step[1], moved = std::hypot(mx, mz);
  if (!s.stepped || moved > 4.f) {
    s.last_step[0] = px;
    s.last_step[1] = pz;
    s.stepped = true;
  } else if (d > 0.02f && pl.state >= 1 && pl.state <= 4) {
    const bool foot = pl.state == 1 || pl.state == 3;
    const float under = 1.f - sink(d) / d;  // of the depth, what's left under a foot
    if (foot && moved > 0.55f) {
      const float fx = mx / moved, fz = mz / moved, side = s.left ? 0.13f : -0.13f;
      s.left = !s.left;
      // the legs plough a furrow once he sinks past his ankles
      if (sink(d) > 0.14f) {
        const float half = moved * 0.5f, cx = px - mx * 0.5f, cz = pz - mz * 0.5f;
        stamp(cx, cz, half + 0.5f, 1.f - 0.55f * sink(d) / d, [&](float dx, float dz) {
          const float al = std::max(std::abs(dx * fx + dz * fz) - half, 0.f), ac = dx * fz - dz * fx;
          const float q = std::hypot(al, ac);
          return q < 0.34f ? 1.f - smooth(0.14f, 0.34f, q) : -0.6f * (1.f - smooth(0.34f, 0.48f, q)) * smooth(0.34f, 0.37f, q);
        });
      }
      stamp(px + fz * side, pz - fx * side, 0.34f, std::max(under - 0.02f / d, 0.f), [&](float dx, float dz) {
        const float al = dx * fx + dz * fz, ac = dx * fz - dz * fx;
        const float w = 0.085f + 0.025f * smooth(-0.1f, 0.1f, al);  // the toes are wider
        const float q = std::sqrt(al * al / (0.17f * 0.17f) + ac * ac / (w * w));
        return q < 1.15f ? 1.f - smooth(0.85f, 1.15f, q) : -(1.f - smooth(1.15f, 1.7f, q)) * smooth(1.15f, 1.25f, q);
      });
      s.last_step[0] = px;
      s.last_step[1] = pz;
    } else if (!foot && moved > 0.12f) {
      // a vehicle's or the board's furrow
      const float fx = mx / moved, fz = mz / moved, wide = pl.state == 2 ? 0.95f : 0.3f;
      const float half = moved * 0.5f;
      stamp(px - mx * 0.5f, pz - mz * 0.5f, wide + half + 0.4f, pl.state == 2 ? 0.25f : 0.6f, [&](float dx, float dz) {
        const float al = std::max(std::abs(dx * fx + dz * fz) - half, 0.f), ac = dx * fz - dz * fx;
        const float q = std::hypot(al, ac);
        return q < wide ? 1.f - smooth(wide * 0.7f, wide, q) : -(1.f - smooth(wide, wide + 0.25f, q)) * smooth(wide, wide + 0.05f, q);
      });
      s.last_step[0] = px;
      s.last_step[1] = pz;
    }
  } else if (moved > 0.55f) {
    s.last_step[0] = px;
    s.last_step[1] = pz;
  }
  // everyone else wades: down to their feet
  const auto ps = enhanced_pushers_now();
  for (int i = 0; i < ps.count; i++) {
    const float r = std::clamp(ps.pos[i][3] / kMeter * 0.45f, 0.25f, 1.6f);
    const float pd = enhanced_snow_depth_at(ps.pos[i]);
    if (pd > 0.02f) {
      // (5 cm trodden flat stay: the ground showed through in specks)
      stamp(ps.pos[i][0] / kMeter, ps.pos[i][2] / kMeter, r + 0.2f, std::clamp(0.05f / pd, 0.12f, 0.9f), [&](float dx, float dz) {
        const float q = std::hypot(dx, dz);
        return q < r ? 1.f - smooth(r * 0.55f, r, q) : 0.f;
      });
    }
  }
  // an explosion blows it away
  for (int i = 0; i < g_enhanced_blast_push.count; i++) {
    const float* b = g_enhanced_blast_push.pos[i];
    const float r = std::clamp(b[3] / kMeter * 0.5f, 0.5f, 4.f);
    if (enhanced_snow_depth_at(b) > 0.02f) {
      stamp(b[0] / kMeter, b[2] / kMeter, r * 1.3f, 0.05f, [&](float dx, float dz) {
        const float q = std::hypot(dx, dz) * (0.9f + 0.2f * noise2(dx * 3.f + 50.f, dz * 3.f + 50.f));
        return q < r ? 1.f - smooth(r * 0.4f, r, q) : -(1.f - smooth(r, r * 1.3f, q)) * smooth(r, r * 1.05f, q);
      });
    }
  }
}

GLuint make_tex(GLint internal, int n, GLenum format, GLenum type, GLenum wrap_mode, GLenum filter) {
  GLuint t = 0;
  glGenTextures(1, &t);
  glBindTexture(GL_TEXTURE_2D, t);
  glTexImage2D(GL_TEXTURE_2D, 0, internal, n, n, 0, format, type, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap_mode);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap_mode);
  return t;
}

void make_gl() {
  auto& s = g_s;
  std::vector<s16> v;
  std::vector<u32> idx;
  for (int z = 0; z <= kGridN; z++) {
    for (int x = 0; x <= kGridN; x++) {
      v.push_back((s16)(x - kGridN / 2));
      v.push_back((s16)(z - kGridN / 2));
    }
  }
  for (int z = 0; z < kGridN; z++) {
    for (int x = 0; x < kGridN; x++) {
      const u32 a = z * (kGridN + 1) + x, b = a + kGridN + 1;
      for (u32 i : {a, b, a + 1, a + 1, b, b + 1}) {
        idx.push_back(i);
      }
    }
  }
  glGenVertexArrays(1, &s.vao);
  glGenBuffers(1, &s.vbo);
  glGenBuffers(1, &s.ibo);
  glBindVertexArray(s.vao);
  glBindBuffer(GL_ARRAY_BUFFER, s.vbo);
  glBufferData(GL_ARRAY_BUFFER, v.size() * sizeof(s16), v.data(), GL_STATIC_DRAW);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_SHORT, GL_FALSE, 0, nullptr);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, s.ibo);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx.size() * sizeof(u32), idx.data(), GL_STATIC_DRAW);
  glBindVertexArray(0);
  for (int i = 0; i < 2; i++) {
    s.field_tex[i] = make_tex(GL_RG32F, kN[i], GL_RG, GL_FLOAT, GL_CLAMP_TO_EDGE, GL_LINEAR);
  }
  s.light_tex = make_tex(GL_RGBA8, kLightN, GL_RGBA, GL_UNSIGNED_BYTE, GL_CLAMP_TO_EDGE, GL_LINEAR);
  s.trail_tex = make_tex(GL_R8, kTrailN, GL_RED, GL_UNSIGNED_BYTE, GL_REPEAT, GL_LINEAR);
  s.trail_dirty = true;
  glBindTexture(GL_TEXTURE_2D, 0);
}
}  // namespace

std::atomic<float> g_enhanced_snow_lift{0.f};

void enhanced_snow_camera(const GoalBackgroundCameraData& camera) {
  g_s.camera = camera;
  g_s.camera_ok = true;
}

float enhanced_snow_depth_at(const float pos[3]) {
  if (g_s.frame.depth < 0.005f) {
    return 0.f;
  }
  const float x = pos[0] / kMeter, y = pos[1] / kMeter, z = pos[2] / kMeter;
  float h, hold;
  if (!sample(g_s.field[0], x, z, &h, &hold) && !sample(g_s.field[1], x, z, &h, &hold)) {
    return 0.f;
  }
  // (0.8 m over or under the ground there: on something else)
  return std::abs(y - h) > 0.8f ? 0.f : g_s.frame.depth * hold;
}

float enhanced_snow_cover_now() {
  return g_s.frame.cover;
}

float enhanced_snow_depth_now() {
  return g_s.frame.depth;
}

void enhanced_snow_update(const EnhancedSnowFrame& frame) {
  auto& s = g_s;
  s.frame = frame;
  const auto& cam = g_enhanced_camera;
  if (frame.depth < 0.005f || !cam.valid || frame.levels.empty()) {
    s.frame.depth = 0.f;
    s.trail_on = false;
    s.lift = 0.f;
    g_enhanced_snow_lift = 0.f;
    return;
  }
  if (!s.vao) {
    make_gl();
  }
  std::vector<u64> now;
  for (const auto& l : frame.levels) {
    now.push_back((u64)l.get());
  }
  for (int i = 0; i < 2; i++) {
    auto& f = s.field[i];
    if (s.job[i].valid()) {
      if (s.job[i].wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        continue;
      }
      f = s.job[i].get();
      glBindTexture(GL_TEXTURE_2D, s.field_tex[i]);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, f.n, f.n, GL_RG, GL_FLOAT, f.hc.data());
      glBindTexture(GL_TEXTURE_2D, 0);
      if (i == 1) {
        s.light.color_count = kLightN * kLightN;
        s.light.data.resize((size_t)kLightN * kLightN * 32);
        for (int c = 0; c < kLightN * kLightN; c++) {
          for (int p = 0; p < 8; p++) {
            for (int k = 0; k < 4; k++) {
              s.light.read(c, p, k) = (f.light[(size_t)c * 8 + p] >> (8 * k)) & 0xff;
            }
          }
        }
      }
      static const bool log = std::getenv("JAK_ENHANCED_SNOW_LOG") != nullptr;
      if (log) {
        lg::info("[enhanced] snow grid {}: {:.0f} ms, corner {:.0f} {:.0f} m", i, f.ms, f.cx * f.cell, f.cz * f.cell);
      }
    }
    const float cell = kCell[i] * kMeter;
    const int cx = (int)std::floor(cam.trans[0] / cell) - kN[i] / 2, cz = (int)std::floor(cam.trans[2] / cell) - kN[i] / 2;
    const float off = std::max(std::abs(cx - f.cx), std::abs(cz - f.cz)) * kCell[i];
    if (!f.ok || off > kMove[i] || f.levels != now || f.full != frame.full) {
      // (the coarse grid's corner on its light's blocks: the same places each time)
      const int snap = i == 1 ? kN[1] / kLightN : 1;
      s.job[i] = std::async(std::launch::async, build_field, frame.levels, (int)std::floor((float)cx / snap) * snap,
                            (int)std::floor((float)cz / snap) * snap, i, frame.full);
    }
  }
  update_trails();
  // Jak stands on it, as deep as he sinks: eased, held while he's in the air
  const auto& pl = g_enhanced_player;
  float want = s.lift;
  if (pl.valid) {
    const float d = enhanced_snow_depth_at(pl.pos);
    if (pl.state == 1 || pl.state == 3) {
      want = d - sink(d);
    } else if (pl.state == 4) {
      want = d * 0.6f;
    } else if (pl.state != 0 || (pl.flags & 1)) {
      want = 0.f;
    }
  }
  s.lift += (want - s.lift) * (1.f - std::exp(-frame.dt * 9.f));
  g_enhanced_snow_lift = s.lift * kMeter;
  static const bool log = std::getenv("JAK_ENHANCED_SNOW_LOG") != nullptr;
  static float log_t = 0.f;
  if (log && (log_t += frame.dt) > 2.f) {
    log_t = 0.f;
    lg::info("[enhanced] snow: {:.2f} m, {:.2f} under Jak (state {}, flags {}), lifted {:.2f} m", frame.depth,
             enhanced_snow_depth_at(pl.pos), pl.state, pl.flags, s.lift);
  }
}

void enhanced_draw_snow(SharedRenderState* render_state, ScopedProfilerNode& prof) {
  auto& s = g_s;
  auto& sh = render_state->shaders[ShaderId::ENH_SNOW];
  if (!s.camera_ok || s.frame.depth < 0.005f || !s.field[1].ok || !s.vao || !sh.okay()) {
    s.camera_ok = false;
    return;
  }
  s.camera_ok = false;  // (this frame's only)
  EnhancedNormalTarget normals;
  first_tfrag_draw_setup(s.camera, render_state, ShaderId::ENH_SNOW);
  const auto id = sh.id();
  s.light_now.resize(s.light.color_count);
  interp_time_of_day(s.camera.itimes, s.light, s.light_now.data());
  GLuint tex[4] = {s.field[0].ok ? s.field_tex[0] : s.field_tex[1], s.field_tex[1], s.trail_tex, s.light_tex};
  static const char* names[4] = {"snow_near", "snow_far", "snow_trail", "snow_light"};
  for (int i = 0; i < 4; i++) {
    glActiveTexture(GL_TEXTURE11 + i);
    glBindTexture(GL_TEXTURE_2D, tex[i]);
    glUniform1i(glGetUniformLocation(id, names[i]), 11 + i);
  }
  glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kLightN, kLightN, GL_RGBA, GL_UNSIGNED_BYTE, s.light_now.data());
  if (s.trail_dirty && !s.trail.empty()) {
    glActiveTexture(GL_TEXTURE13);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kTrailN, kTrailN, GL_RED, GL_UNSIGNED_BYTE, s.trail.data());
    s.trail_dirty = false;
  }
  {
    // (blocks with nothing, black, left out)
    float total = 0.f;
    int n = 0;
    for (const auto& v : s.light_now) {
      const float l = v[0] * 0.3f + v[1] * 0.59f + v[2] * 0.11f;
      if (l > 2.f) {
        total += l;
        n++;
      }
    }
    glUniform1f(glGetUniformLocation(id, "snow_open"), n ? total / n / 255.f : 0.f);
  }
  glActiveTexture(GL_TEXTURE0);
  // each grid's corner (m) and side
  const Field& nf = s.field[0].ok ? s.field[0] : s.field[1];
  const Field& ff = s.field[1];
  glUniform4f(glGetUniformLocation(id, "near_grid"), nf.cx * nf.cell, nf.cz * nf.cell, nf.cell * nf.n, nf.cell);
  glUniform4f(glGetUniformLocation(id, "far_grid"), ff.cx * ff.cell, ff.cz * ff.cell, ff.cell * ff.n, ff.cell);
  glUniform4f(glGetUniformLocation(id, "trail_grid"), s.tx * kTrailCell, s.tz * kTrailCell, kTrailN * kTrailCell,
              s.trail_on ? 255.f / kTrailFull : 0.f);
  glUniform1f(glGetUniformLocation(id, "snow_depth"), s.frame.depth);
  {
    const float* d = g_enhanced_sun.dir;
    const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    const bool sun = g_enhanced_sun.valid && len > 1e-6f && d[1] > 0.f;
    glUniform3f(glGetUniformLocation(id, "enh_sun"), sun ? d[0] / len : 0.f, sun ? d[1] / len : 1.f,
                sun ? d[2] / len : 0.f);
  }
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_GEQUAL);
  glDepthMask(GL_TRUE);
  glDisable(GL_BLEND);
  glDisable(GL_CULL_FACE);
  glDisable(GL_PRIMITIVE_RESTART);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glBindVertexArray(s.vao);
  const float cx = s.camera.trans[0] / kMeter, cz = s.camera.trans[2] / kMeter;
  float inner = 0.f, ix = 0.f, iz = 0.f;
  for (float q : kRing) {
    // (on its own cells: the vertices stay on the same spots as the camera moves)
    const float ox = std::floor(cx / q) * q, oz = std::floor(cz / q) * q;
    glUniform3f(glGetUniformLocation(id, "ring"), ox, oz, q);
    // (what the finer grid inside covers is its own)
    glUniform3f(glGetUniformLocation(id, "ring_hole"), ix, iz, inner);
    glDrawElements(GL_TRIANGLES, kGridN * kGridN * 6, GL_UNSIGNED_INT, nullptr);
    prof.add_draw_call();
    prof.add_tri(kGridN * kGridN * 2);
    inner = q * (kGridN / 2 - 2);
    ix = ox;
    iz = oz;
  }
  glEnable(GL_PRIMITIVE_RESTART);
  glBindVertexArray(0);
}
