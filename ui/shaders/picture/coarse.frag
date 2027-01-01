#version 450
// Framegen, pass 2: the motion of each 16x16 block (in the console's pixels) from the previous picture to this one,
// to 4 pixels: every such step up to 24 each way, on the quarter-size brightness. Four values a fetch; short moves
// preferred, so flat areas stay still.
layout(set = 0, binding = 0) uniform sampler2D cur;
layout(set = 0, binding = 1) uniform sampler2D prev;
layout(push_constant) uniform P { ivec2 size, msize; int k; float t; };
layout(location = 0) out vec4 o;
vec4 now[4];
float best = 1e9;
vec2 at(ivec2 b, int i) { return vec2(b + ivec2(i & 1, i >> 1) * 2 + 1); }  // (the corner four values meet at)
// Past the best so far it stops: that one can't win.
float cost(ivec2 b, ivec2 d) {
  float sad = 0.012 * float(abs(d.x) + abs(d.y));
  for (int i = 0; i < 4 && sad < best; i++) sad += dot(abs(now[i] - textureGather(prev, (at(b, i) - vec2(d)) / vec2(size))), vec4(1.0));
  return sad;
}
void main() {
  ivec2 b = ivec2(gl_FragCoord.xy) * 4, bv = ivec2(0);
  for (int i = 0; i < 4; i++) now[i] = textureGather(cur, at(b, i) / vec2(size));
  best = cost(b, bv);
  for (int dy = -6; dy <= 6; dy++) for (int dx = -6; dx <= 6; dx++) {
    float c = cost(b, ivec2(dx, dy)); if (c < best) { best = c; bv = ivec2(dx, dy); }
  }
  o = vec4(vec2(bv * 4 + 32) / 255.0, 0.0, 1.0);
}
