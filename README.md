# AtmosDX12

**A real-time Direct3D 12 renderer with ray tracing, dynamic global illumination and a docked editor.**
C++20, D3D12, HLSL Shader Model 6.6.

![Sponza with ray-traced shadows, reflections and DDGI global illumination](docs/images/hero.jpg)

## What it is

AtmosDX12 is a render engine aimed at the scope of Unity's or Unreal's rendering layer, focused on image quality
in static scenes (Sponza is the reference). It runs inside its own docked editor, and every effect has a raster
fallback, so it also runs on GPUs without ray tracing.

**Features**

- **Ray tracing (DXR 1.1, inline ray queries):** soft shadows from the sun's disk and light bulbs, ray-traced
  ambient occlusion and reflections, each with a denoiser, plus a progressive **path tracer** as ground truth
- **Global illumination:** DDGI probe volume with infinite bounces and leak prevention; screen-space GI without RT
- **Deferred + clustered lighting:** cascaded and atlas shadow maps, image-based sky lighting, box reflection
  probes, GTAO, stochastic SSR, contact shadows
- **Image quality:** TAA with upsampling, auto exposure, physically based bloom, AgX/ACES tonemapping
- **Engine:** render graph with automatic barriers and pass culling, bindless SM 6.6 resources, vertex pulling,
  async asset streaming with BC7 texture cooking, shader hot reload
- **Editor:** dockable panels, hierarchy, inspector, gizmos, undo/redo, render settings, view modes, profiler

![The arcade lit only by light bouncing in from the atrium](docs/images/corridor.jpg)

## Showcase

**Real-time vs. reference.** The same view rendered by the raster fallback, by the real-time ray-traced frame with
DDGI, and by the path tracer. With GI the real-time frame lands within a few percent of the reference's brightness.

![Raster vs. ray tracing + DDGI vs. path tracer](docs/images/comparison.jpg)

| | |
|---|---|
| ![Upper gallery](docs/images/gallery.jpg) | ![Low sun through the arches](docs/images/curtains.jpg) |
| ![Diffuse global illumination alone](docs/images/global-illumination.jpg) | |

The last image is the *Global Illumination* view mode: the diffuse bounce light alone, with green and red bleeding
from the curtains. How the ray tracing works is explained in [docs/ray-tracing.md](docs/ray-tracing.md); the plan
and every design decision are in [ROADMAP.md](ROADMAP.md) and [ARCHITECTURE.md](ARCHITECTURE.md).

## Build and run

**Requirements:** Windows 10/11, Visual Studio 2022 (C++20), CMake 3.24+, a GPU with Shader Model 6.6 and resource
binding tier 3. Ray tracing needs DXR 1.1 (NVIDIA Turing+, AMD RDNA 2+, Intel Arc).

```bash
git clone --depth 1 --filter=blob:none --sparse https://github.com/KhronosGroup/glTF-Sample-Assets.git assets/glTF-Sample-Assets
git -C assets/glTF-Sample-Assets sparse-checkout set Models/Sponza
cmake -S . -B build -A x64
cmake --build build --config Release
./build/app/Release/AtmosDX12.exe
```

Use **Release** to judge image quality: Debug enables the D3D12 debug layer and unoptimized shaders, which runs
about 4x slower, and every temporal effect (TAA, denoisers, GI) accumulates per frame.

| Option | Effect |
|---|---|
| `--scene file` | Open a `.json` scene or a `.gltf`/`.glb` model (default: the last scene, then `scenes/sponza.json`) |
| `--no-ray-tracing` | Use the raster fallbacks, as on a GPU without DXR 1.1 |
| `--view "Path Tracing"` | Start in a view mode (any name from the view-mode menu) |
| `--screenshot file` | Render until settled, save a PNG and exit (with `--camera x,y,z,yaw,pitch`, `--spp N`) |
| `--camera-path file` | Play a camera path from `scenes/paths/`, log GPU times; `--capture-frames N` saves frames |
| `--gpu-validation`, `--dump-frame` | D3D12 GPU-based validation; log the first frame's render graph |

**In the editor:** RMB + WASD flies, Alt+LMB orbits, F focuses, W/E/R switch gizmos, Ctrl+S saves,
F11 toggles a fullscreen viewport. Help > Controls lists everything.
