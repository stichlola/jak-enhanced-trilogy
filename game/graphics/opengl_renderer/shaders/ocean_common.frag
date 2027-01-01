#version 410 core

layout (location = 0) out vec4 color;
layout (location = 1) out vec4 enh_normal_out;  // Enhanced: world normal (the sea is level)
layout (location = 2) out vec4 enh_albedo_out;  // Enhanced: texture color before the baked light, a: that light / 2 (0: none)

in vec4 fragment_color;
in vec3 tex_coord;
uniform float color_mult;
uniform float alpha_mult;

uniform vec4 fog_color;
uniform int bucket;

in float fog;

uniform sampler2D tex_T0;

// Enhanced (Jak 1): the ground alone, up to some meters over the sea (EnhancedSeabed.h). The near ocean's
// waves rise over a meter: they stood over the low beaches, flashing triangles of water on dry sand
uniform sampler2D enh_bed_depth;
uniform vec4 enh_bed_proj;  // a, b, fx, fy (fx 0: off)
uniform vec4 enh_bed_up;    // the world's up in view space, the camera's height (game units)

bool over_dry_ground() {
  if (enh_bed_proj.z == 0.0) {
    return false;
  }
  float d = texelFetch(enh_bed_depth, ivec2(gl_FragCoord.xy), 0).r;
  if (d <= 1e-7) {
    return false;
  }
  float z = enh_bed_proj.y / (d * 2.0 - 1.0 - enh_bed_proj.x);
  vec2 ndc = gl_FragCoord.xy / vec2(textureSize(enh_bed_depth, 0)) * 2.0 - 1.0;
  float ground = dot(enh_bed_up.xyz, vec3(ndc / enh_bed_proj.zw, 1.0)) * z + enh_bed_up.w;
  return ground > 0.22 * 4096.0;  // (past what enh_shallows' edge reaches)
}

void main() {
  if (over_dry_ground()) {
    discard;
  }
  enh_albedo_out = vec4(0.0);
  enh_normal_out = vec4(0.5, 1.0, 0.5, 1.0);
  vec4 T0 = texture(tex_T0, tex_coord.xy / tex_coord.z);
  if (bucket == 0) {
    color.rgb = fragment_color.rgb * T0.rgb;
    color.a = fragment_color.a;
    color.rgb = mix(color.rgb, fog_color.rgb, clamp(fog_color.a * fog, 0, 1));
  } else if (bucket == 1 || bucket == 2 || bucket == 4) {
    color = fragment_color * T0;
  } else if (bucket == 3) {
    color = fragment_color * T0;
    color.rgb = mix(color.rgb, fog_color.rgb, clamp(fog_color.a * fog, 0, 1));
  }

}
