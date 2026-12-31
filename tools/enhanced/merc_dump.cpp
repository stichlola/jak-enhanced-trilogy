// The moving models (merc) of a level, from its .fr3: merc_dump <file.fr3> [<out dir> <name part>...]
// Lists each model's size, bones and textures (triangles); those whose name has one of the parts are
// written as <name>.obj (meters, as they were bound), their textures as <texture>.<w>x<h>.rgba.
#include <algorithm>
#include <cstdio>
#include <set>
#include <string>

#include "common/custom_data/Tfrag3Data.h"
#include "common/util/FileUtil.h"
#include "common/util/Serializer.h"
#include "common/util/compress.h"

int main(int argc, char** argv) {
  if (argc < 2) {
    printf("merc_dump <file.fr3> [<out dir> <name part>...]\n");
    return 1;
  }
  auto data = file_util::read_binary_file(fs::path(argv[1]));
  auto raw = compression::decompress_zstd(data.data(), data.size());
  tfrag3::Level lev;
  Serializer ser(raw.data(), raw.size());
  lev.serialize(ser);
  const auto& md = lev.merc_data;
  auto tex_name = [&](int id) {
    return id >= 0 && id < (int)lev.textures.size() ? lev.textures[id].debug_name : "slot" + std::to_string(id);
  };
  for (const auto& m : md.models) {
    FILE* obj = nullptr;
    for (int a = 3; a < argc && !obj; a++) {
      if (m.name.find(argv[a]) != std::string::npos) {
        obj = fopen((std::string(argv[2]) + "/" + m.name + ".obj").c_str(), "w");
      }
    }
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    std::set<int> bones;
    size_t made = 0;
    printf("%s:", m.name.c_str());
    for (const auto& e : m.effects) {
      if (e.has_envmap) {
        printf(" [envmap %s]", tex_name(e.envmap_texture).c_str());
      }
      for (const auto& d : e.all_draws) {
        const int id = d.tree_tex_id;
        printf(" %s(%u)", tex_name(id).c_str(), d.num_triangles);
        if (obj) {
          fprintf(obj, "usemtl %s\n", tex_name(id).c_str());
          if (id >= 0 && id < (int)lev.textures.size()) {
            const auto& t = lev.textures[id];
            const std::string size = std::to_string(t.w) + "x" + std::to_string(t.h);
            if (FILE* f = fopen((std::string(argv[2]) + "/" + t.debug_name + "." + size + ".rgba").c_str(), "wb")) {
              fwrite(t.data.data(), 4, t.data.size(), f);
              fclose(f);
            }
          }
        }
        for (u32 i = 0; i + 2 < d.index_count; i += d.no_strip ? 3 : 1) {
          const u32* ix = &md.indices[d.first_index + i];
          if (ix[0] == UINT32_MAX || ix[1] == UINT32_MAX || ix[2] == UINT32_MAX || ix[0] == ix[1] ||
              ix[1] == ix[2] || ix[0] == ix[2]) {
            continue;
          }
          for (int c = 0; c < 3; c++) {
            const auto& v = md.vertices[ix[c]];
            for (int k = 0; k < 3; k++) {
              lo[k] = std::min(lo[k], v.pos[k] / 4096.f);
              hi[k] = std::max(hi[k], v.pos[k] / 4096.f);
              if (v.weights[k] > 0) {
                bones.insert(v.mats[k]);
              }
            }
            if (obj) {
              fprintf(obj, "v %f %f %f\nvt %f %f\n# bone %d color %d %d %d normal %f %f %f\n", v.pos[0] / 4096.f,
                      v.pos[1] / 4096.f, v.pos[2] / 4096.f, v.st[0], 1 - v.st[1], v.mats[0], v.rgba[0],
                      v.rgba[1], v.rgba[2], v.normal[0], v.normal[1], v.normal[2]);
            }
          }
          made += 3;
          if (obj) {
            fprintf(obj, "f %zu/%zu %zu/%zu %zu/%zu\n", made - 2, made - 2, made - 1, made - 1, made, made);
          }
        }
      }
    }
    printf(" | %zu tris, bones", made / 3);
    for (int b : bones) {
      printf(" %d", b);
    }
    printf(", %.2f %.2f %.2f .. %.2f %.2f %.2f\n", lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]);
    if (obj) {
      fclose(obj);
    }
  }
  return 0;
}
