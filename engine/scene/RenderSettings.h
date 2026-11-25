#pragma once

#include <cstdint>

namespace atmos
{
    // Mirrors the DebugView values in shaders/Lighting/LightingCommon.hlsli.
    enum class DebugView : uint32_t
    {
        Lit,
        LightingOnly,  // grey albedo, normal maps kept
        BaseColor,
        Normals,
        Roughness,
        Metallic,
        AmbientOcclusion,  // min(material AO, GTAO)
        ShadowCascades,
        LightComplexity,
        MotionVectors,
        Exposure,      // luminance heat map after exposure, in stops around middle grey
        DirectLighting,    // sun and local lights only
        IndirectLighting,  // ambient and reflections only
        Reflections,       // reflected radiance (SSR over probes over sky), before the BRDF scale
        PathTracing,       // the progressive reference path tracer instead of the raster frame
        RayTracedShadows,  // the denoised RT sun visibility (the mask also holds three local lights)
        RayTracingInstances,  // primary rays through the TLAS, colored by instance (checks the RT scene)
        GlobalIllumination,   // diffuse irradiance from DDGI (or the sky / SSGI fallback), as on a white surface
        Count,
    };

    // Mirrors the ShadowFilter values in shaders/Lighting/Shadows.hlsli.
    enum class ShadowFilter : uint32_t
    {
        Hard,
        Pcf3x3,
    };

    enum class AntiAliasing : uint32_t
    {
        None,
        Temporal,  // TAA; also upsamples when the screen percentage is below 100
    };

    enum class ExposureMode : uint32_t
    {
        Manual,  // 2^compensation
        Auto,    // histogram auto exposure toward middle grey, plus compensation
    };

    // Mirrors the Tonemapper values in shaders/PostProcess/ColorGrading.hlsli.
    enum class Tonemapper : uint32_t
    {
        AgX,        // Blender's base look: soft and hue-stable, low contrast
        AgXPunchy,  // AgX with Blender's Punchy look: more contrast and saturation
        Aces,       // the classic filmic curve
    };

    // Renderer quality switches, saved with the scene. Plain data, so the scene stays graphics-free.
    struct RenderSettings
    {
        // Viewport state, not saved.
        DebugView debugView = DebugView::Lit;
        float screenPercentage = 100.0f;    // internal resolution; TAA upsamples to the output size

        // Anti-aliasing
        AntiAliasing antiAliasing = AntiAliasing::Temporal;

        // Sun shadows
        bool sunShadows = true;
        float shadowDistance = 60.0f;       // meters covered by the cascades
        float cascadeSplitLambda = 0.75f;   // 0 linear, 1 logarithmic
        uint32_t cascadeResolution = 2048;
        ShadowFilter shadowFilter = ShadowFilter::Pcf3x3;
        float shadowNormalOffset = 1.5f;    // in shadow-map texels

        // Local light shadows
        bool localShadows = true;
        uint32_t maxShadowedLights = 8;     // nearest to the camera win atlas tiles

        // Sky lighting
        bool imageBasedLighting = true;
        float ambientIntensity = 1.0f;      // sky diffuse
        float reflectionIntensity = 1.0f;   // sky specular

        // Ambient occlusion (GTAO)
        bool ambientOcclusion = true;
        float aoRadius = 1.0f;              // meters
        float aoPower = 2.0f;               // visibility exponent; higher is darker
        bool specularOcclusion = true;      // reflections occluded by the bent-normal visibility cone

        // Screen-space reflections
        bool screenSpaceReflections = true;
        float ssrMaxRoughness = 1.0f;       // rougher surfaces use probes and sky only (Sponza's floor is ~0.9)
        float ssrThickness = 0.25f;         // meters behind a surface that still count as a hit

        // Reflection probes
        bool reflectionProbes = true;

        // Contact shadows
        bool contactShadows = true;
        float contactShadowLength = 0.3f;   // meters marched toward the light

        // Ray tracing (needs DXR 1.1; otherwise the raster technique runs)
        bool rayTracedShadows = true;           // sun and three local lights; replaces cascades and atlas tiles
        bool rayTracedAmbientOcclusion = true;  // replaces GTAO
        bool rayTracedReflections = true;       // replaces the SSR trace
        float rtReflectionMaxRoughness = 0.6f;  // rougher surfaces use probes and sky (one ray there is just noise)
        bool rtDenoiser = true;                 // off shows the raw one-ray-per-pixel signal

        // Global illumination
        bool globalIllumination = true;         // DDGI probes with ray tracing; SSGI (if on) and the sky without
        float giProbeSpacing = 1.25f;           // meters between probes
        uint32_t giRaysPerProbe = 160;          // 32 of them only place and classify probes
        float giHysteresis = 0.97f;             // share of the old probe value kept each frame
        bool giProbeRelocation = true;          // move probes out of walls and switch off useless ones
        bool screenSpaceGlobalIllumination = true;  // the fallback without ray tracing

        // Path tracer (the Path Tracing view mode)
        uint32_t pathTracerMaxBounces = 8;
        uint32_t pathTracerMaxSamples = 4096;   // accumulation stops here

        // Material quality
        bool specularAntiAliasing = true;   // roughness from normal variance (Tokuyoshi & Kaplanyan)
        bool multiScatterSpecular = true;   // GGX energy compensation (Fdez-Agüera / Filament)

        // Exposure
        ExposureMode exposureMode = ExposureMode::Auto;
        float exposureCompensation = 0.0f;  // stops
        float autoExposureMinEV = -6.0f;    // log2 of the darkest/brightest average luminance adapted to
        float autoExposureMaxEV = 6.0f;
        float exposureSpeedUp = 3.0f;       // adaptation rate toward brighter / darker scenes
        float exposureSpeedDown = 1.5f;

        // Bloom
        bool bloom = true;
        float bloomIntensity = 0.15f;       // share of the blurred image mixed in

        // Tonemapping and color grading
        Tonemapper tonemapper = Tonemapper::AgXPunchy;
        float whiteBalanceKelvin = 6500.0f; // the light color that renders as white
        float whiteBalanceTint = 0.0f;      // green (-) to magenta (+)
        float saturation = 1.0f;
        float contrast = 1.0f;
    };
}
