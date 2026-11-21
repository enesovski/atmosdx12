# Phase 5: image quality foundation

**Status:** ✅ implemented.

**Goal:** temporal data and a proper HDR pipeline:

- motion vectors and TAA, so later effects (SSR, ray-traced effects, GI) can accumulate over frames
- exposure, bloom and a display transform worth judging those effects by
- the material-quality and iteration tools the next phases lean on

**Done when (from the roadmap):**

- A slow camera move through Sponza has no shimmering on edges or specular highlights.
- Exposure adapts between the sunlit atrium and the dark arcades.
- Bloom and tonemapping hold up on the sun and bright lights.

## Frame after Phase 5

```text
... Shadows, Depth Prepass ...
GBuffer            + Velocity (RG16F, UV motion from previous transforms and the previous camera)
Light Clustering, Deferred Lighting, Sky, Transparent     render resolution, jittered
Temporal AA        Scene Color + Depth + Velocity + History -> History (output resolution)
Exposure Histogram 256 log2-luminance bins of the TAA output
Exposure Adapt     brighter-half average -> adapted exposure (persistent state buffer)
Bloom Down 0-5     13-tap downsamples (Karis average on the first)
Bloom Up 4-0       3x3 tent upsamples adding each level back
Tonemap            bloom, exposure, white balance, contrast/saturation, AgX/ACES, sRGB + dither
[Capture]          screenshot readback / A-B copy (before editor overlays)
Wireframe, Selection Outline                              output resolution, unjittered camera
```

## What was built

### Jitter and motion vectors

- **Jitter.** `SceneRenderer::Prepare` jitters the projection by a Halton(2, 3) sub-pixel offset, 8 samples as in
  Unreal. Depth, the GBuffer and lighting use the jittered matrices. `ViewConstants` also carries the unjittered
  and previous unjittered view-projection, the jitter, and a texture mip bias of `log2(render / output) - 1`.
- **Motion vectors.**
  - `GpuScene` keeps each instance's previous world matrix, keyed by entity and instance ordinal, in `DrawData`.
  - The GBuffer writes UV motion from the unjittered current and previous positions.
  - Sky pixels have no geometry, so TAA reprojects them from depth instead (homogeneous, so depth 0, at infinity,
    works).
- **Camera cuts.** A move of more than 2 m or a turn of more than 30° in one frame counts as a cut. It discards
  the TAA history and the previous transforms.

### TAA with upsampling (`postprocess/TemporalAA`, `Passes/TemporalAA.hlsl`)

- **History:** two RGBA16F textures at the output resolution, used in turn.
- **Current frame:** a 3x3 neighborhood of jittered samples, weighted by distance to the output pixel (a Gaussian
  fit of Blackman-Harris). This is what makes upsampling work.
- **Reprojection:** the motion of the closest-depth sample in the neighborhood, so edges carry their own motion.
- **History fetch:** 5-tap Catmull-Rom, so the history does not blur a little more every frame.
- **Ghosting:** variance clipping in YCoCg (mean ± 1.25σ), clipping toward the center rather than clamping.
- **Blending:** done in a reversible tonemapped space (c / (1 + luma)), so fireflies do not flicker. The current
  frame's weight grows with motion and with how close its nearest sample is.
- **Screen percentage:** the viewport toolbar's 50–100% sets the internal resolution, and TAA upsamples to the
  panel size. With TAA off, the tonemapper samples bilinearly.

### HDR post

- **Auto exposure** (`postprocess/AutoExposure`):
  - a 256-bin histogram of log2 luminance (-12 to +12 EV)
  - the average between the 50th and 95th percentiles: the brighter half, so large shadowed areas do not blow
    out lit surfaces
  - adaptation with separate up and down speeds, clamped to the min/max EV
  - the exposure (`0.18 / average * 2^compensation`) stays on the GPU in a persistent buffer
  - manual mode writes `2^compensation`
- **Bloom** (`postprocess/Bloom`): Jimenez's (Call of Duty) physically based bloom.
  - No threshold; up to 6 half-size levels.
  - Upsamples are additive. The tonemapper mixes in the average of the levels with a 0.15 default intensity.
- **Tonemapping** (`postprocess/TonemapPass`, `PostProcess/ColorGrading.hlsli`):
  - **Display transforms:** AgX (Blender's), AgX Punchy (Blender's look, the default) and ACES (Hill's fit).
  - **White balance:** Bradford von Kries adaptation from the CIE daylight / Planckian locus, computed on the CPU.
    Includes a tint.
  - **Grading:** contrast in log space around middle grey, and saturation.
  - **Output:** interleaved-gradient-noise dither before 8-bit output.
- **View modes:** Motion Vectors (direction as hue, speed as brightness) and Exposure (a luminance heat map in
  stops around middle grey).

### Material quality

- **Specular anti-aliasing** (Tokuyoshi & Kaplanyan 2019). In the GBuffer, roughness widens with the screen-space
  variance of the shading normal.
- **Multiple-scattering GGX energy compensation** (Fdez-Agüera 2019, as in Filament). It adds back the energy
  single-scattering GGX loses, using the existing split-sum LUT (E = A + B). Applied to direct and IBL specular.
- **MikkTSpace tangents** for glTF primitives without them. They match the tangent space Blender, Substance and
  Unreal bake normal maps against. Model cache format 2.
- **BC7 color textures,** compressed with DirectXTex's DirectCompute encoder on a D3D11 device owned by the cooker.
  The encoder shaders are compiled with FXC from CMake. If no D3D11 device is available, color falls back to
  BC1/BC3. Texture cache `tex-v3`.

### Iteration tools

- **Shader hot reload.**
  - The editor compiles shaders straight from `engine/shaders/`.
  - Every half second it checks the folder for newer files, then rebuilds the `SceneRenderer`, which recompiles
    every PSO.
  - A compile error is logged and the previous shaders keep running.
  - Render > Reload Shaders (Ctrl+Shift+R) does it by hand; Preferences > Files can turn the automatic reload off.
- **Screenshots** (F12, Render > Screenshot, or the viewport's camera button).
  - The tonemapped image is copied into a readback buffer, without editor overlays.
  - It is written to `Saved/Screenshots/<scene>_<date>_<time>.png`.
- **A/B comparison.** The viewport's Compare menu captures frame A as a GPU copy. A draggable split shows A on the
  left and the live image (B) on the right.

## Verification (RTX 4060 Laptop)

- **Builds:** `/W4` Debug and Release have no warnings.
- **GPU validation:** a run logged no `D3D12:` messages apart from a readback `Map` range error, which was fixed.
  The validation run was not repeated after that fix.
- **On screen:**
  - **TAA** at 100% and at 50% screen percentage (the 50% image rebuilds thin ropes, bars and patterns cleanly).
  - **Auto exposure:** before and after a live metering change through hot reload.
  - **Bloom, AgX Punchy, F12 screenshots.**
  - **Frame graph:** checked with `--dump-frame`.
- **Shader hot reload:** editing `AutoExposure.hlsl` while the editor ran logged "Shaders reloaded" and changed
  the image.
- **Not verified:**
  - TAA ghosting and stability during camera motion (needs real mouse input)
  - the Motion Vectors and Exposure view modes on screen
  - the A/B split
  - GPU cost of the post chain in isolation: timings were taken while another editor instance shared the GPU

## Deviations from the roadmap

- **FSR 2/3 is not integrated.** The "upscaling hook" is TAA upsampling (TAAU) behind the screen percentage. FSR
  needs the same inputs (color, depth, motion, jitter) and would replace the `TemporalAA` pass; it is left out
  because it needs the FidelityFX SDK.
- **Color grading** is analytic in the tonemap shader (white balance, contrast, saturation) rather than a baked
  LUT. A LUT only pays off once grading gets expensive (curves, lift/gamma/gain); the pass is the place to add it.
- **Exposure moved** from `SceneEnvironment` (a linear multiplier) into `RenderSettings`, as EV compensation.
  Older scenes are migrated as `log2(exposure)`.
- **Shader hot reload** rebuilds the whole `SceneRenderer` instead of swapping only the affected PSOs. It is
  simpler, and a second of recompiling is fine for iteration, but it resets the TAA history, exposure and sky
  capture.

## Decisions, alternatives, and who uses what

| Area | Chosen | Alternatives | Why |
|---|---|---|---|
| Anti-aliasing | TAA with upsampling (Karis 2014; Unreal TAAU) | FXAA/SMAA (spatial); MSAA (no deferred) | Temporal accumulation is the foundation of SSR, RT denoising and GI; spatial AA cannot fix sub-pixel shimmer. |
| Jitter | Halton(2, 3), 8 samples | 16 samples; R2 sequence | Unreal's default; low discrepancy at small counts. |
| History rejection | YCoCg variance clipping | Min/max clamp; depth or velocity rejection | Least ghosting for the cost (Salvi 2016, Playdead). |
| Motion vectors | GBuffer output from previous transforms + camera | Depth-only camera reprojection | Moving objects (gizmo drags, future animation) need their own motion. |
| Auto exposure | Histogram, percentile average, adaptive | Average of a downsampled luminance mip | Robust against the sky and small bright lights (Unreal). |
| Bloom | Threshold-free down/up chain (Jimenez 2014) | Threshold + Gaussian | Energy-conserving; no hard cutoff artifacts. |
| Tonemapper | AgX Punchy (default), AgX, ACES | Reinhard; Uncharted 2; Tony McMapface | AgX keeps hue in saturated highlights (Blender 4); ACES is Unreal's and Unity's look. |
| Texture format | BC7 on the GPU (color), BC5 normals, BC1 data | BC1/BC3 everywhere; ASTC | Much better gradients and alpha; GPU encoding keeps cooking fast. |
| Shader reload | Folder watch + full renderer rebuild | Per-PSO dependency tracking (Unreal) | Simple and correct; per-PSO swapping can come with an offline shader cache. |
