#version 450
// The picture's filters (SW2PS2's, the same author, moved to Vulkan): a filter's file defines
//   vec3 shade(vec2 f, vec2 pw)
// f = position in the picture (0..1, after curvature), pw = the unwarped position in output pixels.
// Helpers read the (cropped) source: fetch() = exact texel, lin() = bilinear,
// both in source texel units (texel centres at +0.5).
#define vpos gl_FragCoord.xy
layout(set = 0, binding = 0) uniform sampler2D tex;     // the source: the game's frame or the TV signal made of it
layout(set = 0, binding = 1) uniform sampler2D rgbTex;  // the frame itself (also when tex is the signal)
layout(push_constant) uniform P {
  vec2 origin, size;     // output rectangle, screen px
  vec2 texSize;          // whole source texture, texels
  vec2 srcOff, src;      // cropped region in the texture, texels
  vec2 corner;           // radius px, edge softness px
  vec2 screen;           // the screen, px
  vec2 vignette;         // strength, start
  vec2 curve;            // barrel x, y
  vec2 nesOff, nesSrc;   // the cropped region in the frame, pixels
  float frameCount;
  float boost;           // brightness boost exponent (1 = off)
  float upscale;         // picture rows per scanline: the resolution scale, twice it for 240 lines
  float pixels;          // picture pixels per console pixel: the resolution scale
};
layout(location = 0) out vec4 fragColor;

vec3 fetch(ivec2 i) { i = clamp(i, ivec2(0), ivec2(src) - 1); return texelFetch(tex, ivec2(srcOff) + i, 0).rgb; }
vec3 fetchAt(vec2 p) { return fetch(ivec2(floor(p))); }
vec3 lin1(vec2 p) { p = clamp(p, vec2(0.5), src - 0.5); return texture(tex, (srcOff + p) / texSize).rgb; }
// Downscaling (a picture rendered above the screen's resolution, 3x and 4x): one bilinear read would skip
// source pixels and leave jagged edges, so the reads are spread across the screen pixel's whole footprint
// (k source pixels) and averaged, keeping all of the supersampling. At or below the screen's size: one read.
vec3 linH(vec2 p) {  // across the footprint horizontally
  float k = src.x / size.x;
  if (k <= 1.0) return lin1(p);
  int n = int(min(ceil(k), 4.0)); vec3 s = vec3(0.0);
  for (int i = 0; i < n; i++) s += lin1(p + vec2(((float(i) + 0.5) / float(n) - 0.5) * k, 0.0));
  return s / float(n);
}
vec3 lin(vec2 p) {
  float k = src.y / size.y;
  if (k <= 1.0) return linH(p);
  int n = int(min(ceil(k), 4.0)); vec3 s = vec3(0.0);
  for (int j = 0; j < n; j++) s += linH(p + vec2(0.0, ((float(j) + 0.5) / float(n) - 0.5) * k));
  return s / float(n);
}
float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
// Console lines: CRT shaders draw their scanlines on the lines the console sent (480), or on pairs of them (a 240-line look), not on the rows of a
// picture rendered at 2x or 4x, so every internal resolution gets the same scanlines and only the detail within
// each line changes. (Drawn on 892 rows on a 1080-row screen, scanlines beat against the pixels: coarse bands.)
float upY() { return max(upscale, 1.0); }
float consoleLines() { return src.y / upY(); }
// 1 where scanlines can be drawn, 0 where they are too fine: a scanline needs two screen rows (lit and
// dark). Finer ones beat against the pixels in bands, so there the CRT filters blend their lines into an even
// picture of the same average brightness, as fine lines look from a distance; mask and glow stay.
float scanlines(vec2 f) {
  // Measure console lines covered by an output pixel after curvature and resizing.
  float footprint = fwidth(f.y * consoleLines());
  return smoothstep(2.0, 3.25, 1.0 / max(footprint, 0.00001));
}
// The colour of console line `line` at source column i: all of its rows averaged (one row at 1x; at 3x and 4x
// every row, so the supersampled detail is kept, not one row of it).
vec3 fetchLine(int i, float line) {
  float u = upY(), x = float(clamp(i, 0, int(src.x) - 1)) + 0.5;
  int n = int(clamp(floor(u + 0.5), 1.0, 4.0)); vec3 s = vec3(0.0);
  for (int j = 0; j < n; j++) {
    float y = clamp((floor(line) + (float(j) + 0.5) / float(n)) * u, 0.5, src.y - 0.5);
    s += texture(tex, (srcOff + vec2(x, y)) / texSize).rgb;
  }
  return s / float(n);
}
// The picture one console line high, centred at `line` (in console lines; a line's middle is at +0.5): its rows
// averaged, each across the screen pixel's horizontal footprint. At 1x the same as lin() at the line's middle.
vec3 linLine(float x, float line) {
  float u = upY(); int n = int(clamp(floor(u + 0.5), 1.0, 4.0)); vec3 s = vec3(0.0);
  for (int j = 0; j < n; j++) s += linH(vec2(x, (line + (float(j) + 0.5) / float(n) - 0.5) * u));
  return s / float(n);
}
// Frame-pixel helpers (the picture's own grid, independent of the NTSC signal):
// fetchNes = exact frame colour (for edge tests); srcAt = the current source's
// colour at an Frame-pixel position (the signal is 3 columns per pixel).
vec3 fetchNes(ivec2 i) { i = clamp(i, ivec2(0), ivec2(nesSrc) - 1); return texelFetch(rgbTex, ivec2(nesOff) + i, 0).rgb; }
vec3 srcAt(vec2 np) {
  if (src.x == nesSrc.x) return fetch(ivec2(floor(np)));
  return lin(vec2(np.x * src.x / nesSrc.x, floor(np.y) + 0.5));
}

vec3 shade(vec2 f, vec2 pw);

void main() {
  vec2 q = (vpos - origin) / size * 2.0 - 1.0;
  if (curve.x > 0.0) q *= 1.0 + q.yx * q.yx * curve;
  vec2 f = q * 0.5 + 0.5, pw = f * size;
  vec3 c = shade(clamp(f, 0.0, 1.0), vpos - origin);
  // Brightness boost (AutoHDR-style lift in SDR): 1-(1-c)^k raises mid-tones
  // and highlights, keeps black at 0 and white at 1 (no clipping).
  if (boost > 1.0) c = 1.0 - pow(max(1.0 - c, 0.0), vec3(boost));
  if (vignette.x > 0.0) {
    float r = length(q) / 1.41421, t = clamp((r - vignette.y) / (1.0 - vignette.y), 0.0, 1.0);
    c *= 1.0 - vignette.x * t * t * (3.0 - 2.0 * t);
  }
  if (corner.x > 0.0 || curve.x > 0.0) {
    // One soft edge all the way round. Corners are squircles (superellipse,
    // n = 4): unlike a circular arc, the curve eases in from the straight edge
    // with no sudden change of curvature, as on a CRT tube. The squircle is
    // drawn larger than the arc radius so it looks about as round.
    // The fade to black is all inside the edge, along the sides, top and bottom
    // as at the corners, and the edge is the part of the picture on the screen:
    // a picture that reaches or passes the screen's edge fades into its own area.
    float R = corner.x * 1.6;
    vec2 lo = max(vec2(0.0), -origin), hi = max(lo + 1.0, min(size, screen - origin));
    vec2 h = (hi - lo) * 0.5, d = abs(pw - lo - h) - h + vec2(R);
    vec2 q4 = max(d, 0.0) / max(R, 1.0);
    float n4 = R * sqrt(sqrt(q4.x * q4.x * q4.x * q4.x + q4.y * q4.y * q4.y * q4.y));
    float e = n4 + min(max(d.x, d.y), 0.0) - R;
    float soft = corner.x > 0.0 ? clamp(corner.y, 1.0, corner.x * 0.6) : 1.0;
    c *= smoothstep(0.0, 1.0, clamp(-e / soft, 0.0, 1.0));
  }
  fragColor = vec4(clamp(c, 0.0, 1.0), 1.0);
}
