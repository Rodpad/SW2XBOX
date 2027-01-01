#version 450
// Framegen, pass 6: the picture at time t (0 the previous one, 1 this one; above 1: moved on along its motion), each
// pixel along its cell's motion (pick.frag); where nothing matches, the nearer picture as it is.
layout(set = 0, binding = 0) uniform sampler2D cur;
layout(set = 0, binding = 1) uniform sampler2D prev;
layout(set = 0, binding = 2) uniform sampler2D picked;
layout(push_constant) uniform P { ivec2 size, msize; int k; float t; };
layout(location = 0) out vec4 o;
vec3 C(ivec2 p) { return texelFetch(cur, clamp(p, ivec2(0), size - 1), 0).rgb; }
vec3 V0(ivec2 p) { return texelFetch(prev, clamp(p, ivec2(0), size - 1), 0).rgb; }
void main() {
  ivec2 x = ivec2(gl_FragCoord.xy);
  vec3 m = texelFetch(picked, x / (2 * k), 0).rgb;
  ivec2 v = (ivec2(m.rg * 255.0 + 0.5) - 32) * k, h = ivec2(round(vec2(v) * t)), g = v - h;
  o = vec4(m.b > 0.5 ? (t < 1.0 ? mix(V0(x - h), C(x + g), t) : C(x + g)) : (t < 0.5 ? V0(x) : C(x)), 1.0);
}
