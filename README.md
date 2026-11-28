# AtmosDX12

**Real-time Direct3D 12 renderer with ray tracing, dynamic global illumination and its own editor.**
C++20 · D3D12 · HLSL Shader Model 6.6 · v1.0

![Sponza with ray-traced shadows and reflections and DDGI global illumination](docs/images/hero.jpg)

## What it is

AtmosDX12 renders static scenes like Sponza with the techniques of a modern AAA renderer, inside a docked editor
modeled on Unity and Unreal. Every ray-traced effect has a raster fallback, so it also runs without DXR.

- **Ray tracing** (DXR 1.1 inline queries): soft shadows, ambient occlusion and reflections with denoisers, plus a
  progressive path tracer as ground truth
- **Global illumination:** DDGI probes with infinite bounces and leak-free visibility; screen-space GI as fallback
- **Lighting:** deferred + clustered lights, cascaded and atlas shadows, sky IBL, reflection probes, GTAO, SSR
- **Image:** TAA with upsampling, auto exposure, bloom, AgX/ACES tonemapping
- **Engine:** render graph with automatic barriers, bindless resources, async asset streaming, shader hot reload
- **Editor:** hierarchy, inspector, gizmos, undo/redo, render settings with quality presets, view modes, profiler

## Showcase

The same frame with the raster pipeline (left) and with ray tracing and DDGI (right): bounce light warms the
stone, covered areas stop glowing with sky light, and shadows soften with distance.

![Raster vs. ray tracing with global illumination](docs/images/comparison.jpg)

An arcade lit almost entirely by sunlight bouncing in from the courtyard:

![Arcade lit by bounce light](docs/images/corridor.jpg)

How the ray tracing works is explained in [docs/ray-tracing.md](docs/ray-tracing.md); the plan and every design
decision are in [docs/roadmap.md](docs/roadmap.md) and [docs/architecture.md](docs/architecture.md).

## Build and run

**Requirements:** Windows 10/11, Visual Studio 2022 or newer with C++, CMake 3.25+, and a GPU with Shader Model
6.6. Ray tracing needs DXR 1.1 (NVIDIA RTX, AMD RX 6000+, Intel Arc).

```bash
git clone --depth 1 --filter=blob:none --sparse https://github.com/KhronosGroup/glTF-Sample-Assets.git assets/glTF-Sample-Assets
git -C assets/glTF-Sample-Assets sparse-checkout set Models/Sponza

cmake --preset default
cmake --build --preset release
build/bin/Release/AtmosDX12.exe
```

The first launch cooks Sponza's textures (a minute or two); later launches load the cache. The Release build is a
normal windowed app and logs to `Saved/Logs/AtmosDX12.log`; `--preset debug` adds the D3D12 debug layer and a
console, and runs much slower.

**Controls:** hold the right mouse button and use WASD to fly, Alt + left drag to orbit, F to focus the selection,
W/E/R for the move, rotate and scale gizmos, Ctrl+S to save. Help > Controls lists everything.

<details>
<summary>Command-line options</summary>

| Option | Effect |
|---|---|
| `--scene file` | Open a `.json` scene or a `.gltf`/`.glb` model (default: the last scene, then `scenes/sponza.json`) |
| `--no-ray-tracing` | Use the raster fallbacks, as on a GPU without DXR 1.1 |
| `--view "Path Tracing"` | Start in a view mode (any name from the view-mode menu) |
| `--screenshot file` | Render until settled, save a PNG and exit (with `--camera x,y,z,yaw,pitch`, `--spp N`) |
| `--camera-path file` | Play a camera path from `scenes/paths/` and log GPU times; `--capture-frames N` saves frames |
| `--gpu-validation`, `--dump-frame` | D3D12 GPU-based validation; log the first frame's render graph |

</details>
