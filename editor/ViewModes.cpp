#include "ViewModes.h"

namespace atmos::editor
{
    namespace
    {
        constexpr ViewMode Modes[] = {
            { "Lit", "Lighting", DebugView::Lit },
            { "Lighting Only", "Lighting", DebugView::LightingOnly },
            { "Direct Lighting", "Lighting", DebugView::DirectLighting },
            { "Indirect Lighting", "Lighting", DebugView::IndirectLighting },
            { "Reflections", "Lighting", DebugView::Reflections },
            { "Global Illumination", "Lighting", DebugView::GlobalIllumination },
            { "Base Color", "Buffer Visualization", DebugView::BaseColor },
            { "World Normal", "Buffer Visualization", DebugView::Normals },
            { "Roughness", "Buffer Visualization", DebugView::Roughness },
            { "Metallic", "Buffer Visualization", DebugView::Metallic },
            { "Ambient Occlusion", "Buffer Visualization", DebugView::AmbientOcclusion },
            { "Motion Vectors", "Buffer Visualization", DebugView::MotionVectors },
            { "Shadow Cascades", "Lighting Debug", DebugView::ShadowCascades },
            { "Light Complexity", "Lighting Debug", DebugView::LightComplexity },
            { "Exposure", "Post Processing", DebugView::Exposure },
            { "Path Tracing", "Ray Tracing", DebugView::PathTracing },
            { "Ray-Traced Shadows", "Ray Tracing", DebugView::RayTracedShadows },
            { "Ray Tracing Instances", "Ray Tracing", DebugView::RayTracingInstances },
        };
    }

    std::span<const ViewMode> GetViewModes()
    {
        return Modes;
    }

    const ViewMode& GetViewMode(DebugView debugView)
    {
        for (const ViewMode& mode : Modes)
        {
            if (mode.debugView == debugView)
                return mode;
        }

        return Modes[0];
    }
}
