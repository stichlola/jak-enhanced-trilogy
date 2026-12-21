#pragma once

#include <string>

#include "common/common_types.h"

/*!
 * Jak Enhanced: the GPU time of work that is spread over several stretches of a frame (the grass
 * fields drawn with each shrub tree, the scenery's instanced models, a level's trees). Each stretch
 * is a pair of timestamp queries (they nest, unlike GL_TIME_ELAPSED); a frame's stretches are summed
 * and read back a few frames later without ever waiting for the GPU.
 *
 *   static EnhancedGpuSpan span("grass");
 *   EnhancedGpuSpan::Scope scope(span, render_state->frame_idx);
 *
 * enhanced_gpu_spans_report() gives the means since the last call, "grass 1.23 scenery 0.40"
 * (ms a frame, over the frames that had any), in the log every 5 s as "[enhanced] spans ...".
 * Off with the pass timers ("debug": {"pass_timers": 0}). As those, under vsync with spare time
 * the GPU clocks down: compare variants cycled in one run.
 */
struct EnhancedGpuSpan {
  static constexpr int kFrames = 4;
  static constexpr int kPairs = 64;  // stretches a frame (more are not timed)

  explicit EnhancedGpuSpan(const char* name);
  EnhancedGpuSpan(const EnhancedGpuSpan&) = delete;
  EnhancedGpuSpan& operator=(const EnhancedGpuSpan&) = delete;

  struct Scope {
    Scope(EnhancedGpuSpan& span, u64 frame);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

   private:
    EnhancedGpuSpan* m_span = nullptr;
    int m_slot = 0;
    int m_pair = -1;
  };

  const char* name;
  // a counter for the report (triangles, copies, blades: the mean a frame next to the time)
  void count(u64 n) { m_slot_count[m_cur] += n; }

  // (internal)
  unsigned m_q[kFrames][kPairs][2] = {};
  int m_used[kFrames] = {};
  u64 m_frame[kFrames] = {~0ull, ~0ull, ~0ull, ~0ull};
  bool m_made = false;
  double m_sum_ms = 0.0;
  int m_n = 0;
  u64 m_count = 0;
  u64 m_slot_count[kFrames] = {};
  int m_cur = 0;  // the slot of the frame being drawn
  int m_depth = 0;  // (a scope inside a scope of the same span: the outer one times it)
};

// "name ms [count] ..." for every span that ran since the last call; the sums start over
std::string enhanced_gpu_spans_report();
