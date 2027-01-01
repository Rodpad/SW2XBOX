// SMAA's three passes on the game's frame, after SMAA.hlsl. ui/make_shaders.sh puts in front: SMAA_PASS (1 edge
// detection, 2 blending weights, 3 neighbourhood blending) and SMAA_STAGE_VS or nothing (fragment).
#ifdef SMAA_STAGE_VS
layout(location = 0) out vec2 vTex;
layout(location = 1) out vec2 vPix;
layout(location = 2) out vec4 vOff[3];
void main() {
  vec2 c = vec2(gl_VertexIndex == 1 ? 3.0 : -1.0, gl_VertexIndex == 2 ? 3.0 : -1.0);
  vTex = c * 0.5 + 0.5; vPix = vec2(0.0);
  gl_Position = vec4(c, 0.0, 1.0);
  vec4 o[3]; o[0] = o[1] = o[2] = vec4(0.0);
#if SMAA_PASS == 1
  SMAAEdgeDetectionVS(vTex, o);
#elif SMAA_PASS == 2
  SMAABlendingWeightCalculationVS(vTex, vPix, o);
#else
  SMAANeighborhoodBlendingVS(vTex, o[0]);
#endif
  vOff[0] = o[0]; vOff[1] = o[1]; vOff[2] = o[2];
}
#else
layout(location = 0) in vec2 vTex;
layout(location = 1) in vec2 vPix;
layout(location = 2) in vec4 vOff[3];
layout(set = 0, binding = 0) uniform sampler2D tex0;
layout(set = 0, binding = 1) uniform sampler2D tex1;
layout(set = 0, binding = 2) uniform sampler2D tex2;
layout(location = 0) out vec4 fragColor;
void main() {
#if SMAA_PASS == 1
  fragColor = vec4(SMAALumaEdgeDetectionPS(vTex, vOff, tex0), 0.0, 0.0);  // tex0: the frame
#elif SMAA_PASS == 2
  fragColor = SMAABlendingWeightCalculationPS(vTex, vPix, vOff, tex0, tex1, tex2, vec4(0.0));  // edges, area, search
#else
  fragColor = SMAANeighborhoodBlendingPS(vTex, vOff[0], tex0, tex1);  // the frame, blending weights
#endif
}
#endif
