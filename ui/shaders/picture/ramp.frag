#version 450
// The game's frame through the console's gamma ramp (768 bytes: a channel's 256 after another's), pixel for pixel; or
// scaled down first (inv: 1 / the output's size), when it has more pixels than the window shows.
layout(set = 0, binding = 0) uniform sampler2D frame;
layout(set = 0, binding = 3, std140) uniform G { uvec4 w[48]; } g;
layout(push_constant) uniform P { vec2 inv; } p;
layout(location = 0) out vec4 o;
uint lut(uint i) { return (g.w[i >> 4][(i >> 2) & 3u] >> ((i & 3u) * 8u)) & 0xFFu; }
void main() {
  vec3 c;
  if (p.inv.x > 0.0) {  // the mean of four points, each of up to four pixels
    vec2 at = gl_FragCoord.xy * p.inv;
    vec4 q = vec4(-0.25, -0.25, 0.25, 0.25) * p.inv.xyxy;
    c = (textureLod(frame, at + q.xy, 0.0).rgb + textureLod(frame, at + q.zy, 0.0).rgb + textureLod(frame, at + q.xw, 0.0).rgb + textureLod(frame, at + q.zw, 0.0).rgb) * 0.25;
  } else c = texelFetch(frame, ivec2(gl_FragCoord.xy), 0).rgb;
  uvec3 v = uvec3(clamp(c, 0.0, 1.0) * 255.0 + 0.5);
  o = vec4(float(lut(v.r)), float(lut(256u + v.g)), float(lut(512u + v.b)), 255.0) / 255.0;
}
