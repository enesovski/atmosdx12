#include "EditorApp.h"
#include "ProjectPaths.h"

#include "core/Log.h"
#include "core/StringUtils.h"

#include <cstdlib>
#include <fstream>
#include <memory>
#include <exception>
#include <string>
#include <string_view>

namespace
{
    // Every log line also goes to Saved/Logs/AtmosDX12.log (rewritten each run): Release builds have no
    // console window, so this is where startup messages and errors end up.
    std::shared_ptr<std::ofstream> StartLogFile()
    {
        const std::filesystem::path directory = atmos::editor::ProjectPaths::Find().root / "Saved" / "Logs";
        std::error_code error;
        std::filesystem::create_directories(directory, error);

        auto file = std::make_shared<std::ofstream>(directory / "AtmosDX12.log", std::ios::trunc);

        if (*file)
        {
            atmos::log::AddSink([file](atmos::log::Level level, std::string_view message) {
                const char* prefix = level == atmos::log::Level::Error     ? "[error] "
                                     : level == atmos::log::Level::Warning ? "[warn]  "
                                                                           : "[info]  ";
                *file << prefix << message << '\n';
                file->flush();
            });
        }

        return file;
    }

    // --scene <file>     .json scene or a single .gltf/.glb (default: the last scene, then scenes/sponza.json)
    // --dump-frame       log the first frame's render graph and culling stats
    // --gpu-validation   D3D12 GPU-based validation (slow)
    // --spawn-lights N   add N random point lights to the scene
    // --screenshot file  render until streaming and probe captures settle, save a PNG, exit
    // --view mode        start in a view mode, e.g. "Reflections" or "Path Tracing"
    // --no-ray-tracing   behave as if the GPU had no DXR 1.1 (raster fallbacks)
    // --camera-path file play a JSON camera path once things settle, then exit
    // --capture-frames N with --camera-path: save every Nth frame to Saved/Captures/<path name>/
    // --spp N            path-tracer sample budget (Path Tracing screenshots wait for it)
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
            else if (argument == "--no-ray-tracing")
                options.device.disableRayTracing = true;
            else if (argument == "--camera-path" && i + 1 < argc)
                options.cameraPath = argv[++i];
            else if (argument == "--capture-frames" && i + 1 < argc)
                options.captureEvery = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
            else if (argument == "--spp" && i + 1 < argc)
                options.pathTracerSamples = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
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

    const std::shared_ptr<std::ofstream> logFile = StartLogFile();
    atmos::log::Info("AtmosDX12 {}", ATMOS_VERSION);

    try
    {
        atmos::editor::EditorApp app(GetModuleHandleW(nullptr), ParseCommandLine(argc, argv));
        return app.Run();
    }
    catch (const std::exception& e)
    {
        // Release builds have no console: show the error too (the log file has the details).
        atmos::log::Error("{}", e.what());
        const std::wstring message = atmos::ToWide(e.what()) + L"\n\nSee Saved/Logs/AtmosDX12.log for details.";
        MessageBoxW(nullptr, message.c_str(), L"AtmosDX12", MB_OK | MB_ICONERROR);
        return 1;
    }
}
