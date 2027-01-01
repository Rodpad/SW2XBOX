#version 450
// Every shape of the interface: a quad already in clip space (the 3D box's with a real w).
layout(location = 0) in vec4 pos;
layout(location = 1) in vec2 uv;
layout(location = 2) in vec4 color;
layout(location = 3) in vec4 border;
layout(location = 4) in vec4 rect;    // x, y, w, h in the target's pixels
layout(location = 5) in vec4 param;   // corner radius, border width, mode, shade
layout(location = 0) out vec2 vUv;
layout(location = 1) flat out vec4 vColor;
layout(location = 2) flat out vec4 vBorder;
layout(location = 3) flat out vec4 vRect;
layout(location = 4) flat out vec4 vParam;
void main() { vUv = uv; vColor = color; vBorder = border; vRect = rect; vParam = param; gl_Position = pos; }
