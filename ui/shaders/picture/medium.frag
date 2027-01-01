#version 450
// Framegen, pass 3: the motion of each 8x8 block to 2 pixels, on the half-size brightness: the best of staying still
// and what the 16x16 blocks around it found, then the steps next to that.
layout(set = 0, binding = 0) uniform sampler2D cur;
layout(set = 0, binding = 1) uniform sampler2D prev;
layout(set = 0, binding = 2) uniform sampler2D mv;
layout(push_constant) uniform P { ivec2 size, msize; int k; float t; };
layout(location = 0) out vec4 o;
vec4 now[4];
float best = 1e9;
ivec2 bv = ivec2(0);
vec2 at(ivec2 b, int i) { return vec2(b + ivec2(i & 1, i >> 1) * 2 + 1); }
void attempt(ivec2 b, ivec2 d) {
  float sad = 0.006 * float(abs(d.x) + abs(d.y));
  for (int i = 0; i < 4 && sad < best; i++) sad += dot(abs(now[i] - textureGather(prev, (at(b, i) - vec2(d)) / vec2(size))), vec4(1.0));
  if (sad < best) { best = sad; bv = d; }
}
ivec2 V(ivec2 nb) { return (ivec2(texelFetch(mv, clamp(nb, ivec2(0), msize - 1), 0).rg * 255.0 + 0.5) - 32) / 2; }
void main() {
  ivec2 at8 = ivec2(gl_FragCoord.xy), b = at8 * 4, c = at8 / 2, side = (at8 & 1) * 2 - 1;
  for (int i = 0; i < 4; i++) now[i] = textureGather(cur, at(b, i) / vec2(size));
  attempt(b, ivec2(0));
  attempt(b, V(c));
  attempt(b, V(c + ivec2(side.x, 0)));
  attempt(b, V(c + ivec2(0, side.y)));
  attempt(b, V(c + side));
  ivec2 f = bv;
  for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) if (dx != 0 || dy != 0) attempt(b, f + ivec2(dx, dy));
  o = vec4(vec2(bv * 2 + 32) / 255.0, 0.0, 1.0);
}
