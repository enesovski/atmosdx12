# Phase 6: screen-space lighting and reflection probes

**Status:** ✅ implemented (see Verification for what was and was not checked on screen).

**Goal:** the raster baseline for ambient occlusion, reflections and small-scale shadowing. It is also the fallback
for Phase 7 whenever ray tracing is off or unsupported.

**Done when (from the roadmap):**

- The atrium floor shows stable reflections of the columns and curtains.
- Arcades and curtain folds are occluded convincingly.
- Off-screen reflections fall back to probes without visible seams.

## Frame after Phase 6

```text
Sky Light *, Shadows
[Reflection probe capture]   one probe per frame, only when dirty (see below)
  Probe View +X..-Z          rebinds ViewConstants to a cube face (side-effect pass)
  Probe Depth / GBuffer / Lighting / Sky / Face Copy     128x128, x6
  Probe View Restore         rebinds the camera's ViewConstants
  Probe Mips 1-7, Probe Prefilter Mip 0-5                GGX-filtered into the probe cube array
Depth Prepass, GBuffer
Hi-Z Mip 0-7                 closest/farthest depth pyramid (R32G32)                   when SSR is on
GTAO                         half resolution, 2 slices x 2 x 6 steps, AO + bent normal   when AO is on
GTAO Denoise, GTAO Temporal  4x4 bilateral blur, reprojected history
SSR Trace                    half resolution, one GGX-sampled ray per pixel through the Hi-Z
SSR Resolve                  full resolution, BRDF-weighted reuse of 4 neighbouring rays
SSR Temporal                 reprojected history with variance clipping
Light Clustering
Deferred Lighting            direct (+ contact shadows) + indirect (AO, specular occlusion,
                             SSR over probes over sky); AO is bilaterally upsampled here
Sky, Transparent             transparents get probes and sky, not screen-space terms
SSR Color Copy               scene color -> previous-frame color for next frame's SSR
Temporal AA, post ...
```

Every screen-space pass is culled by the render graph when its feature is off (nothing reads its output).

## What is built

### Hi-Z depth pyramid (`screenspace/DepthPyramid`, `Passes/DepthPyramid.hlsl`)

- **Format:** R32G32_FLOAT; x is the closest depth of the cell (max, reverse-Z), y the farthest (min). SSR traces
  against x; Phase 10's occlusion culling will test against y.
- **Size:** mip 0 is the render resolution rounded up to a multiple of 128, with 8 mips, so every mip is exactly
  half the previous one and a cell's footprint is a plain power of two. Padding is depth 0 (sky), which never
  occludes a ray and is conservative for culling.
- **Passes:** one compute dispatch per mip, reading the previous mip through its UAV (the whole pyramid stays in
  UNORDERED_ACCESS, so the graph only inserts UAV barriers).

### GTAO (`screenspace/AmbientOcclusion`, `Passes/GTAO.hlsl`)

Ground-truth ambient occlusion (Jimenez et al. 2016), with the integration and bent normals of Intel's XeGTAO:

- **Half resolution.** Each half-resolution pixel uses the full-resolution pixel at (2x, 2y) as its sample point.
- **Slices:** 2 per pixel, 6 steps per side with a quadratic step distribution, inside a world-space radius
  (default 1 m) that falls off over its outer 60%. The cosine-weighted visibility is integrated analytically
  between the two horizons, with the normal projected into the slice.
- **Strength:** visibility is raised to a power (2.0 by default, XeGTAO uses 2.2).
- **Noise:** a 4x4 interleaved pattern rotates the slices and offsets the steps per pixel; the rotation also
  advances every frame (6-frame cycle), so the spatial and temporal filters together see 96 directions.
- **Bent normal:** the visibility-weighted average unoccluded direction, stored in world space (stable under camera
  rotation) next to the AO in RGBA16F.
- **Denoise:** a 4x4 depth-aware box blur removes the noise pattern, then a temporal pass reprojects the history with
  the motion vectors and clamps it to the 3x3 neighbourhood range of the blurred result.
- **Upsample:** deferred lighting fetches the 2x2 nearest half-resolution texels with bilinear weights times a
  depth-similarity weight, so AO does not bleed across edges.
- **Application** (`Lighting/AmbientOcclusion.hlsli`):
  - the final AO is `min(material AO, GTAO)`, so baked crevice AO is not darkened twice
  - diffuse indirect uses Jimenez's multi-bounce fit (bright albedo loses less light) and the bent normal for the
    irradiance lookup
  - specular occlusion intersects the visibility cone (from AO, around the bent normal) with the GGX lobe's cone
    around the reflection vector (Jimenez 2016's GTSO, with the cone-cone approximation Unreal uses); it scales
    probe and sky reflections, not SSR, which already traced its visibility

### Screen-space reflections (`screenspace/ScreenSpaceReflections`, `Passes/ScreenSpaceReflections.hlsl`)

Stochastic SSR in the style of Frostbite (Stachowiak 2015) and AMD FidelityFX SSSR:

- **Trace** at half resolution. The source pixel inside each 2x2 quad rotates every frame. A GGX half vector is
  sampled from the visible-normal distribution (Heitz 2018), so rays are only spent on visible microfacets.
  Pixels rougher than *max roughness* are not traced. The default is 1.0, not Unreal's 0.6: Sponza's floor has
  a roughness of about 0.9, and at 0.6 the atrium floor would get no screen-space reflections or occlusion at all.
  Ray reuse and the temporal filter keep the rough lobes usable, at the cost of some speckle on very rough
  surfaces.
- **Hierarchical tracing** through the Hi-Z (closest depth): the ray advances to the nearest cell boundary or the
  cell's depth plane, climbs a level when a whole cell was skipped and descends otherwise, up to 64 iterations.
- **Hit validation:** inside the screen, not the sky, not a back face, and within *thickness* of the surface;
  confidence fades near the screen edges and toward max roughness.
- **Radiance** comes from a copy of the last lit frame's scene color (made after transparents), at the hit
  reprojected with the view-projection that frame was rendered with. Reflections therefore include earlier
  reflections, so multiple bounces converge over frames, as in Unreal. Debug views skip the copy and keep
  reprojecting the last lit one, so the Reflections view still shows SSR.
- **Resolve (ray reuse):** each full-resolution pixel reuses the 4 half-resolution rays around it. Each ray is
  re-weighted by this pixel's BRDF for the ray's direction over the ray's sampling pdf (a ratio estimator), so a
  rough pixel borrows neighbours' rays while a mirror effectively keeps its own. Output: average radiance of the
  hits, the share of rays that hit (confidence), and the average hit distance.
- **Temporal filter:** reprojects the history with the reflected point's virtual position behind the surface for
  smooth surfaces (reflections move with parallax, not with the floor) and with the surface motion for rough ones,
  then clips it to the neighbourhood's mean ± 1.25σ, as TAA does.

### Reflection probes (`lighting/ReflectionProbes`, `Passes/ReflectionProbe.hlsl`, `Lighting/ReflectionProbes.hlsli`)

- **Component:** `ReflectionProbeComponent` on an entity. It is captured at the entity's world position, and has an
  axis-aligned box (extents and a box offset from the capture point), a blend distance and an intensity. The box
  is both the influence volume and the parallax-correction box; the offset keeps the capture at eye height while
  the box reaches the floor (Unity's Box Offset).
- **Editor:** Hierarchy > Create > Reflection Probe or the inspector's Add Component menu; the inspector has the
  box, blend and intensity plus a Recapture button. Viewport icons pick probes like lights, and a selected probe
  draws its box (Show > Light Ranges and Probe Boxes).
- **Scene:** `scenes/sponza.json` has three probes: the atrium (22 x 11 x 7.2 m box) and the two ground-floor
  arcades.
- **Capture with the full renderer.** The six faces render through the same depth prepass, GBuffer, deferred
  lighting and sky passes as the camera, at 128x128, with their own `ViewConstants` and draw lists. Captures run in
  a lighting mode that loops over all lights (the cluster grid belongs to the camera), picks the sun cascade by
  bounds instead of view depth, leaves out the sun disk (the sun is a direct light), and uses only sky IBL as
  ambient (no feedback from other probes, no screen-space terms).
- **Filtering:** a mip chain of the raw capture, then GGX prefiltering into a cube array (16 probes x 6 mips of
  128x128) with filtered importance sampling (Křivánek 2008), which avoids the sparkles plain importance sampling
  leaves in rough mips.
- **When probes capture:** a probe is dirty when it is new or moved, or when anything it can see changes: the sun,
  lights, mesh instances, lighting settings, or the asset manager's ready count. Captures wait while assets are
  loading, then the dirty probe nearest the camera captures, one per frame. Render Settings and the probe inspector
  have a Recapture button.
- **Shading:** probes are sorted smallest first; each pixel walks them, weighting each by how far inside its box it
  is (fading over the blend distance) and passing the remaining weight on. Sky IBL takes whatever weight is left.
  Each probe's direction is box-projected (Lagarde 2012).
- **Order:** `specular = lerp(probes-then-sky x specular occlusion, SSR, SSR confidence)`.
- Transparents use probes and sky too; they get no SSR or GTAO (they are not in the depth buffer).

### Contact shadows (`Lighting/ContactShadows.hlsli`)

- A 12-step screen-space march from each pixel toward the light, up to *length* (0.3 m), against the depth buffer
  with a thickness test that grows with distance along the ray. Steps are dithered with interleaved gradient noise,
  which TAA resolves.
- Applied to the sun and to local lights that already cast shadow-map shadows (`min` with the shadow map), so it
  restores the contact detail that cascades and the atlas lose to resolution and bias.

### View modes

| View mode | Shows |
|---|---|
| Direct Lighting | sun and local lights only, with shadow maps and contact shadows |
| Indirect Lighting | ambient and reflections only |
| Reflections | what specular surfaces reflect: SSR blended over probes over sky, with specular occlusion, before the Fresnel/BRDF scale |
| Ambient Occlusion | `min(material AO, GTAO)` (was material AO only) |

## Decisions, alternatives, and who uses what

| Area | Chosen | Alternatives | Why |
|---|---|---|---|
| AO | GTAO, half resolution, bent normals | SSAO (Crytek), HBAO+, ASSAO | Physically based cosine-weighted visibility and bent normals for specular occlusion; Unreal, Call of Duty and XeGTAO use it. |
| AO resolution | Half, with bilateral upsample | Full resolution | AO is low-frequency; half resolution is a quarter of the cost (Unreal and HDRP default to half). |
| AO denoise | 4x4 spatial + temporal | Spatial only; temporal only | Matches the 4x4 noise pattern; temporal multiplies the sample count by the frame cycle. |
| AO combination | `min(material, GTAO)`, multi-bounce | Multiply | Avoids double darkening of baked AO (Frostbite, Lagarde 2014). |
| Specular occlusion | Cone-cone (bent normal vs. GGX lobe) | Lagarde's AO/roughness formula | Uses the bent normal GTAO already computes; Unreal does the same. |
| Hi-Z | One pyramid with closest and farthest depth, 8 mips on a 128-aligned size | Separate min and max pyramids; non-power-of-two mips | One resource serves SSR (closest) and Phase 10's culling (farthest); exact halving keeps cell math trivial. |
| SSR tracing | Hierarchical through the Hi-Z | Linear ray march (McGuire 2014 DDA) | Long rays in few iterations; Unreal, Frostbite and FidelityFX SSSR. |
| SSR sampling | Stochastic GGX VNDF rays at half resolution + ray reuse + temporal | One mirror ray, blurred by roughness (cone tracing) | Correct glossy lobes and contact hardening (Stachowiak 2015); cone tracing needs a color pyramid and smears contacts. |
| SSR radiance | Previous frame's scene color, reprojected | Current frame (lighting split into two passes) | No extra lighting pass, and multi-bounce for free; Unreal does the same. |
| Probe capture | Full renderer per face, 128x128, one probe per frame | Forward-lit capture shader; baked offline | Same lighting as the camera, so no seams between SSR and probes; captures are cheap at 128x128. |
| Probe blending | Smallest volume first, remaining-weight accumulation | Two nearest probes; per-cluster probe lists | Simple and order-independent of distance (HDRP); a handful of probes needs no cluster culling yet. |
| Probe projection | Box (Lagarde 2012), influence box = projection box | Sphere; separate boxes | Unity's default; one box is easy to place in the editor. |
| Contact shadows | Screen-space march, sun + shadowed local lights | Ray-traced shadows (Phase 7) | The raster fallback that Unreal and HDRP use. |

### Render settings (Render Settings panel, saved with the scene)

| Category | Settings |
|---|---|
| Ambient Occlusion | on/off, radius (1 m), power (2.0), specular occlusion |
| Screen-Space Reflections | on/off, max roughness (1.0), thickness (0.25 m) |
| Reflection Probes | on/off, captured/waiting counts, Recapture Probes |
| Contact Shadows | on/off, length (0.3 m) |

### Tooling

- **`--screenshot file`**, with `--view <view mode>` and `--camera x,y,z,yaw,pitch`. The app renders until assets
  and probe captures settle, waits 150 frames for TAA, exposure and the screen-space histories, saves a PNG of the
  fullscreen viewport, logs per-pass GPU times and exits. A debug view is switched on halfway through, after
  frames in Lit, so SSR has a lit image to reflect. Phase 7's A/B comparisons against the path tracer can reuse it.
- **Render graph fix.** The graph now flushes a pass's barriers before its execute callback. The ImGui overlay
  records through the native command list and never flushed, so on a frame that both rendered straight into the
  back buffer (F11) and took a screenshot (F12), ImGui drew into a back buffer that was still in COPY_SOURCE.
  GPU-based validation reported it once the screenshot tool used the fullscreen viewport.

## Deviations from the roadmap

- **Probes are axis-aligned.** Entity rotation and scale are ignored; the box is the component's extents around the
  entity's position plus its box offset. Rotated boxes can come when a scene needs them.
- **Probes give specular only.** Their diffuse (irradiance) is left to Phase 8's DDGI; diffuse ambient still comes
  from the sky SH, so arcades keep receiving unoccluded sky diffuse (scaled by GTAO) until then.
- **Probe captures do not see the screen-space effects** and are only sun-shadowed inside the camera's cascades
  (60 m by default), because the cascades are fitted to the camera.

## Verification (RTX 4060 Laptop)

- **Builds:** `/W4` Debug and Release compile with no warnings. The Debug executable could not be relinked
  because an editor instance was running from it, so the runtime checks used Release.
- **GPU-based validation** (`--gpu-validation`, Release, Sponza with the three probes, including the probe-capture
  frames): no messages after the barrier fix above.
- **Frame graph** (`--dump-frame`): every Phase 6 pass is live with its settings on, in the order above; the
  probe passes appear only on capture frames.
- **On screen** (settled `--screenshot` captures at 1920x991, 100% screen percentage, default camera and from
  inside the north arcade):
  - **Lit:** contact occlusion at the curtain bases, columns and foliage. The floor reflects the curtains and their
    gold trim, and probe light shows on the undersides of the arches.
  - **Ambient Occlusion:** curtain folds, the arcade groin vaults, foliage and the column bases are occluded,
    with no halos at depth edges after the bilateral upsample.
  - **Reflections:** SSR on the floor and walls blends into the atrium and arcade probes, and parts no probe
    covers fall back to the sky. No hard seams at the screen edges or between probes. Before the probes were
    added, every off-screen reflection was flat sky blue.
- **GPU time** (Sponza, default camera, 1920x991, Release; another editor instance shared the GPU): 7.4 ms per
  frame. Phase 6 passes: GTAO 0.66 ms (all three passes), Hi-Z 0.15 ms, SSR 2.0 ms (trace 0.53, resolve 1.12,
  temporal 0.36), SSR color copy 0.1 ms. Deferred lighting with contact shadows and probes is 1.46 ms. A probe
  capture adds six 128x128 deferred renders on the frames it runs.
- **Not verified:**
  - **Stability in motion:** SSR and GTAO under camera movement, and TAA with the new noise (needs real input).
    The speckle very rough SSR leaves on still frames is the first thing to look at.
  - **Shader hot reload, and the inspector and viewport UI for probes.** The UI and its icons were built, but
    nothing was clicked through.
  - **Done-when assessment:** probe reflections are stable by construction. Floor reflections of columns and
    curtains are visible but soft, because the floor is ~0.9 rough. Arcade occlusion is local only: GTAO's 1 m
    radius cannot darken a whole arcade against the unoccluded sky diffuse, which is Phase 8's job (DDGI sky
    visibility).
