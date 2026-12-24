#include "Generic2.h"

#include "game/graphics/opengl_renderer/AdgifHandler.h"

#include "third-party/imgui/imgui.h"

Generic2::Generic2(ShaderLibrary& shaders,
                   u32 num_verts,
                   u32 num_frags,
                   u32 num_adgif,
                   u32 num_buckets) {
  m_verts.resize(num_verts);
  m_fragments.resize(num_frags);
  m_adgifs.resize(num_adgif);
  m_buckets.resize(num_buckets);
  m_indices.resize(num_verts * 3);

  opengl_setup(shaders);
}

Generic2::~Generic2() {
  opengl_cleanup();
}

void Generic2::draw_debug_window() {
  ImGui::Checkbox("Alpha 1", &m_alpha_draw_enable[0]);
  ImGui::Checkbox("Alpha 2", &m_alpha_draw_enable[1]);
  ImGui::Checkbox("Alpha 3", &m_alpha_draw_enable[2]);
  ImGui::Checkbox("Alpha 4", &m_alpha_draw_enable[3]);
  ImGui::Checkbox("Alpha 5", &m_alpha_draw_enable[4]);
  ImGui::Checkbox("Alpha 6", &m_alpha_draw_enable[5]);
  ImGui::Checkbox("Alpha 7", &m_alpha_draw_enable[6]);

  ImGui::Text("Max Seen:");
  ImGui::Text(" frag: %d/%d %.1f%%", m_max_frags_seen, (int)m_fragments.size(),
              100.f * m_max_frags_seen / (float)m_fragments.size());
  ImGui::Text(" vert: %d/%d %.1f%%", m_max_verts_seen, (int)m_verts.size(),
              100.f * m_max_verts_seen / (float)m_verts.size());
  ImGui::Text(" adgif: %d/%d %.1f%%", m_max_frags_seen, (int)m_adgifs.size(),
              100.f * m_max_adgifs_seen / (float)m_adgifs.size());
  ImGui::Text(" idx: %d/%d %.1f%%", m_max_frags_seen, (int)m_indices.size(),
              100.f * m_max_indices_seen / (float)m_indices.size());
  ImGui::Text(" bucket: %d/%d %.1f%%", m_max_frags_seen, (int)m_fragments.size(),
              100.f * m_max_frags_seen / (float)m_fragments.size());
}

/*!
 * Main render function for Generic2. This will be passed a DMA "follower" from the main
 * OpenGLRenderer that can read a DMA chain, starting at the DMA "bucket" that was filled by the
 * generic renderer. This renderer is expected to follow the chain until it reaches "next_bucket"
 * and then return.
 */
void Generic2::render_in_mode(DmaFollower& dma,
                              SharedRenderState* render_state,
                              ScopedProfilerNode& prof,
                              Mode mode) {
  m_enh_mode = mode;
  // Generic2 has 3 passes.
  {
    // our first pass is to go over the DMA chain from the game and extract the data into buffers
    auto p = prof.make_scoped_child("dma");
    switch (mode) {
      case Mode::NORMAL:
      case Mode::WARP:
        if (render_state->version == GameVersion::Jak1) {
          process_dma_jak1(dma, render_state->next_bucket);
        } else {
          process_dma_jak2(dma, render_state->next_bucket);
        }
        break;
      case Mode::LIGHTNING:
        process_dma_lightning(dma, render_state->next_bucket);
        break;
      case Mode::PRIM:
        process_dma_prim(dma, render_state->next_bucket);
        break;
      default:
        ASSERT_NOT_REACHED();
    }
  }

  m_empty = m_next_free_vert == 0;

  if (m_enh_before_draws) {
    m_enh_before_draws();
    m_enh_before_draws = nullptr;
  }

  {
    // the next pass is to look at all of that data, and figure out the best order to draw it
    // using OpenGL
    auto p = prof.make_scoped_child("setup");
    switch (mode) {
      case Mode::NORMAL:
        setup_draws(true, true);
        break;
      case Mode::LIGHTNING:
      case Mode::PRIM:
        setup_draws(false, true);
        break;
      case Mode::WARP:
        setup_draws(true, false);
        break;
      default:
        ASSERT_NOT_REACHED();
    }
  }

  {
    // the final pass is the actual drawing.
    auto p = prof.make_scoped_child("drawing");
    do_draws(render_state, p);
  }
}

bool Generic2::is_flat(const float* up) const {
  if (m_next_free_vert == 0) {
    return false;
  }
  // (the vertices are in the camera's axes: their span along the world's up and across it)
  const math::Vector3f u(up[0], up[1], up[2]);
  const math::Vector3f side =
      std::abs(u.x()) < 0.9f ? math::Vector3f(1.f, 0.f, 0.f) : math::Vector3f(0.f, 0.f, 1.f);
  const math::Vector3f axes[3] = {u, u.cross(side).normalized(),
                                  u.cross(u.cross(side)).normalized()};
  float lo[3], hi[3];
  for (int a = 0; a < 3; a++) {
    lo[a] = hi[a] = axes[a].dot(m_verts[0].xyz);
  }
  for (u32 i = 1; i < m_next_free_vert; i++) {
    for (int a = 0; a < 3; a++) {
      const float v = axes[a].dot(m_verts[i].xyz);
      lo[a] = std::min(lo[a], v);
      hi[a] = std::max(hi[a], v);
    }
  }
  const float across = std::max(hi[1] - lo[1], hi[2] - lo[2]);
  return hi[0] - lo[0] < 0.3f * across;
}
