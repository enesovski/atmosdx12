# Ray tracing in AtmosDX12

This explains how ray tracing works in general, and then how the engine uses it (Phase 7). The decisions and
measurements are in [phases/phase-7.md](phases/phase-7.md).

## Part 1: the theory

### Rasterization asks the other question

A rasterizer takes each triangle and asks *which pixels does it cover?* That is fast, but it only answers questions
about the camera's view. Lighting needs other questions: *can this point see the sun? what does this mirror reflect,
including things behind the camera? how much sky does this corner see?* Raster engines answer them with
approximations that each have blind spots: shadow maps (limited resolution), screen-space effects (only what is on
screen), probes (only where they were captured).

A **ray** asks those questions directly: *starting at point O, going in direction D, what is the first surface I
hit, and how far away is it?* Any point in the scene can cast one in any direction.

### Acceleration structures

Testing a ray against every triangle would be far too slow (Sponza has about 260,000). The GPU instead builds a
**bounding volume hierarchy (BVH)**: a tree of nested boxes, each containing the triangles below it. A ray only
descends into the boxes it actually passes through, so it touches a few dozen boxes instead of every triangle.

DirectX Raytracing (DXR) splits this into two levels:

- A **bottom-level acceleration structure (BLAS)** holds the triangles of one mesh, in the mesh's own space. It is
  expensive to build, so it is built once.
- A **top-level acceleration structure (TLAS)** holds *instances*: a reference to a BLAS plus a transform. It is
  cheap, so it is rebuilt every frame and objects can move without touching their triangles.

A ray walks the TLAS, enters each instance's BLAS in that instance's space, and reports the closest hit: which
instance, which geometry inside it, which triangle, the distance `t`, and the **barycentric coordinates** of the
hit inside the triangle (the weights used to interpolate its vertices' normals and UVs).

After a build, the driver can tell how much memory the BLAS really needs, and **compaction** copies it into a
buffer of that size (Sponza's BLAS shrinks from 17.5 to 7.8 MB).

### Inline ray queries

DXR offers two ways to trace. **Ray-tracing pipelines** (DXR 1.0) run separate shaders for ray generation, hits
and misses, chosen through a shader table. **Inline ray queries** (DXR 1.1) trace from any ordinary shader with a
`RayQuery` object: you start the query, loop while it reports candidate hits, and read the committed result.
Inline queries need no shader tables and reuse the engine's existing compute passes and bindless data, which is
why this engine uses them.

Transparent-cutout surfaces (leaves, chains) need one extra step: their triangles are marked *non-opaque*, so the
query stops at each candidate and the shader decides, by sampling the texture's alpha, whether the ray really hits.

### What a ray-traced effect computes

Lighting at a point is an **integral** over directions: the light arriving from every direction, weighted by the
material's response (the BRDF) and the angle. Ray tracing estimates such integrals with **Monte Carlo
integration**: pick random directions, trace them, and average. With `N` samples the error shrinks as
`1/sqrt(N)`, so quality is a matter of how many rays you can afford and how cleverly you pick them.

**Importance sampling** picks directions where the integrand is large, and divides each sample by its
probability density (pdf) so the average stays correct:

| Effect | What is integrated | How rays are drawn |
|---|---|---|
| Soft shadows | Visibility of an area light (the sun's disk, a bulb) | Uniformly over the light's area or solid angle |
| Ambient occlusion | Cosine-weighted visibility of the hemisphere, within a radius | Cosine-weighted around the normal (pdf = cos/pi) |
| Reflections | Incoming light weighted by the GGX specular lobe | From the lobe's *visible* normals (VNDF, Heitz 2018) |

A real-time budget allows about **one ray per pixel per effect**, which on its own is very noisy.

### Denoising

Two observations make one ray per pixel usable:

1. **Time.** Last frame's pixel saw almost the same point. **Temporal accumulation** reprojects the previous
   result with the motion vectors, checks that it really is the same surface (depth and normal agree), and blends
   the new sample in. After 32 frames, each pixel has effectively 32 samples.
2. **Space.** Neighbours on the same surface see almost the same thing. An **edge-aware spatial filter** averages
   them, but gives little weight to neighbours at a different depth or with a different normal, so edges stay
   sharp. The **a-trous** filter (Dammertz 2010) does this cheaply by running a small kernel several times with
   growing gaps (1, 2, 4 pixels).

This is the structure of SVGF (Schied 2017) and most real-time ray-tracing denoisers.

### Path tracing: the reference

A **path tracer** solves the whole rendering equation without approximations. From the camera it follows a ray to
a surface, then picks a new random direction from the BRDF and continues, bouncing until the path escapes to the
sky or is ended at random. Each path adds:

- **Next-event estimation (NEE):** at every bounce, a shadow ray toward a light. Small, bright lights such as the
  sun would almost never be hit by chance, so they are sampled directly.
- **Emission** from surfaces the path hits, and the **sky** when it escapes.
- **Russian roulette:** after a few bounces, a path is ended with a probability that grows as it carries less
  energy, and survivors are scaled up to compensate. This stops infinite paths without bias.

One path per pixel per frame, averaged over hundreds or thousands of frames, converges to the correct image: soft
shadows, every bounce of indirect light, glossy interreflections. It is far too slow for real time, but it is the
**ground truth** every real-time effect can be compared against.

### Two practical details

- **Self-intersection.** A ray leaving a surface can hit that same surface because of floating-point rounding. Ray
  origins are pushed slightly off the surface along its normal, by an amount that grows with distance from the
  world origin (Wachter and Binder 2019).
- **Texture filtering.** A rasterizer picks texture mip levels from screen-space derivatives; a ray hit has none.
  **Ray cones** (Akenine-Moller 2021) track how wide the ray's footprint has become by the time it hits, and choose
  the mip from that width and the triangle's texel density.

## Part 2: in our code

### Where things are

| File | Role |
|---|---|
| `graphics/d3d12/GraphicsDevice` | Checks for DXR 1.1; `SupportsRayTracing()` (false with `--no-ray-tracing`) |
| `graphics/d3d12/Buffer` | `BufferUsage::AccelerationStructure`: lives in the AS state, its SRV is the AS view |
| `graphics/rendergraph/RenderGraph` | `BuildAccelerationStructure` / `ReadAccelerationStructure`: order passes, no transitions |
| `graphics/GpuScene` | Per-draw `RayGeometryData` table and the instance list the TLAS is built from |
| `graphics/raytracing/RayTracingScene` | BLAS per mesh (with compaction), TLAS per frame |
| `graphics/raytracing/RayTracedShadows` | Sun + 3 local lights, denoised |
| `graphics/raytracing/RayTracedAmbientOcclusion` | RTAO in GTAO's output layout, denoised |
| `graphics/raytracing/RayTracedReflections` | Reflection rays, filtered by SSR's resolve and temporal passes |
| `graphics/raytracing/RayTracingDenoiser` | Temporal accumulation + 3 a-trous passes, shared by shadows and AO |
| `graphics/raytracing/PathTracer` | The reference path tracer and the Ray Tracing Instances view |
| `shaders/RayTracing/RayTracing.hlsli` | Ray queries with alpha testing, hit-surface reconstruction, ray cones, random numbers |
| `shaders/RayTracing/HitLighting.hlsli` | Lighting at a hit, with the same BRDF and light code as deferred lighting |
| `shaders/Passes/RayTraced*.hlsl`, `PathTracer.hlsl`, `RayTracingDenoiser.hlsl` | One file per pass |

All of it is created only when the GPU supports DXR 1.1. Without it, `SceneRenderer` never builds a TLAS and every
effect runs its Phase 6 technique, so the image is the same as before ray tracing existed.

### Frame

```text
Shadows (cascades + atlas: transparents and probe captures still use them), Light Clustering
Depth Prepass, GBuffer
Build Ray Tracing Scene      new BLASes, pending compactions, then the TLAS
RT Shadows                   1 sun ray + up to 3 light rays per pixel -> RGBA mask
  RT Shadow Denoise          temporal, a-trous x3
RTAO                         1 cosine ray per pixel (replaces GTAO)
  RTAO Denoise               temporal, a-trous x3, then the AO power
RT Reflections Trace         half resolution, 1 GGX ray per pixel, lit at the hit (replaces the SSR trace)
  RT Reflections Resolve     SSR's ray reuse
  RT Reflections Temporal    SSR's temporal filter
Deferred Lighting            reads the shadow mask, RTAO and the reflections
Sky, Transparent, TAA, post
```

### Building the scene

`RayTracingScene::Prepare` runs on the CPU every frame:

1. **Compactions.** Sizes that builds reported two frames ago (their frame slot's fence has passed, so the
   readback is valid) become compacted copies, which replace the original in the BLAS table before the TLAS is
   written.
2. **BLAS builds.** A mesh seen for the first time gets a BLAS: one geometry per submesh, marked opaque unless its
   material is masked or blended. BLASes are keyed by `Mesh::GetId()`, a process-unique id, and dropped after 600
   frames unused.
3. **TLAS instances.** One per mesh instance. The trick that connects a hit to the engine's data: the instance's
   `InstanceID` is the index of its **first draw** in `GpuScene`, and a BLAS's geometry index is the submesh index.
   So a hit's draw is `InstanceID() + GeometryIndex()`, and the existing `DrawData` (world matrix, normal matrix,
   material) and the new `RayGeometryData` (vertex and index buffer indices, flags) are found without any new
   per-instance data.

The **Build Ray Tracing Scene** pass records the builds, copies the compacted sizes to a readback buffer, records
the compaction copies and builds the TLAS, with UAV barriers between the steps. Acceleration structures stay in
their own resource state forever, so the render graph only orders the passes and adds a UAV barrier between the
build and the readers.

### Shading a hit

Every ray-tracing shader includes `RayTracing/RayTracing.hlsli`:

- `TraceClosest(scene, ray)` and `TraceVisibility(scene, ray)` run a `RayQuery`, alpha-testing non-opaque
  candidates in the loop (`AcceptCandidate`). Visibility rays stop at the first accepted hit.
- `LoadHitSurface(scene, hit, direction, coneWidth)` fetches the triangle's three vertices through the bindless
  buffers, interpolates them with the barycentrics, applies the normal map, and samples the material at the
  ray-cone mip.

`RayTracing/HitLighting.hlsli` lights that surface with `Lighting/SurfaceLighting.hlsli`, the same code as deferred
lighting, so differences between raster and ray-traced images come from the technique, not from duplicated
lighting code. Two things change at a hit: the sun is shadowed by a visibility ray (cascades only cover the camera's
view), and every local light is tested (the cluster grid belongs to the camera).

### The effects

- **Shadows.** The sun's direction is sampled inside its disk (`SceneEnvironment::sunAngularDiameterDegrees`,
  0.53 degrees by default) and each traced light's position on its bulb (`LightComponent::sourceRadius`), which
  gives soft shadows that harden at contact. `LightSetup::AssignRayTracedShadows` gives the three shadow-casting
  lights nearest the camera channels 1-3 of the mask (the sun is channel 0); deferred lighting reads the mask
  instead of the cascades and those lights' atlas tiles. Other lights keep their shadow maps.
- **Ambient occlusion.** Same output as GTAO (bent normal, visibility), so bent normals and specular occlusion work
  unchanged. Occluders fade over the outer 60% of the radius, and the AO power is applied after denoising, so both
  techniques respond to the same settings. RTAO is not limited to the screen: occluders behind the camera count.
- **Reflections.** The trace mirrors the SSR trace (same quad rotation, VNDF sampling and lobe trim), but each ray
  is real and its hit is lit. It writes the hit position and pdf plus the radiance, which is exactly what SSR's
  resolve needs to reuse neighbouring rays (`SsrFlagRayTraced`), so the SSR filters double as the reflection
  denoiser. Above *Reflection max roughness*, surfaces fall back to probes and sky.
- **Path tracer** (the **Path Tracing** view mode). One path per pixel per frame into an RGBA32F sum; the image
  shown is the sum over the sample count. Any change to the camera, sun, lights, geometry or relevant settings
  changes a hash and restarts accumulation. It uses NEE for the sun and for one randomly picked local light per
  bounce, the engine's GGX + Lambert BRDF (sampled as a mix of VNDF and cosine lobes), Russian roulette after three
  bounces, and the analytic sky function as the environment. TAA is off in this mode; exposure, bloom and the
  tonemapper are the same as in the raster image.

### Global illumination (Phase 8)

The DDGI probe volume (`graphics/gi/DdgiVolume`, [phases/phase-8.md](phases/phase-8.md)) is another user of the same
library: every probe traces rays with `TraceClosest`, shades hits with `LoadHitSurface`, and samples the previous
frame's probes at each hit, so light bounces accumulate over frames. Hit lighting then reads the probes too, so
ray-traced reflections show bounce light.

### Settings, views and tools

- **Render Settings > Ray Tracing:** availability, BLAS memory, a toggle per effect, reflection max roughness, the
  denoiser toggle (off shows the raw signal), and the path tracer's bounces and sample budget.
- **Inspector:** Sky & Sun > Angular size; Light > Source radius.
- **View modes (Ray Tracing group):** Path Tracing, Ray-Traced Shadows (denoised sun visibility), Ray Tracing
  Instances (primary rays colored by draw, to check the TLAS against the raster image).
- **Command line:** `--no-ray-tracing` (behave as if the GPU had no DXR 1.1), `--spp N` (path-tracer sample budget;
  Path Tracing screenshots wait for it), `--camera-path file.json` with `--capture-frames N` (repeatable motion
  tests, see `scenes/paths/`).

### Adding a ray-traced effect

1. Write a compute shader in `shaders/Passes/` that includes `RayTracing/RayTracing.hlsli` (and
   `RayTracing/HitLighting.hlsli` if it shades hits), with `RayTracingSceneIndices` first in its root constants.
2. Write a pass class in `graphics/raytracing/` that takes `RayTracingInputs`; in setup, call
   `DeclareRayTracingReads` (or at least `ReadAccelerationStructure(inputs.tlas)`), and in execute fill the
   indices with `RayTracingScene::GetIndices`.
3. If the signal is one noisy ray per pixel, give the pass a `RayTracingDenoiser`.
4. Add a `RenderSettings` toggle, its `VisitRenderSettings` line and a row under Render Settings > Ray Tracing, and
   decide in `SceneRenderer::GetRayTracingFeatures` when it runs and what it replaces.
