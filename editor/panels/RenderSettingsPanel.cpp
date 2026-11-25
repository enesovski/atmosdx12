#include "panels/RenderSettingsPanel.h"
#include "EditorContext.h"
#include "widgets/PropertyGrid.h"
#include "widgets/Widgets.h"

#include "graphics/Renderer.h"

#include <string>

namespace atmos::editor
{
    namespace
    {
        using RS = RenderSettings;

        struct QualityPreset
        {
            const char* name;
            uint32_t cascadeResolution;
            ShadowFilter shadowFilter;
            float shadowDistance;
            uint32_t maxShadowedLights;
        };

        // "High" matches the RenderSettings defaults.
        constexpr QualityPreset Presets[] = {
            { "Low", 1024, ShadowFilter::Hard, 30.0f, 2 },
            { "Medium", 2048, ShadowFilter::Pcf3x3, 45.0f, 4 },
            { "High", 2048, ShadowFilter::Pcf3x3, 60.0f, 8 },
            { "Ultra", 4096, ShadowFilter::Pcf3x3, 100.0f, 10 },
        };

        constexpr uint32_t CascadeResolutions[] = { 1024, 2048, 4096 };
        constexpr const char* ShadowFilterNames[] = { "Hard", "PCF 3x3" };
        constexpr const char* AntiAliasingNames[] = { "None", "Temporal (TAA)" };
        constexpr const char* ExposureModeNames[] = { "Manual", "Auto (histogram)" };
        constexpr const char* TonemapperNames[] = { "AgX", "AgX Punchy", "ACES" };

        // A collapsible category: optional enable checkbox, body disabled while it is off, and a
        // right-click "Reset to Defaults" that calls `reset`. Returns true when anything changed.
        template <typename Body, typename Reset>
        bool Category(const char* label, const IconGlyph& icon, bool* enabled, bool defaultOpen, Body&& body, Reset&& reset)
        {
            const std::string menuId = std::string(label) + "##Menu";
            const widgets::SectionState section = widgets::SectionHeader(label, icon, enabled, menuId.c_str(), defaultOpen);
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
            }

            return changed;
        }

        // The preset the settings match exactly, or none ("Custom").
        int FindPreset(const RenderSettings& settings)
        {
            for (int i = 0; i < static_cast<int>(std::size(Presets)); ++i)
            {
                const QualityPreset& preset = Presets[i];

                if (settings.cascadeResolution == preset.cascadeResolution && settings.shadowFilter == preset.shadowFilter &&
                    settings.shadowDistance == preset.shadowDistance && settings.maxShadowedLights == preset.maxShadowedLights)
                    return i;
            }

            return -1;
        }

        void ApplyPreset(RenderSettings& settings, const QualityPreset& preset)
        {
            settings.cascadeResolution = preset.cascadeResolution;
            settings.shadowFilter = preset.shadowFilter;
            settings.shadowDistance = preset.shadowDistance;
            settings.maxShadowedLights = preset.maxShadowedLights;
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
                }

                ImGui::EndCombo();
            }

            widgets::Tooltip("Sets shadow resolution, filtering, distance and shadowed-light count together");
            return changed;
        }

        // Ray-traced replacements for the raster effects, and the path tracer. Without DXR 1.1 the
        // settings stay editable (they are saved with the scene) but have no effect.
        template <typename Reset>
        bool DrawRayTracing(RenderSettings& settings, const RenderSettings& defaults, const RenderFrameStats& stats, Reset&& reset)
        {
            return Category("Ray Tracing", Icon::Sun, nullptr, true,
                [&] {
                    const SceneRenderStats& scene = stats.scene;
                    bool edited = false;
                    {
                        PropertyGrid grid("RayTracing");

                        if (!scene.rayTracingSupported)
                        {
                            grid.ReadOnly("Status", "Unavailable (needs DXR 1.1)");
                            widgets::Tooltip("Every effect uses its raster technique: cascades, GTAO, SSR");
                        }
                        else
                        {
                            grid.ReadOnly("Scene", "%u BLAS, %u instances", scene.rayTracing.blasCount, scene.rayTracing.instances);
                            grid.ReadOnly("Memory", "%.1f MB (%.1f MB before compaction)",
                                          scene.rayTracing.blasBytes / 1048576.0, scene.rayTracing.blasBytesUncompacted / 1048576.0);
                        }

                        edited = grid.Bool("Shadows", settings.rayTracedShadows, defaults.rayTracedShadows,
                                           "Soft shadows from the sun's disk and the three nearest shadow-casting lights; "
                                           "replaces cascades and their atlas tiles");
                        edited |= grid.Bool("Ambient occlusion", settings.rayTracedAmbientOcclusion,
                                            defaults.rayTracedAmbientOcclusion,
                                            "Replaces GTAO (uses the Ambient Occlusion radius); not limited to the screen");
                        edited |= grid.Bool("Reflections", settings.rayTracedReflections, defaults.rayTracedReflections,
                                            "Replaces the SSR trace: real rays, lit at the hit, so off-screen objects reflect");
                        edited |= grid.Slider("Reflection max roughness", settings.rtReflectionMaxRoughness,
                                              defaults.rtReflectionMaxRoughness, 0.05f, 1.0f, "%.2f", false,
                                              "Rougher surfaces reflect probes and the sky only");
                        edited |= grid.Bool("Denoiser", settings.rtDenoiser, defaults.rtDenoiser,
                                            "Off shows the raw one-ray-per-pixel shadows and AO");
                    }

                    ImGui::SeparatorText("Path Tracer");
                    PropertyGrid pathTracer("PathTracer");
                    edited |= pathTracer.UInt("Max bounces", settings.pathTracerMaxBounces, defaults.pathTracerMaxBounces, 1, 32,
                                              "Path length; Russian roulette ends most paths earlier");
                    edited |= pathTracer.UInt("Samples", settings.pathTracerMaxSamples, defaults.pathTracerMaxSamples, 1, 65536,
                                              "Accumulation stops at this many samples per pixel");
                    pathTracer.ReadOnly("Accumulated", "%u (Path Tracing view mode)", scene.pathTracingSamples);
                    return edited;
                },
                reset);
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

        // reset(&RS::a, &RS::b) returns a callback that restores those members to their defaults.
        auto reset = [&](auto... members) {
            return [&settings, &defaults, members...] { ((settings.*members = defaults.*members), ...); };
        };

        bool changed = DrawQualityPreset(settings);
        ImGui::Spacing();

        changed |= Category("Anti-Aliasing", Icon::Grid, nullptr, true,
            [&] {
                PropertyGrid grid("AntiAliasing");
                const bool edited = grid.Enum("Method", settings.antiAliasing, AntiAliasingNames, defaults.antiAliasing,
                                              "TAA jitters every frame and accumulates; it also upsamples a lower screen "
                                              "percentage (viewport toolbar)");
                grid.ReadOnly("Screen percentage", "%.0f%% (viewport toolbar)", context.viewport.screenPercentage);
                return edited;
            },
            reset(&RS::antiAliasing));

        changed |= Category("Sun Shadows", Icon::Sun, &settings.sunShadows, true,
            [&] {
                PropertyGrid grid("SunShadows");
                bool edited = grid.Slider("Distance", settings.shadowDistance, defaults.shadowDistance, 10.0f, 300.0f,
                                          "%.0f m", false, "How far from the camera the cascades reach");
                edited |= grid.Slider("Cascade split", settings.cascadeSplitLambda, defaults.cascadeSplitLambda, 0.0f, 1.0f,
                                      "%.2f", false, "0 = even splits, 1 = logarithmic (sharper near the camera)");
                edited |= grid.Choice("Resolution", settings.cascadeResolution, CascadeResolutions,
                                      defaults.cascadeResolution, "Pixels per side of each of the 4 cascades");
                edited |= grid.Enum("Filter", settings.shadowFilter, ShadowFilterNames, defaults.shadowFilter);
                edited |= grid.Slider("Normal offset", settings.shadowNormalOffset, defaults.shadowNormalOffset, 0.0f, 5.0f,
                                      "%.1f texels", false, "Pushes receivers along their normal to avoid acne");
                return edited;
            },
            reset(&RS::sunShadows, &RS::shadowDistance, &RS::cascadeSplitLambda, &RS::cascadeResolution,
                  &RS::shadowFilter, &RS::shadowNormalOffset));

        changed |= Category("Local Light Shadows", Icon::SpotLight, &settings.localShadows, true,
            [&] {
                PropertyGrid grid("LocalShadows");
                const bool edited = grid.UInt("Max shadowed lights", settings.maxShadowedLights, defaults.maxShadowedLights,
                                              0, 16, "Shadow-casting lights nearest the camera get atlas tiles first");
                grid.ReadOnly("Atlas", "4096 px, 512 px tiles");
                return edited;
            },
            reset(&RS::localShadows, &RS::maxShadowedLights));

        changed |= Category("Contact Shadows", Icon::Shadow, &settings.contactShadows, false,
            [&] {
                PropertyGrid grid("ContactShadows");
                return grid.Slider("Length", settings.contactShadowLength, defaults.contactShadowLength, 0.05f, 1.0f,
                                   "%.2f m", false,
                                   "How far each pixel marches toward the sun and shadowed lights in screen space");
            },
            reset(&RS::contactShadows, &RS::contactShadowLength));

        changed |= Category("Sky Lighting", Icon::Globe, &settings.imageBasedLighting, true,
            [&] {
                bool edited = false;
                {
                    PropertyGrid grid("SkyLighting");
                    edited |= grid.Slider("Diffuse intensity", settings.ambientIntensity, defaults.ambientIntensity, 0.0f,
                                          3.0f, "%.2f", false, "Scales the sky's diffuse (irradiance) lighting");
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

        changed |= Category("Ambient Occlusion", Icon::Shadow, &settings.ambientOcclusion, true,
            [&] {
                PropertyGrid grid("AmbientOcclusion");
                bool edited = grid.Slider("Radius", settings.aoRadius, defaults.aoRadius, 0.1f, 4.0f, "%.2f m", false,
                                          "World-space distance searched for occluders (GTAO, half resolution)");
                edited |= grid.Slider("Power", settings.aoPower, defaults.aoPower, 0.5f, 4.0f, "%.2f", false,
                                      "Exponent on the visibility; higher darkens occluded areas more");
                edited |= grid.Bool("Specular occlusion", settings.specularOcclusion, defaults.specularOcclusion,
                                    "Occludes probe and sky reflections by the bent-normal visibility cone");
                return edited;
            },
            reset(&RS::ambientOcclusion, &RS::aoRadius, &RS::aoPower, &RS::specularOcclusion));

        changed |= Category("Screen-Space Reflections", Icon::Image, &settings.screenSpaceReflections, true,
            [&] {
                PropertyGrid grid("ScreenSpaceReflections");
                bool edited = grid.Slider("Max roughness", settings.ssrMaxRoughness, defaults.ssrMaxRoughness, 0.05f, 1.0f,
                                          "%.2f", false, "Rougher surfaces reflect probes and the sky only");
                edited |= grid.Slider("Thickness", settings.ssrThickness, defaults.ssrThickness, 0.01f, 2.0f, "%.2f m", false,
                                      "How far behind a surface a ray still counts as hitting it");
                return edited;
            },
            reset(&RS::screenSpaceReflections, &RS::ssrMaxRoughness, &RS::ssrThickness));

        changed |= Category("Reflection Probes", Icon::ReflectionProbe, &settings.reflectionProbes, true,
            [&] {
                {
                    PropertyGrid grid("ReflectionProbes");
                    grid.ReadOnly("Captured", "%u (%u waiting)", stats.scene.reflectionProbes,
                                  stats.scene.reflectionProbesPending);
                    grid.ReadOnly("Resolution", "128 px, 16 probes max");
                }

                if (ImGui::Button(widgets::IconLabel(Icon::Refresh, "Recapture Probes").c_str()))
                    context.renderer.RequestReflectionProbeRecapture();

                widgets::Tooltip("Probes recapture by themselves when they move or the sun, lights or geometry change. "
                                 "Add one with Create > Reflection Probe");
                return false;
            },
            reset(&RS::reflectionProbes));

        changed |= Category("Global Illumination", Icon::Globe, &settings.globalIllumination, true,
            [&] {
                PropertyGrid grid("GlobalIllumination");
                const SceneRenderStats& scene = stats.scene;

                if (scene.giProbes > 0)
                {
                    grid.ReadOnly("Probes", "%u (%u x %u x %u)", scene.giProbes, scene.giProbeCounts.x,
                                  scene.giProbeCounts.y, scene.giProbeCounts.z);
                }
                else
                {
                    grid.ReadOnly("Probes", scene.rayTracingSupported ? "none" : "none (needs ray tracing)");
                }

                bool edited = grid.Slider("Probe spacing", settings.giProbeSpacing, defaults.giProbeSpacing, 0.5f, 4.0f,
                                          "%.2f m", false, "Distance between DDGI probes; the grid fits the scene's bounds");
                edited |= grid.UInt("Rays per probe", settings.giRaysPerProbe, defaults.giRaysPerProbe, 64, 256,
                                    "More rays: less noise, slower updates");
                edited |= grid.Slider("Hysteresis", settings.giHysteresis, defaults.giHysteresis, 0.5f, 0.995f, "%.3f",
                                      false, "Share of the old probe value kept each frame: higher is smoother, slower");
                edited |= grid.Bool("Probe relocation", settings.giProbeRelocation, defaults.giProbeRelocation,
                                    "Moves probes out of walls and switches off probes inside geometry or far from it");
                edited |= grid.Bool("Screen-space GI", settings.screenSpaceGlobalIllumination,
                                    defaults.screenSpaceGlobalIllumination,
                                    "Without ray tracing: one bounce from what is on screen, over the sky's light");
                widgets::Tooltip("Viewport > Show > GI Probes draws the probes; the Global Illumination view mode shows "
                                 "the diffuse light alone");
                return edited;
            },
            reset(&RS::globalIllumination, &RS::giProbeSpacing, &RS::giRaysPerProbe, &RS::giHysteresis,
                  &RS::giProbeRelocation, &RS::screenSpaceGlobalIllumination));

        changed |= DrawRayTracing(settings, defaults, stats, reset(&RS::rayTracedShadows, &RS::rayTracedAmbientOcclusion,
                                                                          &RS::rayTracedReflections, &RS::rtReflectionMaxRoughness,
                                                                          &RS::rtDenoiser, &RS::pathTracerMaxBounces,
                                                                          &RS::pathTracerMaxSamples));

        changed |= Category("Exposure", Icon::Exposure, nullptr, true,
            [&] {
                PropertyGrid grid("Exposure");
                bool edited = grid.Enum("Mode", settings.exposureMode, ExposureModeNames, defaults.exposureMode,
                                        "Auto adapts to the average brightness, like an eye");
                edited |= grid.Slider("Compensation", settings.exposureCompensation, defaults.exposureCompensation, -8.0f,
                                      8.0f, "%.1f EV", false, "Brighter (+) or darker (-), in stops");

                if (settings.exposureMode == ExposureMode::Auto)
                {
                    edited |= grid.Slider("Min brightness", settings.autoExposureMinEV, defaults.autoExposureMinEV, -12.0f,
                                          settings.autoExposureMaxEV, "%.1f EV", false,
                                          "Darkest average the eye adapts to (log2 luminance)");
                    edited |= grid.Slider("Max brightness", settings.autoExposureMaxEV, defaults.autoExposureMaxEV,
                                          settings.autoExposureMinEV, 12.0f, "%.1f EV", false,
                                          "Brightest average the eye adapts to (log2 luminance)");
                    edited |= grid.Slider("Speed up", settings.exposureSpeedUp, defaults.exposureSpeedUp, 0.1f, 10.0f,
                                          "%.1f", false, "Adaptation rate toward brighter scenes");
                    edited |= grid.Slider("Speed down", settings.exposureSpeedDown, defaults.exposureSpeedDown, 0.1f, 10.0f,
                                          "%.1f", false, "Adaptation rate toward darker scenes");
                }

                return edited;
            },
            reset(&RS::exposureMode, &RS::exposureCompensation, &RS::autoExposureMinEV, &RS::autoExposureMaxEV,
                  &RS::exposureSpeedUp, &RS::exposureSpeedDown));

        changed |= Category("Bloom", Icon::Sun, &settings.bloom, true,
            [&] {
                PropertyGrid grid("Bloom");
                return grid.Slider("Intensity", settings.bloomIntensity, defaults.bloomIntensity, 0.0f, 1.0f, "%.2f", false,
                                   "Share of the blurred image mixed in; every bright pixel glows in proportion");
            },
            reset(&RS::bloom, &RS::bloomIntensity));

        changed |= Category("Tonemapping & Color", Icon::Image, nullptr, true,
            [&] {
                PropertyGrid grid("Tonemapping");
                bool edited = grid.Enum("Tonemapper", settings.tonemapper, TonemapperNames, defaults.tonemapper,
                                        "AgX: soft, hue-stable highlights (Blender). Punchy adds contrast and "
                                        "saturation. ACES: classic filmic contrast");
                edited |= grid.Slider("White balance", settings.whiteBalanceKelvin, defaults.whiteBalanceKelvin, 2000.0f,
                                      12000.0f, "%.0f K", false, "Light of this temperature renders as white");
                edited |= grid.Slider("Tint", settings.whiteBalanceTint, defaults.whiteBalanceTint, -1.0f, 1.0f, "%.2f",
                                      false, "Green (-) to magenta (+)");
                edited |= grid.Slider("Saturation", settings.saturation, defaults.saturation, 0.0f, 2.0f);
                edited |= grid.Slider("Contrast", settings.contrast, defaults.contrast, 0.5f, 1.5f, "%.2f", false,
                                      "Around middle grey, in log space");
                return edited;
            },
            reset(&RS::tonemapper, &RS::whiteBalanceKelvin, &RS::whiteBalanceTint, &RS::saturation, &RS::contrast));

        changed |= Category("Material Quality", Icon::Model, nullptr, false,
            [&] {
                PropertyGrid grid("MaterialQuality");
                bool edited = grid.Bool("Specular anti-aliasing", settings.specularAntiAliasing,
                                        defaults.specularAntiAliasing,
                                        "Widens roughness where normals vary within a pixel, so highlights do not sparkle");
                edited |= grid.Bool("Multiple scattering", settings.multiScatterSpecular, defaults.multiScatterSpecular,
                                    "Restores the energy single-scatter GGX loses on rough metals");
                return edited;
            },
            reset(&RS::specularAntiAliasing, &RS::multiScatterSpecular));

        if (widgets::SectionHeader("Lights", Icon::PointLight, nullptr, nullptr, false).open)
        {
            PropertyGrid grid("Lights");
            grid.ReadOnly("Lights", "%u", stats.scene.lights);
            grid.ReadOnly("With shadows", "%u", stats.scene.shadowedLights);
            grid.ReadOnly("Shadow views", "%u (%u draws)", stats.scene.shadowViews, stats.scene.shadowDraws);
            grid.ReadOnly("Light grid", "16 x 9 x 24, 128 per cluster");
        }

        if (changed)
            context.document.MarkEdited("Render Settings");
    }
}
