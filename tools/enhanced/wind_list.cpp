// Lists what each level's wind moves, from its .fr3: wind_list <out.tsv> <file.fr3>...
// One line per texture and kind of geometry (tie, tfrag, wind tie, shrub), so a rock or a post that
// sways shows up without visiting the level.
#include <algorithm>
#include <cstdio>
#include <map>
#include <string>

#include "common/custom_data/Tfrag3Data.h"
#include "common/util/FileUtil.h"
#include "common/util/Serializer.h"
#include "common/util/compress.h"

#include "game/graphics/opengl_renderer/loader/EnhancedTieWind.h"

int main(int argc, char** argv) {
  if (argc < 3) {
    printf("wind_list <out.tsv> <file.fr3>...\n");
    return 1;
  }
  FILE* out = fopen(argv[1], "w");
  if (!out) {
    return 1;
  }
  fprintf(out, "level\tgeometry\ttexture\tpage\tkind\tcutout\tholes\tr\tg\tb\ttris\tx\ty\tz\n");
  for (int a = 2; a < argc; a++) {
    const std::string path = argv[a];
    auto data = file_util::read_binary_file(fs::path(path));
    auto raw = compression::decompress_zstd(data.data(), data.size());
    tfrag3::Level lev;
    Serializer ser(raw.data(), raw.size());
    lev.serialize(ser);
    std::string name = path.substr(path.find_last_of("/\\") + 1);
    struct Row {
      u64 tris = 0;
      bool cutout = false;
      float x = 0, y = 0, z = 0;
    };
    std::map<std::pair<std::string, int>, Row> rows;
    auto add = [&](const char* what, int tex, u64 tris, bool cutout, float x, float y, float z) {
      if (tex < 0 || tex >= (int)lev.textures.size()) {
        return;
      }
      auto& r = rows[{what, tex}];
      if (!r.tris) {
        r.x = x / 4096.f, r.y = y / 4096.f, r.z = z / 4096.f;
      }
      r.tris += tris;
      r.cutout |= cutout;
    };
    if (!lev.tie_trees[0].empty()) {
      for (auto& t : lev.tie_trees[0]) {
        t.unpack();
        for (auto& d : t.static_draws) {
          const u32 i = d.unpacked.idx_of_first_idx_in_full_buffer;
          const u32 v = i < t.unpacked.indices.size() ? t.unpacked.indices[i] : 0;
          const bool ok = v < t.unpacked.vertices.size();
          add("tie", d.tree_tex_id, d.num_triangles, d.mode.get_at_enable(),
              ok ? t.unpacked.vertices[v].x : 0, ok ? t.unpacked.vertices[v].y : 0,
              ok ? t.unpacked.vertices[v].z : 0);
        }
        for (auto& d : t.instanced_wind_draws) {
          const auto& m = t.wind_instance_info[d.instance_groups.empty() ? 0 : d.instance_groups[0].instance_idx].matrix[3];
          add("windtie", d.tree_tex_id, d.num_triangles, d.mode.get_at_enable(), m.x(), m.y(), m.z());
        }
      }
    }
    for (auto& t : lev.tfrag_trees[0]) {
      t.unpack();
      for (auto& d : t.draws) {
        const u32 i = d.unpacked.idx_of_first_idx_in_full_buffer;
        const u32 v = i < t.unpacked.indices.size() ? t.unpacked.indices[i] : 0;
        const bool ok = v < t.unpacked.vertices.size();
        add("tfrag", d.tree_tex_id, d.num_triangles, d.mode.get_at_enable(),
            ok ? t.unpacked.vertices[v].x : 0, ok ? t.unpacked.vertices[v].y : 0,
            ok ? t.unpacked.vertices[v].z : 0);
      }
    }
    for (auto& t : lev.shrub_trees) {
      t.unpack();
      for (auto& d : t.static_draws) {
        const u32 v = d.first_index_index < t.indices.size() ? t.indices[d.first_index_index] : 0;
        const bool ok = v < t.unpacked.vertices.size();
        add("shrub", d.tree_tex_id, d.num_triangles, d.mode.get_at_enable(),
            ok ? t.unpacked.vertices[v].x : 0, ok ? t.unpacked.vertices[v].y : 0,
            ok ? t.unpacked.vertices[v].z : 0);
      }
    }
    for (auto& [k, r] : rows) {
      const auto& tex = lev.textures[k.second];
      const int kind = k.first == "shrub" ? enhanced_shrub_plant(tex, r.cutout)
                                          : enhanced_tie_wind_kind(tex);
      u64 holes = 0, sr = 0, sg = 0, sb = 0, n = 0;
      for (u32 px : tex.data) {
        if ((px >> 24) < 0x40) {
          holes++;
        } else {
          sr += px & 0xff, sg += (px >> 8) & 0xff, sb += (px >> 16) & 0xff, n++;
        }
      }
      n = std::max<u64>(n, 1);
      fprintf(out, "%s\t%s\t%s\t%s\t%d\t%d\t%.2f\t%d\t%d\t%d\t%llu\t%.0f\t%.0f\t%.0f\n", name.c_str(),
              k.first.c_str(), tex.debug_name.c_str(), tex.debug_tpage_name.c_str(), kind,
              r.cutout ? 1 : 0, (double)holes / std::max<size_t>(tex.data.size(), 1), (int)(sr / n),
              (int)(sg / n), (int)(sb / n), (unsigned long long)r.tris, r.x, r.y, r.z);
    }
  }
  fclose(out);
  return 0;
}
