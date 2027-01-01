#version 450
// Framegen, pass 5: for each cell of 2x2 pixels (at 1x; k times as large above it) of the picture at time t, the
// motion that fits it: its block's, a neighbour's, the block its own motion leads to, or none, whichever has its
// two ends matching best around it. One choice a cell: made for every pixel it cost most of the GPU's time.
// Out: the motion in steps + 32, and whether anything matches.
layout(set = 0, binding = 0) uniform sampler2D cur;
layout(set = 0, binding = 1) uniform sampler2D prev;
layout(set = 0, binding = 2) uniform sampler2D mv;
layout(push_constant) uniform P { ivec2 size, msize; int k; float t; };
layout(location = 0) out vec4 o;
float d3(vec3 a, vec3 b) { vec3 u = abs(a - b); return u.r + u.g + u.b; }
vec3 C(ivec2 p) { return texelFetch(cur, clamp(p, ivec2(0), size - 1), 0).rgb; }
vec3 V0(ivec2 p) { return texelFetch(prev, clamp(p, ivec2(0), size - 1), 0).rgb; }
ivec2 V(ivec2 nb) { return ivec2(texelFetch(mv, clamp(nb, ivec2(0), msize - 1), 0).rg * 255.0 + 0.5) - 32; }
const ivec2 AROUND[5] = ivec2[](ivec2(0, 0), ivec2(-1, -1), ivec2(1, 1), ivec2(1, -1), ivec2(-1, 1));
void main() {
  ivec2 x = min(ivec2(gl_FragCoord.xy) * 2 * k + k, size - 1); int bs = 8 * k; ivec2 bk = x / bs;
  ivec2 v0 = V(bk);
  ivec2 fb = max(x + v0 * k - ivec2(round(vec2(v0 * k) * t)), ivec2(0)) / bs;
  ivec2 tried[7];
  float best = 1e9; ivec2 bv = ivec2(0);
  for (int c = 0; c < 7; c++) {
    ivec2 s = c == 0 ? v0 : c == 5 ? ivec2(0) : c == 6 ? V(fb) : V(bk + (c == 1 ? ivec2(-1, 0) : c == 2 ? ivec2(1, 0) : c == 3 ? ivec2(0, -1) : ivec2(0, 1)));
    tried[c] = s;
    bool again = false;
    for (int i = 0; i < c; i++) again = again || tried[i] == s;
    if (again) continue;
    ivec2 v = s * k, h = ivec2(round(vec2(v) * t)), g = v - h;  // the previous picture at x - h, this one at x + g
    float e = 0.01 * float(abs(s.x) + abs(s.y));
    for (int i = 0; i < 5 && e < best; i++) { ivec2 q = AROUND[i] * k; e += d3(V0(x - h + q), C(x + g + q)); }
    if (e < best) { best = e; bv = s; }
  }
  o = vec4(vec2(bv + 32) / 255.0, best <= 0.85 ? 1.0 : 0.0, 1.0);
}
