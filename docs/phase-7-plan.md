# Phase 7: ray tracing

**Status:** ✅ implemented. What was built differs from the plan below in places; see
[Deviations](#deviations-from-the-plan) and [Verification](#verification-rtx-4060-laptop). How ray tracing works,
in theory and in this code, is explained in [ray-tracing.md](ray-tracing.md).

**Goal:** ray-traced shadows, ambient occlusion and reflections, each switchable against its Phase 6 raster
fallback, plus a progressive path tracer that every real-time effect is judged against.

**Done when (from the roadmap):**

- RT shadows, AO and reflections each toggle against their raster fallbacks.
- The path tracer converges on Sponza.
- The real-time RT effects fit within 6 ms at 1080p on an RTX 4060, with temporally stable denoising.

## Frame after Phase 7

```text
Sky Light *, Shadows                 cascades and atlas stay: fallback, and local lights beyond the RT budget
Build TLAS                           every frame, from GpuScene's draws (BLAS builds happen at load)
[Reflection probe capture]           unchanged (raster)
Depth Prepass, GBuffer, Hi-Z
RT Shadows                           sun: 1 cone-sampled ray per pixel        when RT shadows are on
RT Shadow Denoise                    temporal + 2 a-trous iterations
RTAO                                 1 cosine ray per pixel, AO radius        when RT AO is on (replaces GTAO)
RTAO Denoise                         same denoiser, scalar signal
GTAO ...                             culled when RTAO is on
RT Reflections Trace                 half resolution, GGX VNDF rays, hit shading    when RT reflections are on
SSR Resolve, SSR Temporal            shared with SSR (same trace output layout)
Light Clustering, Deferred Lighting  reads the RT shadow mask instead of cascades for the sun
Sky, Transparent, SSR Color Copy, TAA, post ...

Path Tracing mode (replaces everything from the prepass to TAA):
Build TLAS, Path Trace (accumulate), Exposure, Bloom, Tonemap
```

## Steps

Each step ends in something that can be checked on screen. Steps 1-3 are the foundation; 4, 5, 6 and 7 can then
land in any order, but the path tracer (7) is worth doing early because it is the reference for the others.

### 0. Carry-overs and motion tooling

Phase 6 left temporal stability unverified because it needs real camera motion. Phase 7's done-when depends on the
same check, so the tool comes first:

- **`--camera-path file.json`**: plays a list of keyframes (position, yaw, pitch, time) with smooth interpolation,
  at a fixed simulated frame rate so runs are repeatable.
- **`--capture-frames N`**: with a camera path, saves every Nth frame as a PNG sequence, and logs per-pass GPU times
  averaged over the run.
- **Look at first:** the speckle very rough SSR leaves on Sponza's floor, and GTAO under motion. Fix what the
  sequences show before RT denoisers copy the same temporal filters.

### 1. DXR plumbing

- **Device:** query `ID3D12Device5` and use `ID3D12GraphicsCommandList4` in `CommandContext`.
- **Feature check:** `D3D12_RAYTRACING_TIER_1_1` (inline ray queries). Ray tracing is optional: without it,
  `GraphicsDevice::SupportsRayTracing()` is false, the RT settings are greyed out with a tooltip, and every effect
  uses its raster fallback. Never a startup failure.
- **Shaders:** inline `RayQuery` in compute (`cs_6_6`); no ray-generation shaders, shader tables or state objects.
- **Render graph:** acceleration structures live in their own buffers in
  `RAYTRACING_ACCELERATION_STRUCTURE` state, which never changes. The graph gets one new access,
  `ReadAccelerationStructure(handle)`, that orders passes after the build and inserts a UAV barrier, and no
  transitions.
- **Debugging:** debug names on every AS buffer; PIX can show the TLAS. Check `--gpu-validation` early, since
  validation of ray queries is slow.

### 2. Acceleration structures (`raytracing/AccelerationStructures`)

- **BLAS per `Mesh`**, one geometry per submesh, built on the direct queue once the mesh's upload has completed
  (the same gate the `AssetManager` uses for drawing). Flags: `PREFER_FAST_TRACE | ALLOW_COMPACTION`.
- **Compaction:** read back the compacted size a frame after the build, copy into a right-sized buffer, release the
  original through the deferred release queue. Log the memory before and after.
- **Geometry flags:** opaque materials get `OPAQUE` (no candidate callbacks); masked materials do not, so the ray
  query loop alpha-tests their candidates. Transparent (blended) submeshes are left out of the BLAS for now.
- **TLAS per frame** from `GpuScene`'s draws: one instance per model instance with its world matrix.
  `InstanceID` is the instance's first `DrawData` index, so a hit's draw is
  `DrawData[InstanceID() + GeometryIndex()]`, which already holds world and normal matrices and the material index.
  Inactive entities are left out; a per-instance mask bit marks shadow casters.
- **Geometry table:** a new per-draw buffer next to `DrawData` with the mesh's position, attribute and index buffer
  descriptor indices and the submesh's index offset, so hit shading can pull vertices bindlessly.
- **Build TLAS** is a graph pass with the instance upload, a pooled scratch buffer and the build; it is culled when
  no RT effect is on.

**Check:** a debug view that traces one primary ray per pixel and shows instance ID colors, then barycentrics;
it must match the raster view exactly (same camera, unjittered).

### 3. Hit shading library (`shaders/RayTracing/`)

- **`RayQuery.hlsli`:** `TraceVisibility(origin, direction, tMax)` (accept-first-hit, skips closest-hit search) and
  `TraceClosest(...)`, both with an alpha-test loop over non-opaque candidates that fetches the hit's UV and base
  color alpha.
- **`HitSurface.hlsli`:** fetches the triangle, interpolates attributes with barycentrics, transforms to world
  space, and builds the same `Surface` struct the deferred path uses, so `EvaluateBRDF` and `SurfaceLighting` work
  unchanged.
- **Texture LOD:** rays have no derivatives. Use ray cones (Akenine-Moller 2021): the cone's width at the hit and the
  triangle's texel density choose the mip, with `SampleLevel`. Mip 0 everywhere would alias and thrash the cache.
- **Lighting at hits** (`HitLighting.hlsli`):
  - sun: a visibility ray (no shadow-map lookup, since cascades only cover the camera's view)
  - local lights: the lights whose range contains the hit, from a world-space light grid (a uniform 3D grid over
    the scene bounds, built in compute next to light clustering); unshadowed at first, then the shadow atlas for
    lights that have tiles
  - ambient: probes then sky, as in probe captures; no screen-space terms
  - emissive is added
- A flag on `LightingConstants`, like `LightingFlagProbeCapture`, picks this world-space path inside the shared
  lighting code instead of copying it.

### 4. Ray-traced shadows

- **Sun:** one ray per pixel toward a direction sampled in the sun's disk (blue-noise, rotating every frame), from
  the GBuffer position offset along the normal. Output is a visibility mask, R16_FLOAT, with the hit distance kept
  for the denoiser's penumbra estimate.
- **Sun angular size:** a new `SceneEnvironment::sunAngularDiameterDegrees` (default 0.53, the real sun), exposed
  in Sky & Sun. Larger values give softer shadows.
- **Local lights:** a new `LightComponent::sourceRadius` (meters, default 0.05). The 4 shadowed lights with the most
  on-screen influence trace one ray each into an RGBA mask; others keep the atlas. More lights are Phase 11's ReSTIR.
- **Deferred lighting** reads the mask instead of the cascades (sun) or the atlas (traced lights). Contact shadows
  are skipped for traced lights, since ray tracing already resolves contact.
- **Denoiser (`raytracing/Denoiser`, shared with RTAO):**
  - temporal accumulation with per-pixel history length, reprojected with motion vectors and rejected on depth and
    normal disagreement
  - spatial a-trous filter (2-3 iterations) with depth, normal and luminance edge stopping; the kernel radius
    shrinks as the history grows and, for shadows, with the penumbra width estimated from hit distance
  - the approach of SVGF (Schied 2017) and AMD's FidelityFX Shadow Denoiser, written here for scalar signals

**Check:** with a 0.53 degree sun, column shadows on the atrium floor harden at the base and soften with distance;
A/B against cascades shows no acne, peter-panning or missing thin casters (chains, foliage).

### 5. Ray-traced ambient occlusion

- One cosine-distributed ray per pixel at full resolution, up to the AO radius, visibility rays only.
- The same denoiser as shadows. Store visibility and the average unoccluded direction, so bent normals and
  specular occlusion keep working exactly as with GTAO.
- Replaces GTAO when on (GTAO's passes are culled because nothing reads them).
- **Radius:** RTAO is not limited to the screen, so a larger radius (2-4 m) can occlude the arcades in a way GTAO
  never could. Keep the setting shared and compare both at the same radius first.

**Check:** AO view A/B against GTAO; occlusion behind objects at screen edges no longer fades; the path tracer's
AO-only mode (white sky, albedo 1, one bounce) matches at the same radius.

### 6. Ray-traced reflections

- **Trace:** the SSR trace's structure, half resolution, rotating source pixel in the 2x2 quad, GGX VNDF sampling;
  rays leave the GBuffer surface and are shaded at hits with the hit lighting from step 3. Misses read probes then
  sky.
- **Same output as the SSR trace** (radiance, confidence = 1 for any ray that was traced, hit distance), so SSR
  Resolve (ray reuse) and SSR Temporal (virtual-point reprojection, variance clipping) are reused unchanged. This is
  most of a reflection denoiser already, and keeps one code path to tune.
- **Roughness budget:** rays above *RT max roughness* (default 0.5) fall back to SSR then probes, so the expensive
  hit shading is spent where reflections are sharp. On Sponza's rough floor, compare 0.5 against 1.0 for cost and
  quality before choosing the default.
- **Hybrid option:** when a hit projects on screen and its depth matches the depth buffer, take radiance from the
  previous frame's color instead of shading the hit (as SSR does). It is cheaper, and keeps multi-bounce
  reflections; a setting so both can be compared.
- **Transparents** keep probes and sky.

**Check:** the curtains and columns reflect correctly where SSR has no data (off screen, behind the camera, occluded
by a column); no seams between RT and the SSR/probe fallback at the roughness cutoff.

### 7. Reference path tracer

- **A render mode,** not a view mode: Viewport > Path Tracing (and `--view "Path Tracing"`). It replaces the
  raster frame up to TAA and feeds the result to exposure, bloom and the tonemapper, so A/B shots match the
  real-time image's display transform.
- **Progressive:** one sample per pixel per frame into an RGBA32F accumulation buffer, averaged. Any change to the
  camera, scene, environment or render settings resets it. The stats overlay shows the sample count.
- **Integrator:**
  - unidirectional, up to 8 bounces with Russian roulette after 3
  - next-event estimation for the sun (disk sampling) and local lights (picked by power, one per bounce), with
    multiple importance sampling against BSDF sampling
  - the same GGX + Lambert BRDF as the raster path, sampled with VNDF; multiple-scattering compensation is turned
    off, since the path tracer computes those bounces for real
  - alpha-tested geometry, emissive surfaces, double-sided materials; blended materials as thin glass (straight
    transmission) at first
  - the sky radiance function itself as the environment (not the filtered cube), so the sky reference is exact
- **Sampling:** a Sobol or rank-1 lattice sequence per pixel with Owen scrambling (blue-noise error at low sample
  counts). White noise converges too, only slower.
- **Settings:** max bounces, samples to stop at (default 4096), firefly clamp off by default (a clamp biases the
  reference).
- **`--screenshot`** in Path Tracing waits for *samples to stop at* instead of 150 frames.

**Check:** a furnace test (white material, uniform white sky) gives exactly the sky radiance everywhere; Sponza
converges without fireflies that never resolve; the noise falls as 1/sqrt(samples).

### 8. Comparison tooling

- **A/B difference:** the viewport's A/B split gets a "Difference" mode: absolute error scaled by a factor, or a
  heat map, so the path tracer and a real-time mode can be compared per pixel.
- **Reference shots:** `--screenshot` with `--view "Path Tracing"` and a fixed `--camera` gives the reference; the
  same camera with each RT effect on and off gives the candidates. Save a small set of views (atrium, north arcade,
  curtains close up) in `docs/reference/` as the before/after record of this phase and the regression baseline for
  Phase 8.

### 9. Editor

- **Render Settings > Ray Tracing:** availability (adapter and tier, or why it is unavailable), and per effect:
  on/off, rays per pixel where it applies, max roughness for reflections, denoiser on/off (for raw-signal checks).
- **Sky & Sun:** sun angular diameter. **Light inspector:** source radius.
- **View modes:** RT Shadow Mask (raw and denoised), RTAO (raw and denoised), Reflection Hit Distance, Ray Hit
  Instances (the step 2 check), and Path Tracing as a render mode.
- **Stats:** BLAS count and memory (before and after compaction), TLAS instances, rays per frame per effect.

## Decisions, alternatives, and who uses what

| Area | Chosen | Alternatives | Why |
|---|---|---|---|
| API | DXR 1.1 inline `RayQuery` in compute | DXR 1.0 pipelines (raygen, hit groups, shader tables) | Reuses bindless vertex pulling, materials and lighting with no shader tables; Unreal's Lumen and most hybrid renderers use inline queries for shadows and AO. Pipelines can come later if hit-shader divergence becomes the bottleneck. |
| Optional RT | Runtime check with raster fallback for every effect | Require DXR | The Phase 6 techniques already exist; non-RT GPUs and Debug runs without RT stay useful. |
| BLAS granularity | One BLAS per mesh, one geometry per submesh | One BLAS per model; per submesh | Matches how `Mesh` stores buffers and how instances reference meshes; `GeometryIndex()` gives the submesh. |
| Hit to material | `InstanceID` = first `DrawData` index, plus `GeometryIndex()` | A separate hit-group table | Reuses `GpuScene`'s per-draw data; no new per-instance material data. |
| Alpha test | Non-opaque geometry, candidate loop in the ray query | Any-hit shaders (needs pipelines); ignore alpha | Inline queries have no any-hit; Sponza's foliage and chains need it. |
| Texture LOD at hits | Ray cones | Mip 0; ray differentials | Cheap, stable, no aliasing; ray differentials are more exact but cost more state (Akenine-Moller 2021). |
| Hit lighting | Shared `SurfaceLighting` with a world-space mode, visibility ray for the sun, world-space light grid | Separate hit-only lighting code; screen-space clusters | One lighting model for raster, captures and rays, so A/B differences are the effect's, not the code's. |
| Denoising (shadows, AO) | Own temporal + a-trous (SVGF-style) | NVIDIA NRD; AMD FidelityFX denoisers | Small, under our control and debuggable; NRD needs its own integration layer (NRI) and is a large dependency. Keep NRD as a later comparison. |
| Denoising (reflections) | Reuse SSR Resolve + Temporal | ReBLUR / a separate RT reflection denoiser | The SSR filters already do ray reuse and virtual-point reprojection on the same data layout. |
| RT shadow budget | Sun + 4 most important lights | All shadowed lights; stochastic light sampling | Fits the 6 ms budget; many shadowed lights is ReSTIR's job (Phase 11). |
| Path tracer | Progressive unidirectional with NEE + MIS, in compute | Bidirectional / Metropolis; offline export to another renderer | Converges on Sponza in seconds to minutes and shares the engine's BRDF, materials and sky, so differences are lighting, not translation. |

## Budget (1080p, RTX 4060 Laptop, Release)

| Pass | Target |
|---|---|
| Build TLAS | 0.1 ms |
| RT sun shadows + denoise | 0.6 + 0.4 ms |
| RT local-light shadows (4 lights) + denoise | 0.8 + 0.3 ms |
| RTAO + denoise | 0.8 + 0.4 ms |
| RT reflections trace (hit shading) | 1.5 ms |
| Resolve + temporal (shared with SSR) | 1.1 ms |
| **Total** | **about 6 ms** |

If reflections go over budget, lower *RT max roughness* first, then turn on the hybrid screen-space radiance.

## Risks

- **Alpha-tested foliage** makes every ray that crosses it run the candidate loop. Measure with the Ray Hit
  Instances view; if it dominates, give shadow and AO rays a cheaper path (lower mip for the alpha fetch).
- **Self-intersection** on the GBuffer's reconstructed positions: offset along the geometric normal, scaled with
  distance (Wachter and Binder 2019's robust offset), not a fixed bias.
- **Debug-layer cost:** GPU-based validation with ray queries is very slow; validate on short runs.
- **Laptop GPU budget:** the 4060 Laptop is slower than the desktop card the roadmap's numbers assume. Record which
  one each measurement used, as Phase 6 did.

## Verification plan

- `/W4` Debug and Release builds without warnings; `--gpu-validation` short runs with every RT effect on.
- `--dump-frame` with each RT effect on and off: the fallback's passes are culled when the RT effect replaces them.
- Camera-path sequences (step 0) with each effect on: no flicker or ghosting in the denoised output.
- Reference shots (step 8) for each effect against the path tracer.
- Per-pass GPU times against the budget table.
- A device without DXR 1.1 (or a forced `--no-ray-tracing` flag): the editor starts, the RT settings are disabled,
  and the image matches Phase 6.

## Deviations from the plan

- **Shadow mask channels.** The mask is one RGBA texture: the sun plus three local lights (not four), so one trace
  pass and one denoiser cover all of them.
- **Hit lighting tests every local light** instead of a world-space light grid. Sponza has five lights, so the grid
  was not worth building yet; it belongs with ReSTIR (Phase 11) or a scene with many lights.
- **Reflections above the RT roughness cutoff fall back to probes and sky, not SSR,** and the hybrid
  screen-space-radiance option was not built. The cutoff first defaulted to 1.0 (all surfaces traced), but one
  ray per pixel on near-diffuse walls and floors stayed grainy in motion; it now defaults to 0.6, which leaves
  Sponza's rough stone to the probes (lit with DDGI since Phase 8) and cuts the trace from 2.0 to 0.4 ms.
- **Denoiser.** 3x3 a-trous at steps 1, 2 and 4 instead of 5x5 at steps 1 and 2: the same footprint at 0.21 ms per
  iteration instead of 0.57 ms. No penumbra-aware kernel; temporal accumulation (up to 32 frames) does most of the
  work.
- **RT AO** applies the shared AO power after denoising (GTAO applies it per pixel), and fades occluders over the
  outer 60% of the radius as GTAO does, so the two compare at the same settings.
- **Path tracer.**
  - It is a view mode (`Path Tracing`), not a separate render mode, so `--view` and the view-mode menu reach it.
  - Random numbers are PCG white noise, not Sobol with Owen scrambling: it converges, just a little slower.
  - Local lights are picked uniformly, not by power.
  - There is no MIS. The sky function excludes the sun disk and local lights are points, so next-event estimation
    is the only way light reaches a surface from them, and the estimate stays unbiased.
  - Blended materials are invisible to rays (Sponza has none), not thin glass.
- **Not built:** the A/B "Difference" mode (step 8), the furnace test, and reference shots in `docs/reference/`.
  Reference images are not committed because they are large binaries; `--view "Path Tracing" --spp 4096
  --screenshot` regenerates them in about a minute.
- **Added:** automated runs (`--screenshot`, `--camera-path`) ignore mouse and keyboard input, after a stray scroll
  wheel moved the camera during a 4096-sample capture. Reflection-probe captures wait while the path tracer runs,
  because it renders none of the raster passes they reuse.

## Verification (RTX 4060 Laptop)

All numbers at 1920x991, 100% screen percentage, Release, default Sponza camera.

- **Builds:** `/W4` Debug and Release without warnings.
- **GPU-based validation** (`--gpu-validation --dump-frame`, every RT effect on): no messages. The frame dump shows
  every RT pass live, with GTAO and the SSR trace absent when their RT replacements are on.
- **Fallback:** with `--no-ray-tracing` the image matches the pre-phase capture within 4/255 per channel (99th
  percentile 2/255); the difference is TAA convergence and Debug-vs-Release rounding.
- **Scene:** Sponza is one mesh, so one BLAS; compaction shrinks it from 17.5 to 7.8 MB. The Ray Tracing Instances
  view matches the raster geometry.
- **GPU time:**

  | Pass | ms |
  |---|---|
  | Build Ray Tracing Scene | 0.04 |
  | RT Shadows + denoise (temporal, 3 a-trous) | 1.15 + 0.21 + 0.63 |
  | RTAO + denoise | 0.65 + 0.46 + 0.88 |
  | RT Reflections trace + resolve + temporal | 1.07 + 0.27 + 0.39 |
  | **Total** | **5.76** (budget 6) |

  The whole frame is 8.47 ms with ray tracing (8.34 ms averaged over the `sponza-atrium` camera path) and 4.10 ms
  without. RT replaces GTAO and SSR but not the shadow maps, which transparents and probe captures still use.
- **Temporal stability:** over 26 frames with a still camera, the mean per-pixel standard deviation is 0.70/255 with
  RT on and 1.23/255 with raster only (TAA jitter, GTAO and SSR noise). Frames captured along the camera path show
  no ghosting or smearing.
- **Path tracer:** 10.95 ms per sample; 4096 samples in about a minute. RMS error against the 4096-sample image:
  36.6, 14.0, 5.1 and 2.7 (of 255) at 16, 64, 256 and 1024 samples, so it falls roughly as 1/sqrt(samples).
- **Against the reference:** the path tracer shows warm bounce light under the arches and much darker arcade
  interiors than either real-time image, which still light them with unoccluded sky SH. That is the error Phase 8's
  DDGI targets.
- **Not verified:**
  - The editor UI (Render Settings > Ray Tracing, the inspector's angular size and source radius) was built but not
    clicked through; shader hot reload of the RT shaders was not tried.
  - A GPU without DXR 1.1: only simulated with `--no-ray-tracing`.
  - Scenes with many meshes, moving instances or many lights: Sponza exercises one BLAS build and one compaction,
    and BLAS eviction never triggered.
