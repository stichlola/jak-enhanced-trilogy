#pragma once

#include "common/dma/dma_chain_read.h"

#include "game/graphics/opengl_renderer/BucketRenderer.h"
#include "game/graphics/opengl_renderer/SkyBlendCommon.h"
#include "game/graphics/pipelines/opengl.h"

// declared here so the tests can call them
void blend_sky_initial_fast(u8 intensity, u8* out, const u8* in, u32 size);
void blend_sky_fast(u8 intensity, u8* out, const u8* in, u32 size);

class SkyBlendCPU {
 public:
  SkyBlendCPU();
  ~SkyBlendCPU();

  SkyBlendStats do_sky_blends(DmaFollower& dma,
                              SharedRenderState* render_state,
                              ScopedProfilerNode& prof);
  void init_textures(TexturePool& tex_pool, GameVersion version);

 private:
  static constexpr int m_sizes[2] = {32, 64};
  // Enhanced: the side of the picture blended now (the HD textures' skies are 4x the game's)
  int m_side[2] = {32, 64};
  std::vector<u8> m_texture_data[2];
  std::vector<u8> m_fitted;

  struct TexInfo {
    GLuint gl;
    u32 tbp;
    GpuTexture* tex;
  } m_textures[2];
};
