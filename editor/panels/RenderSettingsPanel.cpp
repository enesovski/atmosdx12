#include "panels/RenderSettingsPanel.h"
#include "EditorContext.h"
#include "widgets/PropertyGrid.h"
#include "widgets/Widgets.h"

#include "graphics/Renderer.h"

#include <array>

namespace atmos::editor
{
    namespace
    {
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

        // Right-click menu of a category header; returns true when the category was reset.
        bool ResetMenu(const char* id)
        {
            bool reset = false;

            if (ImGui::BeginPopup(id))
            {
                reset = ImGui::MenuItem("Reset to Defaults");
                ImGui::EndPopup();
            }

            return reset;
        }

        // Draws a settings category whose right-click menu resets it to `defaults` via `reset`.
        template <typename Body, typename Reset>
        bool Category(const char* label, const IconGlyph& icon, bool* enabled, const char* menuId, bool defaultOpen,
                      Body&& body, Reset&& reset)
        {
            const widgets::SectionState section = widgets::SectionHeader(label, icon, enabled, menuId, defaultOpen);
            bool changed = section.toggled;

            if (ResetMenu(menuId))
            {
                reset();
                changed = true;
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

    }

    RenderSettingsPanel::RenderSettingsPanel() : Panel("Render Settings", Icon::RenderSettings)
    {
    }

    void RenderSettingsPanel::DrawContent(EditorContext& context)
    {
        RenderSettings& settings = context.document.GetScene().renderSettings;
        const RenderSettings defaults;
        bool changed = false;

        // Quality preset
        {
            const int preset = FindPreset(settings);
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
        }

        ImGui::Spacing();

        // Anti-aliasing
        changed |= Category("Anti-Aliasing", Icon::Grid, nullptr, "AntiAliasingMenu", true,
            [&] {
                PropertyGrid grid("AntiAliasing");
                auto method = static_cast<uint32_t>(settings.antiAliasing);
                bool edited = grid.Enum("Method", method, AntiAliasingNames, static_cast<uint32_t>(defaults.antiAliasing),
                                        "TAA jitters every frame and accumulates; it also upsamples a lower screen "
                                        "percentage (viewport toolbar)");
                settings.antiAliasing = static_cast<AntiAliasing>(method);
                grid.ReadOnly("Screen percentage", "%.0f%% (viewport toolbar)", context.viewport.screenPercentage);
                return edited;
            },
            [&] { settings.antiAliasing = defaults.antiAliasing; });

        // Sun shadows
        {
            const widgets::SectionState section =
                widgets::SectionHeader("Sun Shadows", Icon::Sun, &settings.sunShadows, "SunShadowsMenu");
            changed |= section.toggled;

            if (ResetMenu("SunShadowsMenu"))
            {
                settings.sunShadows = defaults.sunShadows;
                settings.shadowDistance = defaults.shadowDistance;
                settings.cascadeSplitLambda = defaults.cascadeSplitLambda;
                settings.cascadeResolution = defaults.cascadeResolution;
                settings.shadowFilter = defaults.shadowFilter;
                settings.shadowNormalOffset = defaults.shadowNormalOffset;
                changed = true;
            }

            if (section.open)
            {
                ImGui::BeginDisabled(!settings.sunShadows);
                {
                    PropertyGrid grid("SunShadows");
                    changed |= grid.Slider("Distance", settings.shadowDistance, defaults.shadowDistance, 10.0f, 300.0f,
                                           "%.0f m", false, "How far from the camera the cascades reach");
                    changed |= grid.Slider("Cascade split", settings.cascadeSplitLambda, defaults.cascadeSplitLambda, 0.0f,
                                           1.0f, "%.2f", false, "0 = even splits, 1 = logarithmic (sharper near the camera)");
                    changed |= grid.Choice("Resolution", settings.cascadeResolution, CascadeResolutions,
                                           defaults.cascadeResolution, "Pixels per side of each of the 4 cascades");

                    auto filter = static_cast<uint32_t>(settings.shadowFilter);

                    if (grid.Enum("Filter", filter, ShadowFilterNames, static_cast<uint32_t>(defaults.shadowFilter)))
                    {
                        settings.shadowFilter = static_cast<ShadowFilter>(filter);
                        changed = true;
                    }

                    changed |= grid.Slider("Normal offset", settings.shadowNormalOffset, defaults.shadowNormalOffset, 0.0f,
                                           5.0f, "%.1f texels", false, "Pushes receivers along their normal to avoid acne");
                }

                ImGui::EndDisabled();
            }
        }

        // Local light shadows
        {
            const widgets::SectionState section =
                widgets::SectionHeader("Local Light Shadows", Icon::SpotLight, &settings.localShadows, "LocalShadowsMenu");
            changed |= section.toggled;

            if (ResetMenu("LocalShadowsMenu"))
            {
                settings.localShadows = defaults.localShadows;
                settings.maxShadowedLights = defaults.maxShadowedLights;
                changed = true;
            }

            if (section.open)
            {
                ImGui::BeginDisabled(!settings.localShadows);
                {
                    PropertyGrid grid("LocalShadows");
                    changed |= grid.UInt("Max shadowed lights", settings.maxShadowedLights, defaults.maxShadowedLights, 0, 16,
                                         "Shadow-casting lights nearest the camera get atlas tiles first");
                    grid.ReadOnly("Atlas", "4096 px, 512 px tiles");
                }

                ImGui::EndDisabled();
            }
        }

        // Contact shadows
        changed |= Category("Contact Shadows", Icon::Shadow, &settings.contactShadows, "ContactShadowsMenu", false,
            [&] {
                PropertyGrid grid("ContactShadows");
                return grid.Slider("Length", settings.contactShadowLength, defaults.contactShadowLength, 0.05f, 1.0f,
                                   "%.2f m", false,
                                   "How far each pixel marches toward the sun and shadowed lights in screen space");
            },
            [&] {
                settings.contactShadows = defaults.contactShadows;
                settings.contactShadowLength = defaults.contactShadowLength;
            });

        // Sky lighting
        {
            const widgets::SectionState section =
                widgets::SectionHeader("Sky Lighting", Icon::Globe, &settings.imageBasedLighting, "SkyLightingMenu");
            changed |= section.toggled;

            if (ResetMenu("SkyLightingMenu"))
            {
                settings.imageBasedLighting = defaults.imageBasedLighting;
                settings.ambientIntensity = defaults.ambientIntensity;
                settings.reflectionIntensity = defaults.reflectionIntensity;
                changed = true;
            }

            if (section.open)
            {
                ImGui::BeginDisabled(!settings.imageBasedLighting);
                {
                    PropertyGrid grid("SkyLighting");
                    changed |= grid.Slider("Diffuse intensity", settings.ambientIntensity, defaults.ambientIntensity, 0.0f,
                                           3.0f, "%.2f", false, "Scales the sky's diffuse (irradiance) lighting");
                    changed |= grid.Slider("Reflection intensity", settings.reflectionIntensity, defaults.reflectionIntensity,
                                           0.0f, 3.0f, "%.2f", false, "Scales the sky's specular reflections");
                }

                ImGui::EndDisabled();

                if (ImGui::Button((std::string(Icon::Refresh) + "  Recapture Sky").c_str()))
                    context.renderer.RequestSkyLightRecapture();

                widgets::Tooltip("The sky is captured automatically when the sun moves");
            }
        }

        // Ambient occlusion
        changed |= Category("Ambient Occlusion", Icon::Shadow, &settings.ambientOcclusion, "AmbientOcclusionMenu", true,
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
            [&] {
                settings.ambientOcclusion = defaults.ambientOcclusion;
                settings.aoRadius = defaults.aoRadius;
                settings.aoPower = defaults.aoPower;
                settings.specularOcclusion = defaults.specularOcclusion;
            });

        // Screen-space reflections
        changed |= Category("Screen-Space Reflections", Icon::Image, &settings.screenSpaceReflections, "SsrMenu", true,
            [&] {
                PropertyGrid grid("ScreenSpaceReflections");
                bool edited = grid.Slider("Max roughness", settings.ssrMaxRoughness, defaults.ssrMaxRoughness, 0.05f, 1.0f,
                                          "%.2f", false, "Rougher surfaces reflect probes and the sky only");
                edited |= grid.Slider("Thickness", settings.ssrThickness, defaults.ssrThickness, 0.01f, 2.0f, "%.2f m", false,
                                      "How far behind a surface a ray still counts as hitting it");
                return edited;
            },
            [&] {
                settings.screenSpaceReflections = defaults.screenSpaceReflections;
                settings.ssrMaxRoughness = defaults.ssrMaxRoughness;
                settings.ssrThickness = defaults.ssrThickness;
            });

        // Reflection probes
        {
            const widgets::SectionState section = widgets::SectionHeader("Reflection Probes", Icon::ReflectionProbe,
                                                                         &settings.reflectionProbes, "ProbesMenu");
            changed |= section.toggled;

            if (ResetMenu("ProbesMenu"))
            {
                settings.reflectionProbes = defaults.reflectionProbes;
                changed = true;
            }

            if (section.open)
            {
                ImGui::BeginDisabled(!settings.reflectionProbes);
                {
                    const RenderFrameStats& stats = context.renderer.GetFrameStats();
                    PropertyGrid grid("ReflectionProbes");
                    grid.ReadOnly("Captured", "%u (%u waiting)", stats.scene.reflectionProbes,
                                  stats.scene.reflectionProbesPending);
                    grid.ReadOnly("Resolution", "128 px, 16 probes max");
                }

                if (ImGui::Button((std::string(Icon::Refresh) + "  Recapture Probes").c_str()))
                    context.renderer.RequestReflectionProbeRecapture();

                widgets::Tooltip("Probes recapture by themselves when they move or the sun, lights or geometry change. "
                                 "Add one with Create > Reflection Probe");
                ImGui::EndDisabled();
            }
        }

        // Exposure
        changed |= Category("Exposure", Icon::Exposure, nullptr, "ExposureMenu", true,
            [&] {
                PropertyGrid grid("Exposure");
                auto mode = static_cast<uint32_t>(settings.exposureMode);
                bool edited = grid.Enum("Mode", mode, ExposureModeNames, static_cast<uint32_t>(defaults.exposureMode),
                                        "Auto adapts to the average brightness, like an eye");
                settings.exposureMode = static_cast<ExposureMode>(mode);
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
            [&] {
                settings.exposureMode = defaults.exposureMode;
                settings.exposureCompensation = defaults.exposureCompensation;
                settings.autoExposureMinEV = defaults.autoExposureMinEV;
                settings.autoExposureMaxEV = defaults.autoExposureMaxEV;
                settings.exposureSpeedUp = defaults.exposureSpeedUp;
                settings.exposureSpeedDown = defaults.exposureSpeedDown;
            });

        // Bloom
        changed |= Category("Bloom", Icon::Sun, &settings.bloom, "BloomMenu", true,
            [&] {
                PropertyGrid grid("Bloom");
                return grid.Slider("Intensity", settings.bloomIntensity, defaults.bloomIntensity, 0.0f, 1.0f, "%.2f", false,
                                   "Share of the blurred image mixed in; every bright pixel glows in proportion");
            },
            [&] {
                settings.bloom = defaults.bloom;
                settings.bloomIntensity = defaults.bloomIntensity;
            });

        // Tonemapping and color grading
        changed |= Category("Tonemapping & Color", Icon::Image, nullptr, "TonemapMenu", true,
            [&] {
                PropertyGrid grid("Tonemapping");
                auto tonemapper = static_cast<uint32_t>(settings.tonemapper);
                bool edited = grid.Enum("Tonemapper", tonemapper, TonemapperNames, static_cast<uint32_t>(defaults.tonemapper),
                                        "AgX: soft, hue-stable highlights (Blender). Punchy adds contrast and "
                                        "saturation. ACES: classic filmic contrast");
                settings.tonemapper = static_cast<Tonemapper>(tonemapper);
                edited |= grid.Slider("White balance", settings.whiteBalanceKelvin, defaults.whiteBalanceKelvin, 2000.0f,
                                      12000.0f, "%.0f K", false, "Light of this temperature renders as white");
                edited |= grid.Slider("Tint", settings.whiteBalanceTint, defaults.whiteBalanceTint, -1.0f, 1.0f, "%.2f",
                                      false, "Green (-) to magenta (+)");
                edited |= grid.Slider("Saturation", settings.saturation, defaults.saturation, 0.0f, 2.0f);
                edited |= grid.Slider("Contrast", settings.contrast, defaults.contrast, 0.5f, 1.5f, "%.2f", false,
                                      "Around middle grey, in log space");
                return edited;
            },
            [&] {
                settings.tonemapper = defaults.tonemapper;
                settings.whiteBalanceKelvin = defaults.whiteBalanceKelvin;
                settings.whiteBalanceTint = defaults.whiteBalanceTint;
                settings.saturation = defaults.saturation;
                settings.contrast = defaults.contrast;
            });

        // Material quality
        changed |= Category("Material Quality", Icon::Model, nullptr, "MaterialQualityMenu", false,
            [&] {
                PropertyGrid grid("MaterialQuality");
                bool edited = grid.Bool("Specular anti-aliasing", settings.specularAntiAliasing,
                                        defaults.specularAntiAliasing,
                                        "Widens roughness where normals vary within a pixel, so highlights do not sparkle");
                edited |= grid.Bool("Multiple scattering", settings.multiScatterSpecular, defaults.multiScatterSpecular,
                                    "Restores the energy single-scatter GGX loses on rough metals");
                return edited;
            },
            [&] {
                settings.specularAntiAliasing = defaults.specularAntiAliasing;
                settings.multiScatterSpecular = defaults.multiScatterSpecular;
            });

        // Light statistics
        if (widgets::SectionHeader("Lights", Icon::PointLight, nullptr, nullptr, false).open)
        {
            const RenderFrameStats& stats = context.renderer.GetFrameStats();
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
