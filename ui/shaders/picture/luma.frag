#version 450
// Framegen, pass 1 (twice): the picture's brightness, small. From the picture, one value for each 2k x 2k pixels
// (k: its pixels for each of the console's); t = 1: from that one, halved again.
layout(set = 0, binding = 0) uniform sampler2D src;
layout(push_constant) uniform P { ivec2 size, msize; int k; float t; };
layout(location = 0) out vec4 o;
float L(vec2 p) { vec3 c = texture(src, p / vec2(size)).rgb; return t > 0.5 ? c.r : dot(c, vec3(0.299, 0.587, 0.114)); }
void main() {
  float h = 0.5 * float(k); vec2 p = gl_FragCoord.xy * 2.0 * float(k);
  o = vec4(0.25 * (L(p + vec2(-h, -h)) + L(p + vec2(h, -h)) + L(p + vec2(-h, h)) + L(p + vec2(h, h))), 0.0, 0.0, 1.0);
}
