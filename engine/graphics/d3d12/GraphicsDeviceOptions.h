#pragma once

#include "core/Build.h"

namespace atmos
{
    struct GraphicsDeviceOptions
    {
        bool enableDebugLayer = IsDebugBuild;
        bool enableGpuValidation = false;   // Slow; implies the debug layer.
        bool enableDred = IsDebugBuild;     // Breadcrumbs + page faults on device removal.
        bool disableRayTracing = false;     // Behave as if the GPU had no DXR 1.1 (fallback testing).
    };
}
