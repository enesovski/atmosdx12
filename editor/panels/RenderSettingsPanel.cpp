#include "panels/RenderSettingsPanel.h"
#include "EditorContext.h"
#include "style/EditorTheme.h"
#include "widgets/PropertyGrid.h"
#include "widgets/Widgets.h"

#include "graphics/Renderer.h"

#include <string>

namespace atmos::editor
{
    namespace
    {
        using RS = RenderSettings;

        // One step of the quality ladder: shadows, ray tracing and GI together.
        struct QualityPreset
        {
            const char* name;
            const char* description;
            uint32_t cascadeResolution;
            ShadowFilter shadowFilter;
            float shadowDistance;
            uint32_t maxShadowedLights;
            bool rayTracedShadows;
            bool rayTracedAmbientOcclusion;
            bool rayTracedReflections;
            float giProbeSpacing;
            uint32_t giRaysPerProbe;
        };

        // "High" matches the RenderSettings defaults.
        constexpr QualityPreset Presets[] = {
            { "Low", "Raster only: shadow maps, GTAO, SSR, screen-space GI", 1024, ShadowFilter::Hard, 30.0f, 2, false,
              false, false, 2.0f, 96 },
            { "Medium", "Ray-traced AO and reflections, coarse GI probes", 2048, ShadowFilter::Pcf3x3, 45.0f, 4, false,
              true, true, 1.6f, 128 },
            { "High", "Every ray-traced effect, DDGI every 1.25 m", 2048, ShadowFilter::Pcf3x3, 60.0f, 8, true, true, true,
              1.25f, 160 },
            { "Ultra", "Denser, quieter GI probes and longer shadow range", 4096, ShadowFilter::Pcf3x3, 100.0f, 10, true,
              true, true, 1.0f, 256 },
        };

        constexpr uint32_t CascadeResolutions[] = { 1024, 2048, 4096 };
        constexpr const char* ShadowFilterNames[] = { "Hard", "PCF 3x3" };
        constexpr const char* AntiAliasingNames[] = { "None", "Temporal (TAA)" };
        constexpr const char* ExposureModeNames[] = { "Manual", "Auto (histogram)" };
        constexpr const char* TonemapperNames[] = { "AgX", "AgX Punchy", "ACES" };

        // A collapsible category: optional enable checkbox, body disabled while it is off, and a
        // right-click "Reset to Defaults" that calls `reset`. Returns true when anything changed.
        template <typename Body, typename Reset>
        bool Category(const char* label, const IconGlyph& icon, bool* enabled, Body&& body, Reset&& reset)
        {
            const std::string menuId = std::string(label) + "##Menu";
            const widgets::SectionState section = widgets::SectionHeader(label, icon, enabled, menuId.c_str(), true);
            bool changed = section.toggled;

            if (ImGui::BeginPopup(menuId.c_str()))
            {
                if (ImGui::MenuItem("Reset to Defaults"))
                {
                    reset();
                    changed = true;
                }

                ImGui::EndPopup();
            }

            if (section.open)
            {
                ImGui::BeginDisabled(enabled && !*enabled);
                changed |= body();
                ImGui::EndDisabled();
                ImGui::Spacing();
            }

            return changed;
        }

        int FindPreset(const RenderSettings& s)
        {
            for (int i = 0; i < static_cast<int>(std::size(Presets)); ++i)
            {
                const QualityPreset& p = Presets[i];

                if (s.cascadeResolution == p.cascadeResolution && s.shadowFilter == p.shadowFilter &&
                    s.shadowDistance == p.shadowDistance && s.maxShadowedLights == p.maxShadowedLights &&
                    s.rayTracedShadows == p.rayTracedShadows && s.rayTracedAmbientOcclusion == p.rayTracedAmbientOcclusion &&
                    s.rayTracedReflections == p.rayTracedReflections && s.giProbeSpacing == p.giProbeSpacing &&
                    s.giRaysPerProbe == p.giRaysPerProbe)
                    return i;
            }

            return -1;
        }

        void ApplyPreset(RenderSettings& s, const QualityPreset& p)
        {
            s.cascadeResolution = p.cascadeResolution;
            s.shadowFilter = p.shadowFilter;
            s.shadowDistance = p.shadowDistance;
            s.maxShadowedLights = p.maxShadowedLights;
            s.rayTracedShadows = p.rayTracedShadows;
            s.rayTracedAmbientOcclusion = p.rayTracedAmbientOcclusion;
            s.rayTracedReflections = p.rayTracedReflections;
            s.giProbeSpacing = p.giProbeSpacing;
            s.giRaysPerProbe = p.giRaysPerProbe;
        }

        bool DrawQualityPreset(RenderSettings& settings)
        {
            const int preset = FindPreset(settings);
            bool changed = false;

            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Quality");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);

            if (ImGui::BeginCombo("##Quality", preset >= 0 ? Presets[preset].name : "Custom"))
            {
                for (int i = 0; i < static_cast<int>(std::size(Presets)); ++i)
                {
                    if (ImGui::Selectable(Presets[i].name, i == preset))
                    {
                        ApplyPreset(settings, Presets[i]);
                        changed = true;
                    }

                    widgets::Tooltip(Presets[i].description);
                }

                ImGui::EndCombo();
            }

            widgets::Tooltip("Sets shadows, ray-traced effects and GI probes together; any later edit makes it Custom");
            return changed;
        }

        // One line under the preset: what the renderer is actually doing.
        void DrawStatus(const RenderFrameStats& stats)
        {
            const ThemeColors& colors = GetThemeColors();
            const SceneRenderStats& scene = stats.scene;

            if (scene.rayTracingSupported)
                ImGui::TextColored(colors.success, "%s  Ray tracing on", Icon::Check.utf8);
            else
                ImGui::TextColored(colors.warning, "%s  No ray tracing (DXR 1.1)", Icon::Warning.utf8);

            ImGui::SameLine();
            widgets::TextDim("  GPU %.1f ms", stats.gpuMilliseconds);

            if (scene.giProbes > 0)
            {
                ImGui::SameLine();
                widgets::TextDim("  %u GI probes", scene.giProbes);
            }
        }

        // A "Ray-traced" switch for an effect with a raster fallback; disabled without ray tracing.
        bool RayTracedRow(PropertyGrid& grid, const char* label, bool& value, bool defaultValue, bool supported,
                          const char* tooltip)
        {
            ImGui::BeginDisabled(!supported);
            const bool edited = grid.Bool(label, value, defaultValue, supported ? tooltip : "Needs a GPU with DXR 1.1");
            ImGui::EndDisabled();
            return edited;
        }

        // Dim note under a raster setting that a ray-traced effect currently replaces.
        void ReplacedNote(bool replaced, const char* text)
        {
            if (replaced)
                widgets::TextDim("%s", text);
        }
    }

    RenderSettingsPanel::RenderSettingsPanel() : Panel("Render Settings", Icon::RenderSettings)
    {
    }

    void RenderSettingsPanel::DrawContent(EditorContext& context)
    {
        RenderSettings& settings = context.document.GetScene().renderSettings;
        const RenderSettings defaults;
        const RenderFrameStats& stats = context.renderer.GetFrameStats();
        const SceneRenderStats& scene = stats.scene;
        const bool rt = scene.rayTracingSupported;

        // reset(&RS::a, &RS::b) returns a callback that restores those members to their defaults.
        auto reset = [&](auto... members) {
            return [&settings, &defaults, members...] { ((settings.*members = defaults.*members), ...); };
        };

        bool changed = DrawQualityPreset(settings);
        DrawStatus(stats);
        ImGui::Spacing();

        if (!ImGui::BeginTabBar("RenderSettingsTabs", ImGuiTabBarFlags_FittingPolicyScroll))
            return;

        if (ImGui::BeginTabItem("Lighting"))
        {
            changed |= Category("Global Illumination", Icon::Globe, &settings.globalIllumination,
                [&] {
                    PropertyGrid grid("GlobalIllumination");

                    if (scene.giProbes > 0)
                    {
                        grid.ReadOnly("Probes", "%u (%u x %u x %u), DDGI", scene.giProbes, scene.giProbeCounts.x,
                                      scene.giProbeCounts.y, scene.giProbeCounts.z);
                    }
                    else
                    {
                        grid.ReadOnly("Method", rt ? "Off" : "Screen-space GI (no ray tracing)");
                    }

                    bool edited = grid.Slider("Probe spacing", settings.giProbeSpacing, defaults.giProbeSpacing, 0.5f, 4.0f,
                                              "%.2f m", false, "Distance between DDGI probes; the grid fits the scene");
                    edited |= grid.UInt("Rays per probe", settings.giRaysPerProbe, defaults.giRaysPerProbe, 64, 256,
                                        "More rays: less noise, slower");
                    edited |= grid.Slider("Hysteresis", settings.giHysteresis, defaults.giHysteresis, 0.5f, 0.995f,
                                          "%.3f", false, "Share of the old probe value kept each frame: smoother, slower");
                    edited |= grid.Bool("Probe relocation", settings.giProbeRelocation, defaults.giProbeRelocation,
                                        "Moves probes out of walls and switches off useless ones");
                    edited |= grid.Bool("Screen-space GI", settings.screenSpaceGlobalIllumination,
                                        defaults.screenSpaceGlobalIllumination,
                                        "The fallback without ray tracing: one bounce from what is on screen");
                    widgets::TextDim("Show > GI Probes draws the probes.");
                    return edited;
                },
                reset(&RS::globalIllumination, &RS::giProbeSpacing, &RS::giRaysPerProbe, &RS::giHysteresis,
                      &RS::giProbeRelocation, &RS::screenSpaceGlobalIllumination));

            changed |= Category("Sky Lighting", Icon::Sun, &settings.imageBasedLighting,
                [&] {
                    bool edited = false;
                    {
                        PropertyGrid grid("SkyLighting");
                        edited |= grid.Slider("Diffuse intensity", settings.ambientIntensity, defaults.ambientIntensity,
                                              0.0f, 3.0f, "%.2f", false, "Scales the sky's light (through the GI probes)");
                        edited |= grid.Slider("Reflection intensity", settings.reflectionIntensity,
                                              defaults.reflectionIntensity, 0.0f, 3.0f, "%.2f", false,
                                              "Scales the sky's specular reflections");
                    }

                    if (ImGui::Button(widgets::IconLabel(Icon::Refresh, "Recapture Sky").c_str()))
                        context.renderer.RequestSkyLightRecapture();

                    widgets::Tooltip("The sky is captured automatically when the sun moves");
                    return edited;
                },
                reset(&RS::imageBasedLighting, &RS::ambientIntensity, &RS::reflectionIntensity));

            changed |= Category("Ambient Occlusion", Icon::Shadow, &settings.ambientOcclusion,
                [&] {
                    PropertyGrid grid("AmbientOcclusion");
                    bool edited = RayTracedRow(grid, "Ray-traced", settings.rayTracedAmbientOcclusion,
                                               defaults.rayTracedAmbientOcclusion, rt,
                                               "One ray per pixel instead of GTAO; sees occluders off screen");
                    edited |= grid.Slider("Radius", settings.aoRadius, defaults.aoRadius, 0.1f, 4.0f, "%.2f m", false,
                                          "How far away occluders still count");
                    edited |= grid.Slider("Power", settings.aoPower, defaults.aoPower, 0.5f, 4.0f, "%.2f", false,
                                          "Exponent on the visibility; higher darkens occluded areas more");
                    edited |= grid.Bool("Specular occlusion", settings.specularOcclusion, defaults.specularOcclusion,
                                        "Occludes probe and sky reflections by the bent-normal cone");
                    return edited;
                },
                reset(&RS::ambientOcclusion, &RS::rayTracedAmbientOcclusion, &RS::aoRadius, &RS::aoPower,
                      &RS::specularOcclusion));

            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Shadows"))
        {
            changed |= Category("Sun Shadows", Icon::Sun, &settings.sunShadows,
                [&] {
                    PropertyGrid grid("SunShadows");
                    bool edited = RayTracedRow(grid, "Ray-traced", settings.rayTracedShadows, defaults.rayTracedShadows, rt,
                                               "Soft shadows from the sun's disk and the three nearest shadow-casting "
                                               "lights' bulbs (sizes: Sky & Sun and Light inspectors)");
                    edited |= grid.Slider("Distance", settings.shadowDistance, defaults.shadowDistance, 10.0f, 300.0f,
                                          "%.0f m", false, "How far from the camera the cascades reach");
                    edited |= grid.Slider("Cascade split", settings.cascadeSplitLambda, defaults.cascadeSplitLambda, 0.0f,
                                          1.0f, "%.2f", false, "0 = even splits, 1 = logarithmic");
                    edited |= grid.Choice("Resolution", settings.cascadeResolution, CascadeResolutions,
                                          defaults.cascadeResolution, "Pixels per side of each of the 4 cascades");
                    edited |= grid.Enum("Filter", settings.shadowFilter, ShadowFilterNames, defaults.shadowFilter);
                    edited |= grid.Slider("Normal offset", settings.shadowNormalOffset, defaults.shadowNormalOffset, 0.0f,
                                          5.0f, "%.1f texels", false, "Pushes receivers along their normal to avoid acne");
                    ReplacedNote(rt && settings.rayTracedShadows,
                                 "Cascades still shadow transparents and probe captures.");
                    return edited;
                },
                reset(&RS::sunShadows, &RS::rayTracedShadows, &RS::shadowDistance, &RS::cascadeSplitLambda,
                      &RS::cascadeResolution, &RS::shadowFilter, &RS::shadowNormalOffset));

            changed |= Category("Local Light Shadows", Icon::SpotLight, &settings.localShadows,
                [&] {
                    PropertyGrid grid("LocalShadows");
                    const bool edited = grid.UInt("Max shadowed lights", settings.maxShadowedLights,
                                                  defaults.maxShadowedLights, 0, 16,
                                                  "Shadow-casting lights nearest the camera get atlas tiles first");
                    grid.ReadOnly("Shadowed now", "%u of %u lights", scene.shadowedLights, scene.lights);
                    return edited;
                },
                reset(&RS::localShadows, &RS::maxShadowedLights));

            changed |= Category("Contact Shadows", Icon::Shadow, &settings.contactShadows,
                [&] {
                    PropertyGrid grid("ContactShadows");
                    const bool edited = grid.Slider("Length", settings.contactShadowLength, defaults.contactShadowLength,
                                                    0.05f, 1.0f, "%.2f m", false,
                                                    "Screen-space march toward the light, for detail shadow maps miss");
                    ReplacedNote(rt && settings.rayTracedShadows, "Not needed for ray-traced lights.");
                    return edited;
                },
                reset(&RS::contactShadows, &RS::contactShadowLength));

            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Reflections"))
        {
            changed |= Category("Reflections", Icon::Image, &settings.screenSpaceReflections,
                [&] {
                    PropertyGrid grid("Reflections");
                    bool edited = RayTracedRow(grid, "Ray-traced", settings.rayTracedReflections,
                                               defaults.rayTracedReflections, rt,
                                               "Real rays, lit at the hit: off-screen objects reflect too");
                    edited |= grid.Slider("Max roughness (RT)", settings.rtReflectionMaxRoughness,
                                          defaults.rtReflectionMaxRoughness, 0.05f, 1.0f, "%.2f", false,
                                          "Rougher surfaces use probes and sky: one ray there is just noise");
                    edited |= grid.Slider("Max roughness (SSR)", settings.ssrMaxRoughness, defaults.ssrMaxRoughness, 0.05f,
                                          1.0f, "%.2f", false, "The same, for screen-space reflections");
                    edited |= grid.Slider("SSR thickness", settings.ssrThickness, defaults.ssrThickness, 0.01f, 2.0f,
                                          "%.2f m", false, "How far behind a surface an SSR ray still counts as a hit");
                    return edited;
                },
                reset(&RS::screenSpaceReflections, &RS::rayTracedReflections, &RS::rtReflectionMaxRoughness,
                      &RS::ssrMaxRoughness, &RS::ssrThickness));

            changed |= Category("Reflection Probes", Icon::ReflectionProbe, &settings.reflectionProbes,
                [&] {
                    {
                        PropertyGrid grid("ReflectionProbes");
                        grid.ReadOnly("Captured", "%u (%u waiting)", scene.reflectionProbes, scene.reflectionProbesPending);
                    }

                    if (ImGui::Button(widgets::IconLabel(Icon::Refresh, "Recapture Probes").c_str()))
                        context.renderer.RequestReflectionProbeRecapture();

                    widgets::Tooltip("Probes recapture by themselves when they move or the lighting changes. "
                                     "Add one with Create > Reflection Probe");
                    return false;
                },
                reset(&RS::reflectionProbes));

            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Ray Tracing"))
        {
            changed |= Category("Ray Tracing", Icon::Gpu, nullptr,
                [&] {
                    PropertyGrid grid("RayTracing");

                    if (!rt)
                    {
                        grid.ReadOnly("Status", "Unavailable (needs DXR 1.1)");
                        return false;
                    }

                    grid.ReadOnly("Scene", "%u BLAS, %u instances", scene.rayTracing.blasCount, scene.rayTracing.instances);
                    grid.ReadOnly("Memory", "%.1f MB (%.1f before compaction)", scene.rayTracing.blasBytes / 1048576.0,
                                  scene.rayTracing.blasBytesUncompacted / 1048576.0);
                    return grid.Bool("Denoiser", settings.rtDenoiser, defaults.rtDenoiser,
                                     "Off shows the raw one-ray-per-pixel shadows and AO");
                },
                reset(&RS::rtDenoiser));

            changed |= Category("Path Tracer", Icon::Camera, nullptr,
                [&] {
                    PropertyGrid grid("PathTracer");
                    bool edited = grid.UInt("Max bounces", settings.pathTracerMaxBounces, defaults.pathTracerMaxBounces, 1,
                                            32, "Russian roulette ends most paths earlier");
                    edited |= grid.UInt("Samples", settings.pathTracerMaxSamples, defaults.pathTracerMaxSamples, 1, 65536,
                                        "Accumulation stops at this many samples per pixel");
                    grid.ReadOnly("Accumulated", "%u", scene.pathTracingSamples);
                    widgets::TextDim("View mode Path Tracing shows the reference.");
                    return edited;
                },
                reset(&RS::pathTracerMaxBounces, &RS::pathTracerMaxSamples));

            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Camera"))
        {
            changed |= Category("Anti-Aliasing", Icon::Grid, nullptr,
                [&] {
                    PropertyGrid grid("AntiAliasing");
                    const bool edited = grid.Enum("Method", settings.antiAliasing, AntiAliasingNames, defaults.antiAliasing,
                                                  "TAA also upsamples a lower screen percentage (viewport toolbar)");
                    grid.ReadOnly("Screen percentage", "%.0f%%", context.viewport.screenPercentage);
                    return edited;
                },
                reset(&RS::antiAliasing));

            changed |= Category("Exposure", Icon::Exposure, nullptr,
                [&] {
                    PropertyGrid grid("Exposure");
                    bool edited = grid.Enum("Mode", settings.exposureMode, ExposureModeNames, defaults.exposureMode,
                                            "Auto adapts to the average brightness, like an eye");
                    edited |= grid.Slider("Compensation", settings.exposureCompensation, defaults.exposureCompensation,
                                          -8.0f, 8.0f, "%.1f EV", false, "Brighter (+) or darker (-), in stops");

                    if (settings.exposureMode == ExposureMode::Auto)
                    {
                        edited |= grid.Slider("Min brightness", settings.autoExposureMinEV, defaults.autoExposureMinEV,
                                              -12.0f, settings.autoExposureMaxEV, "%.1f EV", false,
                                              "Darkest average the eye adapts to");
                        edited |= grid.Slider("Max brightness", settings.autoExposureMaxEV, defaults.autoExposureMaxEV,
                                              settings.autoExposureMinEV, 12.0f, "%.1f EV", false,
                                              "Brightest average the eye adapts to");
                        edited |= grid.Slider("Speed up", settings.exposureSpeedUp, defaults.exposureSpeedUp, 0.1f, 10.0f,
                                              "%.1f", false, "Adaptation rate toward brighter scenes");
                        edited |= grid.Slider("Speed down", settings.exposureSpeedDown, defaults.exposureSpeedDown, 0.1f,
                                              10.0f, "%.1f", false, "Adaptation rate toward darker scenes");
                    }

                    return edited;
                },
                reset(&RS::exposureMode, &RS::exposureCompensation, &RS::autoExposureMinEV, &RS::autoExposureMaxEV,
                      &RS::exposureSpeedUp, &RS::exposureSpeedDown));

            changed |= Category("Bloom", Icon::Sun, &settings.bloom,
                [&] {
                    PropertyGrid grid("Bloom");
                    return grid.Slider("Intensity", settings.bloomIntensity, defaults.bloomIntensity, 0.0f, 1.0f, "%.2f",
                                       false, "Share of the blurred image mixed in");
                },
                reset(&RS::bloom, &RS::bloomIntensity));

            changed |= Category("Tonemapping & Color", Icon::Image, nullptr,
                [&] {
                    PropertyGrid grid("Tonemapping");
                    bool edited = grid.Enum("Tonemapper", settings.tonemapper, TonemapperNames, defaults.tonemapper,
                                            "AgX: soft, hue-stable highlights. Punchy: more contrast. ACES: filmic");
                    edited |= grid.Slider("White balance", settings.whiteBalanceKelvin, defaults.whiteBalanceKelvin,
                                          2000.0f, 12000.0f, "%.0f K", false, "Light of this temperature renders as white");
                    edited |= grid.Slider("Tint", settings.whiteBalanceTint, defaults.whiteBalanceTint, -1.0f, 1.0f,
                                          "%.2f", false, "Green (-) to magenta (+)");
                    edited |= grid.Slider("Saturation", settings.saturation, defaults.saturation, 0.0f, 2.0f);
                    edited |= grid.Slider("Contrast", settings.contrast, defaults.contrast, 0.5f, 1.5f, "%.2f", false,
                                          "Around middle grey, in log space");
                    return edited;
                },
                reset(&RS::tonemapper, &RS::whiteBalanceKelvin, &RS::whiteBalanceTint, &RS::saturation,
                      &RS::contrast));

            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Advanced"))
        {
            changed |= Category("Material Quality", Icon::Model, nullptr,
                [&] {
                    PropertyGrid grid("MaterialQuality");
                    bool edited = grid.Bool("Specular anti-aliasing", settings.specularAntiAliasing,
                                            defaults.specularAntiAliasing,
                                            "Widens roughness where normals vary within a pixel, so highlights do not "
                                            "sparkle");
                    edited |= grid.Bool("Multiple scattering", settings.multiScatterSpecular,
                                        defaults.multiScatterSpecular, "Restores the energy single-scatter GGX loses");
                    return edited;
                },
                reset(&RS::specularAntiAliasing, &RS::multiScatterSpecular));

            if (widgets::SectionHeader("Lights", Icon::PointLight).open)
            {
                PropertyGrid grid("Lights");
                grid.ReadOnly("Lights", "%u (%u with shadow maps)", scene.lights, scene.shadowedLights);
                grid.ReadOnly("Shadow views", "%u (%u draws)", scene.shadowViews, scene.shadowDraws);
                grid.ReadOnly("Light grid", "16 x 9 x 24, 128 per cluster");
            }

            ImGui::EndTabItem();
        }

        ImGui::EndTabBar();

        if (changed)
            context.document.MarkEdited("Render Settings");
    }
}
