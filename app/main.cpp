#include "EditorApp.h"

#include "core/Log.h"

#include <cstdlib>
#include <exception>
#include <string_view>

namespace
{
    // --scene <file>     .json scene or a single .gltf/.glb (default: the last scene, then scenes/sponza.json)
    // --dump-frame       log the first frame's render graph and culling stats
    // --gpu-validation   D3D12 GPU-based validation (slow)
    // --spawn-lights N   add N random point lights to the scene
    // --screenshot file  render until streaming and probe captures settle, save a PNG, exit
    // --view mode        start in a view mode, e.g. "Reflections" or "Ambient Occlusion"
    // --camera x,y,z,yaw,pitch   start camera (meters, degrees)
    atmos::editor::EditorOptions ParseCommandLine(int argc, char* argv[])
    {
        atmos::editor::EditorOptions options;

        for (int i = 1; i < argc; ++i)
        {
            const std::string_view argument = argv[i];

            if (argument == "--gpu-validation")
                options.device.enableGpuValidation = true;
            else if (argument == "--dump-frame")
                options.dumpFrame = true;
            else if (argument == "--scene" && i + 1 < argc)
                options.scenePath = argv[++i];
            else if (argument == "--spawn-lights" && i + 1 < argc)
                options.spawnLights = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
            else if (argument == "--screenshot" && i + 1 < argc)
                options.screenshotPath = argv[++i];
            else if (argument == "--view" && i + 1 < argc)
                options.viewMode = argv[++i];
            else if (argument == "--camera" && i + 1 < argc)
            {
                atmos::SceneCamera camera;
                float* values[] = { &camera.position.x, &camera.position.y, &camera.position.z, &camera.yawDegrees,
                                    &camera.pitchDegrees };
                const char* cursor = argv[++i];

                for (float* value : values)
                {
                    char* end = nullptr;
                    *value = std::strtof(cursor, &end);
                    cursor = *end == ',' ? end + 1 : end;
                }

                options.camera = camera;
            }
            else
                atmos::log::Warning("Unknown argument: {}", argument);
        }

        return options;
    }
}

int main(int argc, char* argv[])
{
    // Crisp UI on high-DPI monitors: the editor scales its fonts per monitor instead of being stretched.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    try
    {
        atmos::editor::EditorApp app(GetModuleHandleW(nullptr), ParseCommandLine(argc, argv));
        return app.Run();
    }
    catch (const std::exception& e)
    {
        atmos::log::Error("{}", e.what());
        return 1;
    }
}
