#pragma once

#include "scene/RenderSettings.h"

#include <span>

namespace atmos::editor
{
    // One entry of the viewport's view-mode menu; Alt+1..9 picks the Nth.
    struct ViewMode
    {
        const char* name;
        const char* group;  // menu section
        DebugView debugView;
    };

    std::span<const ViewMode> GetViewModes();
    const ViewMode& GetViewMode(DebugView debugView);
}
