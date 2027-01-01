#version 450
// param.z: 0 a rounded rectangle (signed distance, inner border), 1 an image, 2 text (coverage),
// 3 a flat face of the 3D box, 4 a textured one.
layout(set = 0, binding = 0) uniform sampler2D tex;
layout(location = 0) in vec2 vUv;
layout(location = 1) flat in vec4 vColor;
layout(location = 2) flat in vec4 vBorder;
layout(location = 3) flat in vec4 vRect;
layout(location = 4) flat in vec4 vParam;
layout(location = 0) out vec4 o;
void main() {
  vec4 t = texture(tex, vUv);  // (outside any branch: its derivatives stay defined)
  int mode = int(vParam.z + 0.5);
  if (mode == 0) {
    vec2 h = vRect.zw * 0.5, c = vRect.xy + h;
    float radius = vParam.x, border = vParam.y;
    vec2 q = abs(gl_FragCoord.xy - c) - h + vec2(radius);
    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;
    vec4 col = vColor;
    if (border > 0.0) col = mix(vBorder, vColor, clamp(0.5 - (d + border), 0.0, 1.0));
    o = vec4(col.rgb, col.a * clamp(0.5 - d, 0.0, 1.0));
  } else if (mode == 1) o = vec4(t.rgb, t.a * vColor.a);
  else if (mode == 2) o = vec4(vColor.rgb, vColor.a * t.r);
  else if (mode == 3) o = vec4(vColor.rgb * vParam.w, vColor.a);
  else o = vec4(t.rgb * vParam.w, t.a * vColor.a);
}
