#version 410 core

layout (location = 0) out vec4 color;
layout (location = 1) out vec4 enh_normal_out;  // Enhanced: world normal, a = 0 for none
layout (location = 2) out vec4 enh_albedo_out;  // Enhanced: texture color before the baked light, a: that light / 2 (0: none)

in vec4 fragment_color;
in vec3 tex_coord;
in float fogginess;
uniform sampler2D tex_T0;

uniform float alpha_min;
uniform float alpha_max;
uniform vec4 fog_color;

uniform int gfx_hack_no_tex;
uniform vec2 enh_tie_band = vec2(0.0);  // Enhanced: tie_wind.vert's
in vec3 enh_tie_pos;

void main() {
  enh_albedo_out = vec4(0.0);
  enh_normal_out = vec4(0.0);
  if (enh_tie_band.y > 0.0) {
    // where the detailed model fades out: the pixels it leaves (tfrag3.frag's dither, shrub.frag's)
    ivec2 px = ivec2(gl_FragCoord.xy) & 3;
    int m[16] = int[16](0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5);
    if (smoothstep(enh_tie_band.x, enh_tie_band.y, length(enh_tie_pos)) <=
        fract((float(m[px.y * 4 + px.x]) + 0.5) / 16.0)) {
      discard;
    }
  }
  if (gfx_hack_no_tex == 0) {
    //vec4 T0 = texture(tex_T0, tex_coord);
    vec4 T0 = texture(tex_T0, tex_coord.xy);
    color = fragment_color * T0;
  } else {
    color = fragment_color/2;
  }

  if (color.a < alpha_min || color.a > alpha_max) {
    discard;
  }

  color.rgb = mix(color.rgb, fog_color.rgb, clamp(fogginess * fog_color.a, 0, 1));
}