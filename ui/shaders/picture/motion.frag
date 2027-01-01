#version 450
// Framegen, pass 4: the motion of each 8x8 block to a pixel, on the pictures themselves: the steps next to what
// medium.frag found. k: pixels per step at a higher resolution, so it reaches as far on screen.
layout(set = 0, binding = 0) uniform sampler2D cur;
layout(set = 0, binding = 1) uniform sampler2D prev;
layout(set = 0, binding = 2) uniform sampler2D mv;
layout(push_constant) uniform P { ivec2 size, msize; int k; float t; };
layout(location = 0) out vec4 o;
ivec2 b;
vec3 now[16];
float best = 1e9;
ivec2 bv = ivec2(0);
ivec2 at(int i) { int y = i >> 2; return min(b + ivec2((i & 3) * 2 + (y & 1), y * 2) * k, size - 1); }  // 16 of the 64 pixels, staggered
// Past the best so far it stops: that one can't win.
void attempt(ivec2 d) {
  float sad = 0.02 * float(abs(d.x) + abs(d.y));
  for (int i = 0; i < 16 && sad < best; i++) {
    vec3 u = abs(now[i] - texelFetch(prev, clamp(at(i) - d * k, ivec2(0), size - 1), 0).rgb);
    sad += u.r + u.g + u.b;
  }
  if (sad < best) { best = sad; bv = d; }
}
void main() {
  b = ivec2(gl_FragCoord.xy) * 8 * k;
  ivec2 f = ivec2(texelFetch(mv, ivec2(gl_FragCoord.xy), 0).rg * 255.0 + 0.5) - 32;
  for (int i = 0; i < 16; i++) now[i] = texelFetch(cur, at(i), 0).rgb;
  attempt(f);
  if (f != ivec2(0)) attempt(ivec2(0));
  for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) if (dx != 0 || dy != 0) attempt(f + ivec2(dx, dy));
  o = vec4(vec2(bv + 32) / 255.0, 0.0, 1.0);
}
