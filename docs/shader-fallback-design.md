# First-time shader stutter: options and a fallback-shader design

## Why a new effect stutters
hakuX's HLE renderer builds one Vulkan pipeline per combination of the state in
`PipeKey` (`hw/xbox/hle/vk/draw.c`). The first draw that needs a new combination
compiles it on the render thread ("inplace"): DOA3's glass-shatter transition compiled
about 20 in one second.

A `PipeKey` holds:
| Part | What it is | Specialised into the shader |
|---|---|---|
| `HlePshKey` | the register combiners: 8 stages of RGB/alpha inputs and outputs, the final combiner, texture modes, dot mapping, compare, alpha test, fog, shadow/volume/kill bits | yes: each combiner setting becomes GLSL code |
| `HleFfPsKey` | fixed-function texture stages (no combiner program) | yes |
| `vsh` + `HleVshKey` | the title's vertex program (NV2A microcode, by hash) and its input layout | yes: translated to GLSL |
| `HleFfVsKey` | fixed-function transform and lighting: FVF, texgen, lights, blending, fog | yes |
| blend, write mask, colour/depth formats, topology class | Vulkan fixed state | pipeline state, not shader |
| `ViKey` / `DsKey` | vertex layout / older dynamic state (Switch 2 has both dynamic, so empty) | pipeline state |

## Options, cheapest first
1. **Background builds (exists, off on Switch 2).** `HAKUX_HLE_ASYNCPIPE=1`: two worker
   threads build new pipelines while draws needing them are skipped (only on targets drawn
   every frame, so one-off renders such as lighting bakes still wait). The cost is a missing
   object for a frame or two instead of a hitch. No code to write: it is off only because the
   Switch front end never turns it on. Next: test it on DOA3's demo with the disk caches
   bypassed (`HAKUX_HLE_NOCACHE=1`, the player's records untouched), then expose it as a setting.
2. **Warm-up runs.** An agent request boots a game, lets its attract/demo loop run with
   scripted presses for N minutes and saves the pipeline record (already saved at exit;
   add a periodic save). Every pipeline the demo shows is then prebuilt at the next boot.
   About half a day of work.
3. **Fallback ("uber") shaders.** Described below. With these, a draw never waits and never
   disappears: it renders through a generic shader while the specialised one builds.

## Fallback-shader design
- **Pixel side (the bulk of the variety).** One fragment shader that reads the combiner
  state from a uniform/push block instead of having it compiled in: per stage, the 4 RGB
  and 4 alpha input selectors (register, mapping, channel), the output selectors, scale/bias,
  mux/dot flags; plus the final combiner, the texture modes (2D/3D/cube/projected/dot
  product/bump-env), alpha test, fog. It loops over `count` stages. All the shader's texture
  inputs are bound as they are now (bindless). The fixed-function stages (`HleFfPsKey`) map
  onto the same combiner interpreter, as D3D itself does on the Xbox.
- **Vertex side.** Two choices:
  a) an interpreter of NV2A vertex microcode: the 136-slot program in a storage buffer and
     a loop decoding each instruction (MAC/ILU ops, swizzles, masks, a0.x indexing); or
  b) keep vertex programs specialised (they are few per game: Halo and DOA3 have a handful)
     and use the fallback only for the pixel side. Fixed-function transform and lighting
     gets a generic version (up to 8 lights, texgen, blending as uniforms).
  Option b) covers most first-time hitches at a fraction of the cost.
- **What stays pipeline state.** Blend, write mask, colour/depth formats and topology still
  need pipelines, but their combinations are few. One fallback pipeline per combination
  seen, prebuilt from the record and cheap to compile because the shader is fixed.
- **Switching.** draw.c's async path already knows "this pipeline is pending": a pending
  pipeline draws with the fallback instead of being skipped.
- **Cost.** The generic pixel shader is several times slower per pixel than a specialised
  one, but it runs only for the frames until the specialised one is ready.

## Effort, honestly
| Piece | Estimate |
|---|---|
| Async builds on, tested, as a setting | 1 hour plus a test run |
| Warm-up agent request with periodic record saves | half a day |
| Fallback pixel shader (combiner interpreter, texture modes, fog, alpha test) | 3–4 days |
| Generic fixed-function vertex shader | 2 days |
| Vertex microcode interpreter (option a) | 3–4 days more; skip at first |
| Wiring into draw.c, per-blend-state fallback pipelines, testing across games | 2–3 days |
| **Total for the fallback (option b)** | **about 1.5–2 weeks** |

The main risk is matching every combiner corner case exactly; any mismatch shows only for
the frames before the specialised shader arrives.
