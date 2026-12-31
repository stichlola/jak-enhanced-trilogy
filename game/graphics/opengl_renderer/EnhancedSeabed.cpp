#include "EnhancedSeabed.h"

#include "game/graphics/opengl_renderer/EnhancedPost.h"

EnhancedSeabed g_enhanced_seabed;

namespace {
GLint g_old_draw = 0;
GLboolean g_old_blend = GL_FALSE;
}  // namespace

void enhanced_seabed_start(int w, int h) {
  auto& s = g_enhanced_seabed;
  s.drawn = false;
  GLint old_draw = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &old_draw);
  if (s.w != w || s.h != h) {
    EnhancedPost::note_realloc("seabed", w, h);
    GLint act = 0, old = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &act);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &old);
    if (s.fbo) {
      glDeleteFramebuffers(1, &s.fbo);
      glDeleteTextures(1, &s.color);
      glDeleteTextures(1, &s.depth);
    }
    glGenFramebuffers(1, &s.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s.fbo);
    for (int i = 0; i < 2; i++) {
      GLuint& tex = i ? s.depth : s.color;
      glGenTextures(1, &tex);
      glBindTexture(GL_TEXTURE_2D, tex);
      glTexStorage2D(GL_TEXTURE_2D, 1, i ? GL_DEPTH_COMPONENT24 : GL_RGBA8, w, h);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, i ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0,
                             GL_TEXTURE_2D, tex, 0);
    }
    s.w = w;
    s.h = h;
    glBindTexture(GL_TEXTURE_2D, old);
    glActiveTexture(act);
  }
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s.fbo);
  GLboolean mask = GL_TRUE;
  glGetBooleanv(GL_DEPTH_WRITEMASK, &mask);
  glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glDepthMask(GL_TRUE);
  // (the game's depth: 0 is far)
  const float none[4] = {0.f, 0.f, 0.f, 0.f}, far_away = 0.f;
  glClearBufferfv(GL_COLOR, 0, none);
  glClearBufferfv(GL_DEPTH, 0, &far_away);
  glDepthMask(mask);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, old_draw);
  s.active = true;
}

bool enhanced_seabed_begin(GLuint program) {
  auto& s = g_enhanced_seabed;
  if (!s.active) {
    return false;
  }
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &g_old_draw);
  g_old_blend = glIsEnabled(GL_BLEND);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s.fbo);
  glEnable(GL_CLIP_DISTANCE0);
  glUniform1f(glGetUniformLocation(program, "enh_clip_top"), 1.5f * 4096.f);  // (the near ocean's waves reach over a meter up)
  s.drawn = true;
  return true;
}

void enhanced_seabed_end(GLuint) {
  glDisable(GL_CLIP_DISTANCE0);
  if (g_old_blend) {
    glEnable(GL_BLEND);
  }
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_old_draw);
}
