#include "EnhancedGpuSpan.h"

#include <vector>

#include "game/graphics/opengl_renderer/EnhancedTune.h"
#include "game/graphics/pipelines/opengl.h"

#include "fmt/core.h"

namespace {
std::vector<EnhancedGpuSpan*>& spans() {
  static std::vector<EnhancedGpuSpan*> all;
  return all;
}

bool spans_on() {
  static const EnhancedTune t_on("debug.pass_timers", 1.f);
  return t_on > 0.5f;
}

// a slot's stretches of an older frame, if the GPU is done with them: summed into the span
void collect(EnhancedGpuSpan& s, int slot) {
  const int used = s.m_used[slot];
  const u64 counted = s.m_slot_count[slot];
  s.m_used[slot] = 0;
  s.m_slot_count[slot] = 0;
  if (used <= 0) {
    return;
  }
  GLint ready = 0;
  glGetQueryObjectiv(s.m_q[slot][used - 1][1], GL_QUERY_RESULT_AVAILABLE, &ready);
  if (!ready) {
    return;  // (never waited for: that frame's sample is dropped)
  }
  double ms = 0.0;
  for (int p = 0; p < used; p++) {
    GLuint64 a = 0, b = 0;
    glGetQueryObjectui64v(s.m_q[slot][p][0], GL_QUERY_RESULT, &a);
    glGetQueryObjectui64v(s.m_q[slot][p][1], GL_QUERY_RESULT, &b);
    if (b > a) {
      ms += (double)(b - a) * 1e-6;
    }
  }
  s.m_sum_ms += ms;
  s.m_count += counted;
  s.m_n++;
}
}  // namespace

EnhancedGpuSpan::EnhancedGpuSpan(const char* nm) : name(nm) {
  spans().push_back(this);
}

EnhancedGpuSpan::Scope::Scope(EnhancedGpuSpan& span, u64 frame) {
  if (!spans_on() || span.m_depth++ > 0) {
    if (spans_on()) {
      m_span = &span;  // (nested: only the depth to undo)
    }
    return;
  }
  m_span = &span;
  if (!span.m_made) {
    glGenQueries(kFrames * kPairs * 2, &span.m_q[0][0][0]);
    span.m_made = true;
  }
  m_slot = (int)(frame % kFrames);
  if (span.m_frame[m_slot] != frame) {
    collect(span, m_slot);
    span.m_frame[m_slot] = frame;
  }
  span.m_cur = m_slot;
  if (span.m_used[m_slot] >= kPairs) {
    return;
  }
  m_pair = span.m_used[m_slot];
  glQueryCounter(span.m_q[m_slot][m_pair][0], GL_TIMESTAMP);
}

EnhancedGpuSpan::Scope::~Scope() {
  if (!m_span) {
    return;
  }
  m_span->m_depth--;
  if (m_pair >= 0) {
    glQueryCounter(m_span->m_q[m_slot][m_pair][1], GL_TIMESTAMP);
    m_span->m_used[m_slot] = m_pair + 1;
  }
}

std::string enhanced_gpu_spans_report() {
  std::string out;
  for (auto* s : spans()) {
    if (s->m_n > 0) {
      out += fmt::format("{}{} {:.2f}", out.empty() ? "" : " ", s->name, s->m_sum_ms / s->m_n);
      if (s->m_count > 0) {
        out += fmt::format(" [{}]", s->m_count / (u64)s->m_n);
      }
    }
    s->m_sum_ms = 0.0;
    s->m_n = 0;
    s->m_count = 0;
  }
  return out;
}
