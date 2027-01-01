#version 450
// A 9-tap Gaussian along dir (0: a plain copy), times gain: SW2UI's blurred backdrop.
layout(set = 0, binding = 0) uniform sampler2D tex;
layout(push_constant) uniform P { vec2 dir; float gain; float alpha; } p;
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 o;
void main() {
  vec3 c = texture(tex, vUv).rgb * 0.227027;
  c += (texture(tex, vUv + p.dir * 1.384615).rgb + texture(tex, vUv - p.dir * 1.384615).rgb) * 0.316216;
  c += (texture(tex, vUv + p.dir * 3.230769).rgb + texture(tex, vUv - p.dir * 3.230769).rgb) * 0.070270;
  o = vec4(c * p.gain, p.alpha);
}
