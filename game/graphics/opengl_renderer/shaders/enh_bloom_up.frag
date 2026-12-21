#version 410 core

// Jak Enhanced Trilogy: bloom upsample, 3x3 tent filter, added onto the bigger level by blending.
// The alpha carries the luma of the wide levels only, down to the biggest one: how much light there
// is around a point, with none of the picture's own detail (the color's first level is as sharp as
// the scene).

uniform sampler2D tex_T0;
uniform vec2 texel;  // source texel size
uniform float radius;
uniform float wide_gain;  // > 0: this step's luma, this much of it, starts the alpha; 0: passes it on

in vec2 tex_coord;
out vec4 color;

void main() {
  vec2 d = texel * radius;
  vec2 uv = tex_coord;
  vec4 sum = texture(tex_T0, uv) * 4.0;
  sum += (texture(tex_T0, uv + vec2(-d.x, 0)) + texture(tex_T0, uv + vec2(d.x, 0)) +
          texture(tex_T0, uv + vec2(0, -d.y)) + texture(tex_T0, uv + vec2(0, d.y))) * 2.0;
  sum += texture(tex_T0, uv + vec2(-d.x, -d.y)) + texture(tex_T0, uv + vec2(d.x, -d.y)) +
         texture(tex_T0, uv + vec2(-d.x, d.y)) + texture(tex_T0, uv + vec2(d.x, d.y));
  color = sum / 16.0;
  if (wide_gain > 0.0) {
    color.a = dot(color.rgb, vec3(0.2126, 0.7152, 0.0722)) * wide_gain;
  }
}
