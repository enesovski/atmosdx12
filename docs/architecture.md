# AtmosDX12 architecture

## Modules and dependencies

```text
app/ (AtmosDX12.exe)            main: command line, DPI awareness, log file, runs the EditorApp
                                (version 1.0.0; windowed in Release, console in Debug; built to build/bin/<config>)
   | links
editor/ (AtmosEditor.lib)       the only code that uses ImGui (docking) and ImGuizmo
   EditorApp                    frame loop: input, camera, panels, undo commit, render
   EditorContext                what panels read and edit: document, prefs, viewport/gizmo settings, requests
   SceneDocument, UndoStack,    the open scene, its file, selection and snapshot undo
   EditorSelection
   ImGuiLayer                   ImGui Win32 + D3D12 backends, fonts, theme; an IOverlayRenderer
   panels/                      Viewport, Hierarchy, Inspector, Render Settings, Content Browser, Console,
                                Profiler, Render Graph; Preferences window
   shell/                       main menu, toolbar, status bar
   style/                       EditorTheme (color tokens + metrics), EditorFonts, Icons
   widgets/                     PropertyGrid, section headers, icon buttons, search fields
   tools/                       CameraController (fly/orbit/pan/focus), Gizmo, Picking, FileDialogs
   | links
engine/ (AtmosEngine.lib)
   runtime/                     AssetManager (handles, async loading, GPU residency), RenderSceneBuilder
   graphics/                    Renderer, SceneRenderer, RenderScene, RenderView, GpuScene, Mesh, Material, Frustum
   graphics/lighting/           LightSetup (lights, shadow views, cascades), SkyLight (IBL), ReflectionProbes,
                                LightingTypes
   graphics/screenspace/        DepthPyramid (Hi-Z), AmbientOcclusion (GTAO), ScreenSpaceReflections
   graphics/gi/                 DdgiVolume (DDGI probes, ray-traced; phases/phase-8.md)
   graphics/raytracing/         RayTracingScene (BLAS/TLAS), RayTracedShadows, RayTracedAmbientOcclusion,
                                RayTracedReflections, RayTracingDenoiser, PathTracer (ray-tracing.md)
   graphics/rendergraph/        RenderGraph, TransientResourcePool
   graphics/passes/             DepthPrepass, ShadowPass, GBufferPass, LightClusteringPass, DeferredLightingPass,
                                SkyPass, TransparentPass, TonemapPass, EditorOverlayPass
                                (+ DepthPipelines shared by depth passes)
   graphics/d3d12/              Thin D3D12 layer: device, queues, heaps, textures, buffers, pipelines, commands
   assets/                      glTF import, model/texture cookers, asset cache -> CPU ModelData/TextureData
   scene/                       Scene, Entity, Transform, RenderSettings, SceneSerializer (JSON), Camera
   platform/                    Window, Input, Paths (Win32)
   core/                        Log, Assert, FrameTimer, ThreadPool, Handle, string helpers
   shaders/                     HLSL, compiled at runtime by DXC:
                                  Common.hlsli    view constants, samplers, fullscreen helpers
                                  Scene/          draw/material loading, vertex processing, GBuffer encoding
                                  Lighting/       BRDF, clusters, shadows, IBL, AO, contact shadows, reflection
                                                  probes, GGX sampling, SurfaceLighting (shared lighting)
                                  RayTracing/     ray queries, hit surfaces, hit lighting
                                  Sky/            analytic sky model
                                  Passes/         one entry-point file per pass
```

**Dependencies only point downward:**

- `runtime/` is the only module that knows both `scene/` and `graphics/`.
- `assets/` is CPU-only and thread-safe. It produces `ModelData`/`TextureData` and uses the CPU-only data headers
  `graphics/MeshData.h` and `graphics/MaterialData.h`.
- `scene/` holds asset *handles*, never GPU types. `RenderSettings` lives there as plain data because the scene
  file stores it.
- **The engine never includes ImGui.** The renderer knows the editor UI only as an `IOverlayRenderer`; editor
  visualization the renderer must draw (wireframe, selection outline) arrives as data in `RenderScene::overlays`.

**The editor talks to the engine through:**

- `Renderer`: `Render` (optionally into a viewport texture), `Resize`, `GetFrameStats` (per-pass GPU times,
  resources), `RequestFrameDump`, `RequestSkyLightRecapture`, `GetDevice`
- `Renderer::RequestReflectionProbeRecapture`
- `AssetManager`: `LoadModel`, `Update`, `GetModel`, `GetStats`
- `Scene` (including structural edits) and its serializer
- `RequestSceneAssets` and `BuildRenderScene`
- `Camera`, `Window`, `Input`, `log::AddSink`

## Ownership

```text
EditorApp
|-- ConsoleLog              first member, so it captures startup messages through a log sink
|-- ProjectPaths, EditorPrefs   project root, Saved/Editor/ (layout ini, prefs json)
|-- Input, Window, Camera, CameraController, FrameTimer
|-- SceneDocument           Scene + path + EditorSelection + UndoStack -> RenderScene (rebuilt every frame)
|-- Renderer
|   |-- GraphicsDevice      factory, adapter, device, graphics + copy queues, 3 DescriptorHeaps,
|   |                       DeferredReleaseQueue, bindless root signature, info queue
|   |-- SwapChain           back buffers as Textures
|   |-- FrameScheduler      per-slot allocators + frame fence; drives the release queue
|   |-- UploadAllocator     per-frame linear upload memory (constants)
|   |-- CommandContext      barrier batching, target binding, root binding, draws
|   |-- ShaderCompiler      DXC
|   |-- TransientResourcePool  transient textures and buffers reused across frames
|   |-- GpuProfiler         timestamps for the frame and every render-graph pass
|   `-- SceneRenderer       decides what is drawn
|       |-- GpuScene        per-frame DrawData + material buffers; per-view culled DrawLists
|       |-- LightSetup      GPU light list, camera + shadow views (cascades, atlas tiles)
|       |-- SkyLight        persistent sky cube, SH irradiance, prefiltered specular, BRDF LUT
|       |-- ReflectionProbes  probe cube array (16 x GGX mips), capture cube, slot and capture scheduling
|       |-- AmbientOcclusion, ScreenSpaceReflections   their history textures (and SSR's previous color)
|       |-- view and light FrameStructuredBuffers (per frame slot)
|       `-- passes          each owns its PipelineStates
|-- AssetManager            ThreadPool, UploadQueue (copy queue), models, textures, fallbacks
|-- ImGuiLayer              ImGui context, backends, font atlas
|-- EditorContext           references to the above + viewport, gizmo and request state
`-- panels                  the viewport panel owns the viewport texture; destroyed before the renderer
```

## Application frame

```text
messages -> resize -> console drain -> appearance (DPI/theme/font changes rebuild the atlas)
-> ImGuiLayer::BeginFrame
-> CameraController::Update        uses the viewport's hover state from the last frame
-> AssetManager::Update            integrate finished jobs, record uploads, mark ready, patch material textures
-> shortcuts -> menu, toolbar, status bar, dock space, panels   panels edit the scene and call MarkEdited
-> requests                        open/new/exit (through the unsaved-changes prompt), save, focus, layout
-> SceneDocument::CommitPendingEdit  once nothing is being dragged: one undo snapshot per finished edit
-> ImGuiLayer::EndFrame
-> BuildRenderScene + viewport state (view mode, wireframe, selected entities, outline color)
-> Renderer::Render(renderScene, view, imguiLayer, viewport texture)
```

## Editor (`editor/`)

- **Viewport.** The scene renders into a texture the viewport panel owns, sized to the panel (times the
  resolution scale). `Renderer::Render` imports it into the graph; the `Overlay` pass reads it while ImGui draws
  the whole window into the back buffer. F11 renders straight to the back buffer instead.
- **Editing and undo.** Panels change the `Scene` directly, so feedback is live, then call
  `SceneDocument::MarkEdited(label)`. When no widget or gizmo is active, the pending edit becomes one undo step: a
  snapshot of the whole scene and selection (scenes are small value types, so snapshots are cheap and correct for
  every kind of edit). Structural edits (`DestroyEntities`, `DuplicateEntity`, `SetParent`) keep entities
  parents-first and return id remaps, which the selection follows.
- **Selection and picking.** Light icons are picked in screen space; models by ray against their submesh bounds
  (whole-entity selection). `RenderScene::overlays.selectedEntities` drives the engine's selection outline.
- **Panels** derive from `Panel` (stable `###` window ids, close-to-hide) and draw from `EditorContext`. Actions
  that may need a prompt or a dialog go through `EditorContext::requests`; the app performs them after the UI.
- **Style.** `EditorTheme` maps color tokens and metrics onto `ImGuiStyle`; `EditorFonts` builds Segoe UI,
  Cascadia Mono and Segoe Fluent Icons at the monitor's DPI. Panels never use raw colors.
- **Persistence.** The dock layout is `Saved/Editor/Layout.ini`; preferences and recent scenes are
  `Saved/Editor/EditorPrefs.json`. Render settings and camera bookmarks are saved with the scene (format 2).

## Input

- **`Window`** turns Win32 messages into `Input` state:
  - keys
  - mouse buttons
  - wheel steps
  - raw mouse motion (`WM_INPUT`), which is unaccelerated and unaffected by screen edges or cursor clipping
- **`Input`** holds held state, plus once-per-press events (`ConsumeKeyPress`, `ConsumeMouseButtonPress`) and
  accumulated deltas, which the app consumes once per frame. Focus loss resets it.
- **`CameraController`** (editor) starts a drag (RMB fly, Alt+LMB orbit, MMB pan) only when the pointer is over
  the viewport image. While dragging, `Window::SetCursorLocked(true)` hides the cursor and pins it in place, and
  raw mouse deltas drive the camera. Keys and buttons come from ImGui's input state.
- **ImGui** sees every message first through `Window::SetMessageHandler`; the editor also intercepts `WM_CLOSE`
  to ask about unsaved changes.

## Asset pipeline

```text
worker thread                                   main thread (AssetManager::Update)          GPU
LoadCookedModel(path)                           create Mesh buffers and Materials            copy queue
  cached .amodel newer than source? read it      (textures -> fallback indices)              (UploadQueue)
  else ImportGltfModel, then write .amodel      request every material texture               fence -> Ready
LoadCookedTexture(path, kind)                   create Texture (all mips), record upload
  cached .dds newer than source? read it
  else WIC decode -> mips -> BC7 (GPU) / BC1 / BC5 -> write .dds
```

- **Handles.** `ModelHandle` is a typed index. `LoadModel` deduplicates by path, and textures are deduplicated by
  path + kind.
- **Fallbacks.** A white texture covers base color, occlusion, metal-roughness and emissive; a flat normal covers
  normal maps; a magenta cube replaces models that fail to load. Materials point at fallbacks until their textures
  are ready.
- **Cache.** `<exe>/AssetCache/` holds files named `<name>_<hash(path, cooker version)>.amodel` or `.dds`. Bump
  `FormatVersion` (models) or `CookerVersion` (textures) after changing a cooker.
- **Texture kinds.** Base color and emissive are sRGB BC7 (BC1/BC3 without a D3D11 device); metallic-roughness and occlusion are linear BC1;
  normal maps are BC5.

## Frame lifecycle (`Renderer::Render`)

1. `FrameScheduler::BeginFrame` waits for this frame slot's fence, frees release-queue entries the GPU has finished
   with, and opens the command list.
2. `UploadAllocator::BeginFrame` resets the slot's upload region. `CommandContext::Begin` binds the descriptor heap,
   then the root signature.
3. `ViewConstants` are bound once, for both graphics and compute, sized to the render target (the viewport
   texture or the back buffer). `GpuProfiler::BeginFrame` reads back this slot's previous timings.
4. `SceneRenderer::Prepare`:
   - `GpuScene::Update` writes a `DrawData` for every (instance, submesh) and a `MaterialGpuData` for every
     material into this slot's buffers. Nothing is culled here.
   - `LightSetup::Prepare` builds the GPU light list and the views: camera, 4 sun cascades, then one atlas tile per
     shadowed spot light and six per shadowed point light (nearest lights first).
   - `GpuScene::Cull` fills one `DrawList` per view (camera; each shadow view without transparents). Transparent
     camera draws are sorted back to front.
5. A `RenderGraph` is built: import the back buffer (and the viewport texture, if any),
   `SceneRenderer::AddPasses`, then an `Overlay` pass when an overlay is given. Each pass creates the transient
   outputs it owns and returns their handles.
6. `RenderGraph::Execute`:
   - culls unused passes
   - derives usage flags and takes transients from the `TransientResourcePool`
   - for each live pass: transitions, UAV barriers, binds targets, applies clears, runs the pass inside a
     PIX event and a `GpuProfiler` timestamp pair
   - leaves the back buffer in PRESENT
7. `GpuProfiler::EndFrame`, Submit, Present, `EndFrame` (signal the fence and rotate the slot), then the pool's `EndFrame`
   (evicts resources unused for 3 frames). Pass list, scene stats and GPU time are kept for `GetFrameStats()`.

```text
Sky Light *         compute     Sky Light Capture, Irradiance SH, Specular mips, BRDF LUT   only when the sun moves
Shadow Cascade 0-3  depth-write Sun Shadow Cascades (2048x2048 x 4 array, one slice per pass)
Shadow Atlas        depth-write Shadow Atlas (4096x4096, 512x512 tiles)
Light Clustering    compute     Cluster Light Counts / Indices (16x9x24 clusters)
Probe * (x6 faces)  mixed       one dirty reflection probe per frame: Probe View (rebinds ViewConstants),
                                Probe Depth/GBuffer/Lighting/Sky at 128x128, Face Copy; then Probe View
                                Restore, Probe Mip 1-7, Probe Prefilter Mip 0-5 into Reflection Probes
Depth Prepass       depth-write Scene Depth                                     4 PSOs: opaque/masked x culling
GBuffer             depth-read (EQUAL) -> GBuffer A/B/C, Scene Color (cleared, emissive written)
GTAO, Denoise, Temporal  compute  half resolution: AO + bent normal -> GTAO History        when AO is on
Hi-Z Mip 0-7        compute     closest/farthest depth pyramid (RG32F, 128-aligned)          when SSR is on
SSR Trace, Resolve, Temporal  compute  half-res rays, full-res reuse -> SSR History        when SSR is on
Deferred Lighting   compute     reads depth, GBuffer, shadows, clusters, IBL, probes, GTAO, SSR; adds to
                                Scene Color (UAV)
Sky                 depth-read  Scene Color (load)
Transparent         depth-read  Scene Color (alpha blend, forward, same lighting); culled when empty
SSR Color Copy      copy        Scene Color -> SSR Previous Color (lit views only)
Temporal AA         compute     Scene Color + Depth + Velocity + history -> history (output size)
Exposure Histogram  compute     256 log2-luminance bins          Exposure Adapt: persistent exposure buffer
Bloom Down/Up 0-5   compute     half-size chain, additive upsamples
Tonemap             read        TAA output, bloom, exposure -> Viewport or Back Buffer (passthrough for debug views)
Capture Copy / Screenshot       optional, before editor overlays
Wireframe           depth-read  Viewport (alpha-blended lines)                   editor overlay, when enabled
Selection Mask      color       Selection Mask (R8, selected draws, no depth)    editor overlay, when selected
Selection Outline   read        Selection Mask -> Viewport (edge detect)        editor overlay, when selected
Overlay             (optional)  reads Viewport; Back Buffer (clear)   ImGui
```

## Render graph (`graphics/rendergraph/`)

A pass is two callbacks:

```cpp
graph.AddPass(L"Sky",
    [&](RGBuilder& builder) {                 // setup: declare how resources are used
        builder.ReadDepth(depth);
        builder.WriteColor(sceneColor, LoadOp::Load);
    },
    [this, constants](RGContext& context) {   // execute: record commands
        context.commands.SetPipeline(pipeline_);
        context.commands.SetRootConstants(constants);
        context.commands.DrawFullscreenTriangle();
    });
```

- **Handles.** `RGTexture` is an index into this frame's graph. `RGContext::GetTexture(handle)` returns the real
  `Texture`, for example to read its bindless SRV index.
- **Accesses:**

  | Builder call | Resource state |
  |---|---|
  | `ReadTexture` | SRV in any stage |
  | `WriteColor(LoadOp)` | RENDER_TARGET |
  | `WriteDepth(LoadOp)` | DEPTH_WRITE |
  | `ReadDepth` | DEPTH_READ, with a read-only DSV |
  | `ReadWriteTexture(t, mip)` | UAV, one mip or all |
  | `ReadBuffer` / `ReadWriteBuffer` | SRV / UAV |
  | `BuildAccelerationStructure` / `ReadAccelerationStructure` | none: acceleration structures keep their own state; the graph orders the passes and adds a UAV barrier |

  Several reads of one resource in one pass combine into one state. `WriteDepth` takes an optional array slice, so
  each cascade is its own pass with its own clear. Consecutive UAV accesses get a UAV barrier.
- **Buffers.** `CreateBuffer`/`ImportBuffer` work like textures. Buffers decay to COMMON after each submit, so the
  graph treats them as COMMON on their first use in a frame.
- **Culling.** The graph walks the passes backwards.
  - A resource is *needed* if it is imported, or a later live pass reads it.
  - `LoadOp::Load` counts as a read.
  - A pass lives if it has side effects or writes something needed.
  - A full overwrite (`Clear`/`DontCare`) ends the need for earlier writers.
- **Transients** get their usage flags from how live passes access them. They are taken from the
  `TransientResourcePool`, matched by size, format, usage and clear values (buffers: size, stride, usage). Resize needs no code: next frame asks for the new size, and old
  textures age out.
- **Execution order** is declaration order. State tracking stays in `Texture` and `CommandContext`; the graph only
  decides *when* to transition. It flushes the pass's barriers before its execute callback, so passes that record
  through the native command list (the ImGui overlay) see their declared states.
- **Rebinding the view.** A pass with side effects may rebind `ViewConstants` (b1) for the passes after it;
  reflection-probe captures bracket their face passes this way, relying on declaration order.

## Geometry and materials

- **`Mesh`** has three static `Buffer`s:
  - positions: `float3`, raw view
  - attributes: normal + tangent + uv, 36 B, raw view
  - indices: `uint32`

  It also keeps a submesh table (index range + material index into the model's materials) and local bounds.
- **`Material`** holds `MaterialData`: glTF metallic-roughness factors, alpha mode and cutoff, double-sided, texture
  paths. It also holds the bindless SRV index of each of its 5 texture slots. Shaders see `MaterialGpuData`, 64 B.
- **Vertex pulling.** `Scene/SceneData.hlsli` reads vertices by `SV_VertexID` from `ByteAddressBuffer`s. Only the index buffer
  goes through the input assembler.
- **Per draw:** root constants `{ drawIndex, drawBufferIndex, materialBufferIndex, positionBufferIndex,
  attributeBufferIndex, viewBufferIndex, viewIndex }`. `DrawData { world, normalMatrix, materialIndex }`, the material
  table and the `ViewData` array are `StructuredBuffer`s in the frame slot's memory. The same mesh shaders render the
  camera and every shadow view; only `viewIndex` changes.
- **Material evaluation** (`Scene/MaterialSurface.hlsli`) is shared by the GBuffer and transparent passes: base
  color, BC5 normal map with Z rebuilt, metallic-roughness, occlusion, emissive. Back faces of double-sided
  materials flip their tangent frame.
- **Depth.** The prepass writes depth (masked buckets `clip` against base color alpha). The GBuffer tests `EQUAL`,
  read-only, with no alpha test. Both use one `precise` transform. Sky sits at z = 0 with `GREATER_EQUAL`, so it only
  covers cleared depth.

## Temporal and post-processing (`graphics/postprocess/`, phases/phase-5.md)

- **Resolutions.** Everything up to the transparent pass renders at the *render* size (the output times
  `screenPercentage`); TAA resolves to the *output* size, and the post chain and editor overlays run there.
- **Jitter.** `SceneRenderer::Prepare` offsets the projection by a Halton(2, 3) sample each frame and fills
  `ViewConstants` with the jittered matrices (they match depth), the unjittered and previous unjittered
  view-projections, the jitter, and a texture mip bias. A camera cut (2 m or 30 degrees in a frame) resets the
  history.
- **Motion vectors.** `GpuScene` keeps each instance's previous world matrix (`DrawData::previousWorld`); the
  GBuffer writes UV motion to `Velocity`. Sky pixels are reprojected from depth inside TAA.
- **TemporalAA** owns two history textures; **AutoExposure** owns the exposure state buffer (the tonemapper reads
  the multiplier from it, so exposure never round-trips through the CPU); **Bloom** is stateless; **TonemapPass**
  applies bloom, exposure, white balance, grading and AgX/ACES.
- **Hooks.** `SceneRenderer::AddPasses` takes a post-tonemap hook; the renderer uses it for screenshots and
  A/B copies, so captures exclude editor overlays.
- **Reload.** `Renderer::ReloadShaders` rebuilds the `SceneRenderer` (all PSOs); on a compile error the old one
  stays.

## Lighting (`graphics/lighting/`, `shaders/Lighting/`)

- **GBuffer** (`Scene/GBuffer.hlsli`):

  | Target | Format | Contents |
  |---|---|---|
  | A | RGBA8 sRGB | base color, ambient occlusion |
  | B | R10G10B10A2 | octahedral normal, shading model |
  | C | RGBA8 | metallic, roughness |
  | Scene Color | RGBA16F | emissive, then lighting is added |

- **BRDF:** GGX distribution, height-correlated Smith visibility, Schlick Fresnel, Lambert diffuse
  (`Lighting/BRDF.hlsli`). `Lighting/SurfaceLighting.hlsli` is the only lighting code, used by deferred lighting,
  transparents and probe captures:
  - `EvaluateDirectLighting`: sun + clustered local lights, shadow maps, optional contact shadows
  - `EvaluateIndirectLighting`: sky irradiance (along the GTAO bent normal, multi-bounce AO) and specular from
    SSR over probes over sky (specular occlusion on the probe/sky part)
  - `EvaluateLighting`: both, without screen-space inputs (transparents)
- **Units.** Sun intensity is illuminance; light intensity is luminous intensity with inverse-square falloff windowed
  to zero at `range`. The visible sun disk uses intensity / pi, so a lit white surface matches the sky's scale.
- **Clustered lights.** A 16x9 screen grid x 24 logarithmic depth slices (0.1-500 m). `LightClustering.hlsl` runs
  one group per cluster, tests every light's sphere against the cluster's view-space AABB, and stores up to 128
  indices per cluster.
- **Sun shadows.** 4 stable cascades (bounding sphere + texel snapping, practical split lambda), reverse-Z ortho,
  depth clip off so casters behind the near plane pancake. Normal offset in texels + negative raster depth bias,
  3x3 PCF with a comparison sampler (s4).
- **Local shadows.** One 4096x4096 atlas with 512x512 tiles; spot lights take one tile, point lights six (cube faces
  as 90-degree frusta). The shadowed lights nearest the camera get tiles first.
- **IBL** (`SkyLight`). When the sun direction changes, the sky is captured into a 64x64 cube, projected to SH9
  (pre-convolved for diffuse) and GGX-prefiltered into a 128x128 cube with 6 mips. A split-sum BRDF LUT is built once.
- **Screen-space lighting** (`graphics/screenspace/`, phases/phase-6.md):
  - **Hi-Z** (`DepthPyramid`): RG32F closest/farthest depth, 8 mips on a 128-aligned size, so mips halve exactly.
  - **GTAO** (`AmbientOcclusion`): half resolution, 2 slices x 6 steps per side, world-space bent normal; 4x4
    denoise and temporal history; deferred lighting upsamples it bilaterally. Applied as `min(material AO, GTAO)`.
  - **SSR** (`ScreenSpaceReflections`): GGX VNDF rays at half resolution traced through the Hi-Z, BRDF-weighted
    reuse of 4 rays per pixel, temporal history. Radiance is the last lit frame's scene color, reprojected with
    the camera it was rendered with.
  - **Contact shadows** (`Lighting/ContactShadows.hlsli`): a 12-step screen-space march toward the sun and
    shadow-casting local lights, inside deferred lighting.
- **Reflection probes** (`ReflectionProbes`): `ReflectionProbeComponent` entities with an axis-aligned box
  (influence + parallax). A dirty probe captures with the camera's own passes (one per frame, never while assets
  load): `LightingFlags::ProbeCapture` makes lighting loop over all lights, pick cascades by bounds and use only sky
  ambient. Faces go into a capture cube, then GGX prefiltering (filtered importance sampling) into a 16-probe cube
  array. Shading walks probes smallest first, box-projects the reflection vector and leaves the remaining weight
  to the sky.
- **`LightingConstants`** (b2, mirrored in `Lighting/LightingCommon.hlsli`) carry every index and parameter the
  lighting code needs, so the deferred and transparent passes bind the same block.
- **Debug views** (`RenderSettings::debugView`): base color, normals, roughness, metallic, AO (material x GTAO),
  shadow cascades and the light-count heat map are raw values the deferred pass writes and tonemapping passes
  through. Lighting Only, Direct Lighting, Indirect Lighting and Reflections are lit and go through exposure and
  the display transform.

## Ray tracing (`graphics/raytracing/`, `shaders/RayTracing/`, ray-tracing.md)

- **Optional.** `GraphicsDevice::SupportsRayTracing()` is true with DXR 1.1 (and without `--no-ray-tracing`). Only
  then does `SceneRenderer` create its `RayTracingPasses`; otherwise every effect runs its raster technique.
- **Inline ray queries** (`RayQuery`) in ordinary compute passes, reading the same bindless vertex, material and
  lighting data as the raster passes. No shader tables.
- **Scene.** `RayTracingScene` builds a BLAS per `Mesh` (one geometry per submesh, opaque unless masked or blended)
  the first frame it is drawn, compacts it a few frames later from the GPU-reported size, and builds the TLAS every
  frame from `GpuScene`'s instances. `InstanceID` is the instance's first draw, so a hit's draw is
  `InstanceID() + GeometryIndex()`; `GpuScene` writes a `RayGeometryData` per draw (buffer indices, index offset,
  flags) beside `DrawData`.
- **Effects** replace their raster counterparts when on: RT shadows (sun + three lights in one mask, read by
  deferred lighting instead of cascades and atlas tiles), RT AO (GTAO's output layout), RT reflections (filtered by
  SSR's resolve and temporal passes). Shadows and AO share `RayTracingDenoiser` (temporal + 3 a-trous passes).
- **Path tracer:** the `Path Tracing` view mode replaces the raster frame up to post-processing and accumulates one
  path per pixel per frame until the scene, camera or settings change.

## Global illumination (`graphics/gi/`, `Lighting/DDGI.hlsli`, phases/phase-8.md)

- **DDGI** (`DdgiVolume`, with ray tracing): a probe grid fitted to the scene's bounds. Every frame each probe
  traces rays (lit with last frame's probes, so bounces accumulate), and the results blend into octahedral
  irradiance and distance atlases. Probes inside walls step out or switch off. It runs right after the TLAS build,
  before probe captures, so everything lit later reads it through `LightingResources::ddgi` and the `ddgi*`
  fields of `LightingConstants`.
- **Sampling** in `EvaluateIndirectLighting`: eight probes weighted by position, facing and Chebyshev visibility
  replace the sky SH as diffuse irradiance, for deferred lighting, transparents, probe captures and RT hits.
- **SSGI** (fallback without ray tracing): `ScreenSpaceReflections` in `GlobalIllumination` mode traces cosine rays
  through the Hi-Z; `RayTracingDenoiser` filters it; deferred lighting blends it over the sky SH by the share of
  rays that hit.

## Binding model (bindless)

There is one root signature for every pipeline (`BindlessRootSignature.h`):

| Slot | Register | Contents |
|---|---|---|
| `RootConstants` | b0 | Up to 16 dwords per pass or draw, usually bindless indices |
| `ViewConstants` | b1 | `ViewConstants`, bound once per frame |
| `PassConstants` | b2 | Per-pass CBV for larger data (e.g. `LightingConstants`) |
| static samplers | s0–s4 | PointClamp, LinearClamp, LinearWrap, AnisotropicWrap, ShadowCompare (GREATER_EQUAL) |

## Resource lifetime

- **Destroyed textures and buffers** go to `GraphicsDevice::GetReleaseQueue()`. Their resource and descriptors are
  tagged with the frame-fence value of the current frame and freed once the GPU passes it. Destroying a resource
  mid-frame is safe.
- **Swap-chain resize** flushes and calls `ReleaseAll()`, because DXGI needs every back-buffer reference gone.
- **Static buffers** stay in COMMON. They rely on implicit promotion (copy dest, SRV, index buffer) and decay, so
  they need no barriers. Textures are tracked explicitly.
- **Per-frame data** (constants, `DrawData`, materials, views, lights) lives in memory owned by the current frame slot and is
  protected by the same fence wait as the command allocator.
- **Asset uploads** run on the copy queue (`UploadQueue`). The CPU waits for its fence before any frame references the
  resource, so the copy and graphics queues never touch one resource at the same time. Destinations rely on COMMON
  promotion and decay.

## Conventions

- **Coordinates:** left-handed, +Y up, camera yaw 0 looks along +Z. Front faces wind **clockwise**.
- **glTF import** mirrors Z on positions, normals, tangents and node matrices, negates the tangent W, and reverses
  winding. A mirror keeps the
  projected image the same, so glTF's counter-clockwise faces would otherwise stay counter-clockwise on screen.
- **Depth:** reverse-Z with an infinite far plane (near = 1, far = 0), `GREATER_EQUAL`, clear to 0.
- **Matrices** are row-major with row vectors on both sides (DXC `-Zpr`, `mul(v, M)`).
- **CPU/HLSL mirrors:** every CPU struct mirrored in HLSL is commented "Mirrors …" on both sides.
- **Errors:** `ThrowIfFailed` and exceptions for environment and API failures; `ATMOS_ASSERT` for bugs.
- **Debugging:** every D3D12 object has a debug name, and every graph pass gets a PIX/RenderDoc event.

## Design decisions

| Area | Chosen | Alternatives | Who uses what |
|---|---|---|---|
| Graphics API layer | D3D12 only, thin wrappers | Multi-API RHI | Unreal (RHI), Unity (GfxDevice), bgfx, The Forge are multi-API |
| Resource binding | Bindless SM 6.6, one root signature | Per-pass root signatures + descriptor tables | Doom Eternal and The Forge are bindless; Unreal 5 has it as an option |
| Shader compiler | DXC at runtime | FXC, Slang, offline compilation | Shipping engines compile offline (Unreal DDC, Unity variants); offline comes in Phase 10 |
| Command recording | `CommandContext` with tracked states | Hand-written barriers | MiniEngine (`CommandContext` + `GpuResource`) |
| Frame orchestration | Per-frame render graph, setup and execute lambdas | Unreal RDG parameter structs; retained graphs; Godot 4.3's command-level graph | Frostbite FrameGraph, Unity RenderGraph, Filament |
| Transient memory | Pooled committed textures | Placed + aliased resources | Frostbite, Unreal RDG, HDRP alias; v2 here (Phase 10) |
| Vertex input | Vertex pulling, separate position stream | Input-assembler layouts | Nanite and GPU-driven pipelines pull; Unreal splits positions out |
| Visibility | Depth prepass + `EQUAL` | No prepass; visibility buffer | HDRP, URP depth priming, Unreal `r.EarlyZPass`, Doom 2016 |
| Per-draw data | Per-frame `DrawData` structured buffer + root-constant index | CBV per draw; persistent GPU scene | Unreal GPUScene (Phase 10 here) |
| Culling | Brute-force CPU frustum test over a flat array | BVH/octree; GPU culling | Unreal brute-forces in parallel; Godot uses a BVH |
| Resource release | Fence-tagged deferred release queue | Flush before destroy; ref-counted RHI | Unreal defers RHI deletes until the GPU is done |
| Third-party code | CMake `FetchContent`, pinned | vcpkg, Conan, vendoring | Godot and Unreal vendor theirs |
| glTF | cgltf | fastgltf, tinygltf, Assimp | Filament gltfio, raylib |
| Depth | Reverse-Z, infinite far | Standard Z | Unreal, Unity, Frostbite |
| Matrices | Row vectors (`-Zpr`) | Column-major + transposes | Unreal, DirectXMath |
| Packaging | Static lib + exe | Engine DLLs | Unreal editor modules |
| Scene model | Plain entities + optional components | ECS (EnTT, DOTS, Bevy); actor/component graphs | Unreal actors, Unity GameObjects |
| Scene -> renderer | Rebuild `RenderScene` every frame | Persistent proxies with dirty tracking | Unreal `FScene` proxies |
| Asset pipeline | Cook on first use into a hashed cache | Explicit offline cook | Unreal cooking, Unity Library |
| Texture compression | BC7 color (DirectCompute on a cooker-owned D3D11 device), BC1 data, BC5 normals | BC1/BC3 color; Basis/KTX2 | BC7 is Unreal's high-quality default for color |
| Async loading | Thread pool (CPU) + copy queue (GPU), resources created on the main thread | Worker-thread resource creation; DirectStorage | Copy-queue streaming in Unreal and Unity |
| Materials | Per-frame material table + index per draw | Per-draw CBV; persistent material buffer | Unity SRP Batcher, Unreal persistent material data |
| Alpha modes | Pipeline buckets; alpha test only in the depth prepass | Dynamic branching; full PSO keys | Unreal/HDRP masked depth prepass |
| Editor UI | Dear ImGui (docking) in a separate `editor/` library, behind `IOverlayRenderer` | Qt; custom retained UI (Unreal Slate, Unity UI Toolkit) | Ubiquitous in engine tooling; the editor/runtime split follows Unreal and Unity |
| Viewport | Scene rendered into a panel-sized texture | Render behind the UI with a hole | Unity, Unreal, Godot |
| Undo | Whole-scene snapshots, one per finished edit | Command objects; transaction log (Unreal `FTransaction`) | Small scenes make snapshots trivially correct |
| Picking | CPU: light icons + ray vs submesh bounds | GPU id buffer (Unity, Unreal hit proxies) | Enough for whole-entity selection in Sponza |
| Lighting path | Deferred GBuffer + compute lighting | Forward+; visibility buffer | Unreal, HDRP, Frostbite are deferred; Doom 2016 is forward+ |
| Light culling | Clustered (froxels) in compute | Tiled 2D; per-object lists | HDRP, Doom 2016, Unreal (forward) |
| Sun shadows | 4 stable CSM, PCF | Virtual shadow maps; ray tracing | Unreal 5 VSM; Unity and HDRP CSM |
| Local shadows | One depth atlas, a tile per face | Cube-map arrays | HDRP and Unreal atlases |
| Ambient | Sky IBL: SH9 + prefiltered cube + BRDF LUT | Constant ambient; probes | Unity SH ambient, Unreal sky light |
| Ambient occlusion | GTAO, half resolution, bent normals, temporal | SSAO, HBAO+ | Unreal, XeGTAO, Call of Duty |
| Screen-space reflections | Stochastic SSR through a Hi-Z, ray reuse, temporal | Linear march; cone tracing | Frostbite, Unreal, FidelityFX SSSR |
| Local reflections | Box probes captured by the full renderer, blended smallest first | Baked probes; planar reflections | Unity realtime probes, HDRP, Unreal box captures |
| Contact shadows | Screen-space march in deferred lighting | Ray-traced shadows | Unreal, HDRP |
| Ray tracing API | DXR 1.1 inline ray queries in compute, optional at runtime | DXR 1.0 pipelines and shader tables | Lumen and most hybrid renderers trace shadows and AO inline |
| RT denoising | Own temporal + a-trous (shadows, AO); SSR's filters (reflections) | NVIDIA NRD; AMD FidelityFX denoisers | SVGF-style filters are common; Unreal and Frostbite ship their own |
| Reference renderer | Progressive path tracer in the viewport | Export to an offline renderer | Unreal's Path Tracer, Omniverse |
| Diffuse GI | DDGI probe volume, ray-traced, one volume fitted to the scene | Lumen surface cache; voxel cone tracing; baked lightmaps | RTXGI, Frostbite; Unreal 5 uses Lumen |
| GI without ray tracing | SSGI over the sky SH | Probes updated from raster captures | Unreal's SSGI, HDRP's SSGI |
| Transparency | Forward pass, back to front, shared lighting code | Order-independent transparency | Most engines, including Unreal and HDRP |
| Scene files | JSON, paths relative to the file | YAML (Unity), binary packages (Unreal), USD | |

## Known limits (intentional for now)

- TAA is the only upscaler (no FSR/DLSS yet); grading is analytic (no LUT); hot reload rebuilds the whole scene
  renderer, resetting TAA history, exposure and the sky capture.

- Shadow maps are re-rendered every frame (no static caching); soft penumbrae only with ray-traced shadows, which
  cover the sun and three local lights.
- Ray tracing: hit lighting tests every local light; blended materials are invisible to rays; the TLAS is rebuilt
  every frame; the path tracer has no MIS and no environment importance sampling.
- Without ray tracing, diffuse ambient is the sky's SH with SSGI over it; rays that leave the screen still see the
  sky. With ray tracing, DDGI uses one volume over the whole scene (no cascades), at most 16,384 probes.
- Reflection probes give specular only; they are axis-aligned, at most 16, captured without screen-space effects
  and sun-shadowed only inside the camera's cascades.
- SSR reflects only what is on screen and in the depth buffer; transparents get probes and sky but no SSR or GTAO.
- Transparents are sorted per draw, not per triangle; one blend mode (alpha), no refraction.
- At most 1,024 lights per frame and 128 per cluster; extra lights in a full cluster are dropped.
- Textures embedded in `.glb` buffers or data URIs are not loaded yet; they fall back to white.
- The asset cache lives next to each executable, so Debug and Release cook separately. Stale cache files are not
  cleaned up.
- No asset unloading or hot reload yet. Single-threaded command recording on one direct queue.
- `GpuScene` holds at most 16,384 draws and 4,096 materials per frame, and logs a warning beyond that.
- The render graph does not alias memory or reorder passes, and runs everything on the direct queue.
- Editor: multi-selection edits and moves only the primary entity; picking selects whole entities; no material
  thumbnails; panels cannot float as separate OS windows (no ImGui multi-viewport).
