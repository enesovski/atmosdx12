# Phase 8: global illumination

**Status:** ✅ implemented (see Verification for what was and was not checked).

**Goal:** dynamic diffuse GI, so sunlight bouncing off the atrium floor lights the arcades, curtains bleed color, and
covered areas stop receiving unoccluded sky light.

**Done when (from the roadmap):**

- With only the sun, the arcades are lit by bounce light that matches the path-traced reference closely.
- There are no visible light leaks through Sponza's walls.
- The GI updates within a second when the sun moves.

## Frame after Phase 8

```text
Sky Light, Shadows, Light Clustering
Build Ray Tracing Scene
DDGI Trace                 raysPerProbe rays per probe (128), lit with last frame's probes   with ray tracing
DDGI Blend Irradiance      6x6 octahedral texels per probe, hysteresis 0.97
DDGI Blend Distance        14x14 texels per probe, half the probes per frame
DDGI Update Probes         relocation and classification
[Reflection probe capture] lit with DDGI
Depth Prepass, GBuffer, RT shadows / RTAO / RT reflections (Phase 7)
Hi-Z, SSGI Trace, SSGI Resolve, SSGI Denoise   without ray tracing (the fallback)
Deferred Lighting          diffuse indirect = DDGI (or sky SH, with SSGI over it)
Sky, [DDGI Probe View], Transparent (DDGI too), TAA, post
```

## What is built

### DDGI probe volume (`graphics/gi/DdgiVolume`, `Passes/DDGI.hlsl`, `Lighting/DDGI.hlsli`)

Dynamic diffuse global illumination after Majercik et al. 2019 (the RTXGI design):

- **Grid.** One volume fitted to the bounds of the opaque and masked draws, with probes about *probe spacing* apart
  (1.25 m by default) and at most 16,384 probes (the spacing grows if the scene needs more). Sponza gets
  25 x 11 x 16 = 4,400 probes about 1.24 m apart. Any change of the bounds or spacing restarts the volume.
- **Storage.** Two `Texture2DArray` atlases, one slice per probe z, probes tiled in x and y:
  - irradiance: 6x6 octahedral texels per probe plus a 1-texel border, RGBA16F, storing irradiance / pi (the
    same convention as the sky SH, so diffuse = albedo x value)
  - distance: 14x14 texels plus border, RG16F, mean and mean squared distance to the nearest surface
  - probe data: a structured buffer of (relocation offset, state)
- **Trace** (`CSTrace`). Each probe casts 128 rays on a spherical Fibonacci set rotated randomly every frame. A hit
  is lit diffusely: the sun with a visibility ray, every local light with its shadow-map tile, emission, and *last
  frame's probes* sampled at the hit, which makes bounces accumulate over frames (infinite bounces). Misses see the
  analytic sky (the same function the path tracer uses). Back-face hits store no light and a negative distance.
- **Blend** (`CSBlendIrradiance`, `CSBlendDistance`). One group per probe; the probe's rays are loaded into shared
  memory once, each texel averages them with a cosine (irradiance) or cosine^50 (distance) weight, blends with
  its previous value (hysteresis 0.97) and the group fills the octahedral border so bilinear lookups wrap.
  Changes larger than 25% of a texel's brightness drop the hysteresis to 0.75, so a moved sun converges fast while
  noise still averages out. Distances only change when geometry or probes move, so each probe blends them every
  other frame.
- **Relocation and classification** (`CSUpdateProbes`). A probe whose rays see more than 25% back faces is inside
  geometry: it steps through the nearest wall, and stays off while it is still inside. A probe that is not inside
  is pushed away from surfaces closer than 20% of the spacing. Offsets stay within 45% of the spacing, so the grid
  lookup still finds the probe. Probes with no surface within a cell diagonal are switched off: no surface ever
  samples them.
- **Sampling** (`SampleDdgiIrradiance`). The eight probes around a point, each weighted by:
  - trilinear position
  - wrap shading: probes behind the surface count less, but never zero
  - Chebyshev visibility from the distance moments, so a probe on the other side of a wall does not light it
  - a crush of tiny weights, so far probes do not tint the result

  The lookup point is offset along the normal (0.1 x spacing) and toward the viewer (0.2 x spacing) to avoid
  self-shadowing from the probes' own depth.
- **Where it is used.** `EvaluateIndirectLighting` (`Lighting/SurfaceLighting.hlsli`) takes diffuse irradiance from
  the probes instead of the sky SH, so every lit pass gets it: deferred lighting, transparents, reflection-probe
  captures and ray-traced reflection hits. The sky's light reaches surfaces only through the probes now, occluded by
  the scene. GTAO/RTAO still multiply it for the small scale.
- **Reflection probes** recapture when the volume restarts and once more 120 frames later, when it has converged
  (the volume's revision is part of their scene key).

### Screen-space GI, the fallback (`screenspace/ScreenSpaceReflections` in GlobalIllumination mode)

Without ray tracing, SSGI adds one bounce from what is on screen over the sky's light:

- The SSR passes in a diffuse mode: cosine-distributed rays at half resolution through the Hi-Z, radiance from the
  previous lit frame, resolve with ray reuse weighted by the Lambert lobe over each ray's pdf.
- The result (average radiance of the rays that hit, and the share that hit) is denoised like RT AO
  (`RayTracingDenoiser`, which needs no ray tracing): SSR's clipped temporal filter left one-ray diffuse noise.
- Deferred lighting blends it over the sky SH by that share: where the rays found geometry on screen it replaces
  the sky; where they left the screen the sky remains.

### Editor

- **Render Settings > Global Illumination:** on/off, probe grid and count, probe spacing, rays per probe,
  hysteresis, probe relocation, and the SSGI fallback toggle.
- **View mode Global Illumination** (Lighting group): the diffuse irradiance alone, as a white surface would show
  it.
- **Viewport > Show > GI Probes:** a sphere per probe, shaded by its irradiance in each direction; inactive probes
  are dark red.

## Decisions, alternatives, and who uses what

| Area | Chosen | Alternatives | Why |
|---|---|---|---|
| Dynamic diffuse GI | DDGI probe volume updated with ray queries | Lumen-style surface cache; voxel cone tracing; screen-space only | Leak-resistant through the visibility term, cheap to sample everywhere (transparents, captures, ray hits), and a direct fit for inline ray queries; RTXGI, Frostbite and many RT titles use it. |
| Probe layout | One volume fitted to the scene bounds | Camera-centered cascades; scrolling volumes | Sponza fits in one volume; cascades matter for open worlds. |
| Bounces | Hits sample last frame's probes | Multi-bounce path tracing per probe ray | Infinite bounces for the cost of one probe lookup per ray. |
| Irradiance format | RGBA16F, linear | R10G10B10A2 with a 1/5 gamma (RTXGI) | Simpler, and the memory is small at 4,400 probes. |
| Convergence | Hysteresis 0.97, 0.75 on large changes | Fixed hysteresis | Smooth noise and a fast response when the sun moves. |
| Distance blend | Half the probes per frame | Every probe every frame | Halves its cost (0.76 -> 0.39 ms); distances only change with geometry. |
| Non-RT fallback | SSGI over the sky SH | DDGI probes updated from raster cube captures; sky only | Reuses the SSR passes and the denoiser; raster probe captures would need 6 renders per probe. |
| SSGI with DDGI | Off | SSGI on top for small-scale detail | Both would count the same bounce; GTAO/RTAO already add the small-scale occlusion. |

## Deviations from the roadmap

- **SSGI is only the fallback**, not a detail layer on top of the probes (see the table).
- **The sky lights surfaces only through the probes** when DDGI runs.
  This is the point of the phase (covered areas stop receiving unoccluded sky), but it also means
  *Sky Lighting > Diffuse intensity* now scales the sky as the probes see it, not a separate term.
- **The irradiance-only and probe views** are a view mode and a show flag; there is no separate "compare against
  the path tracer" UI. The comparison below used `--screenshot` with manual exposure.

## Verification (RTX 4060 Laptop)

All numbers at 1920x991, 100% screen percentage, Release.

- **Builds:** `/W4` Release without warnings; Debug compiled without warnings but was not relinked, because a
  running editor held the Debug executable.
- **GPU-based validation**, with ray tracing (DDGI, every RT effect) and with `--no-ray-tracing` (SSGI): no messages.
- **GPU time:**

  | Pass | ms |
  |---|---|
  | DDGI Trace (4,400 probes x 128 rays) | 0.92 |
  | DDGI Blend Irradiance | 0.23 |
  | DDGI Blend Distance (half the probes) | 0.39 |
  | DDGI Update Probes | 0.04 |
  | **DDGI total** | **1.58** |
  | SSGI (trace 0.41, resolve 0.32, denoise 1.28), fallback only | 2.0 |

  The whole frame is 11.3 ms with every ray-traced effect and DDGI, and 6.3 ms without ray tracing (SSGI on).
- **Against the path tracer** (manual exposure, 1024 samples for the reference; mean pixel value and RMS error over
  the image, of 255):

  | View | No GI | SSGI | DDGI | Path tracer |
  |---|---|---|---|---|
  | Default camera | 130.9 (RMS 59.7) | 126.0 (56.7) | 85.5 (18.2) | 87.3 |
  | Into the north arcade | 199.1 (RMS 47.2) | 198.1 (48.0) | 172.2 (22.2) | 168.1 |

  Without GI the image is far too bright where the sky SH lights covered areas; with DDGI the brightness matches the
  reference within 2-3% and the remaining error is mostly noise and specular detail. SSGI adds bounce color but
  cannot remove the sky light where its rays leave the screen.
- **Light leaks:** in the Global Illumination view the upper galleries and the vaults behind the arches are dark,
  and the end archway glows from bounce light; no light bleeds through the outer walls. Checked visually only.
- **Probes:** the GI Probes view shows the 4,400 probes tinted by their surroundings (green near the green curtains,
  warm toward the lit end of the atrium).
- **Not verified:**
  - **Sun-move convergence was not measured.** The blend rules give about 11 frames to reach 95% of a large change
    (hysteresis 0.75) plus about 50 more for the last few percent (0.97), so about 0.7 s at the measured 88 frames
    per second; bounces need a few more frames each.
  - The editor UI (the Global Illumination category, the GI Probes menu item) was built, not clicked through. The
    probe view was checked by defaulting the flag on for one capture.
  - Which probes are switched off was not inspected; none showed up red in the probe view of the atrium.
