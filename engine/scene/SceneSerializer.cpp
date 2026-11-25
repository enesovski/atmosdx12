#include "scene/SceneSerializer.h"
#include "core/StringUtils.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <span>
#include <string_view>
#include <type_traits>
#include <stdexcept>

using nlohmann::json;

namespace atmos
{
    namespace
    {
        // 2 added "active", "renderSettings" and "cameraBookmarks"; version 1 files still load.
        constexpr int FormatVersion = 2;
        constexpr int OldestReadableVersion = 1;

        json ToJson(const DirectX::XMFLOAT3& value)
        {
            return json::array({ value.x, value.y, value.z });
        }

        DirectX::XMFLOAT3 ReadFloat3(const json& node, const char* key, DirectX::XMFLOAT3 fallback)
        {
            if (!node.contains(key))
                return fallback;

            const json& value = node.at(key);
            return { value.at(0).get<float>(), value.at(1).get<float>(), value.at(2).get<float>() };
        }

        LightComponent ReadLight(const json& node)
        {
            LightComponent light;
            light.type = node.value("type", std::string("point")) == "spot" ? LightType::Spot : LightType::Point;
            light.color = ReadFloat3(node, "color", light.color);
            light.intensity = node.value("intensity", light.intensity);
            light.range = node.value("range", light.range);
            light.innerConeDegrees = node.value("innerConeDegrees", light.innerConeDegrees);
            light.outerConeDegrees = node.value("outerConeDegrees", light.outerConeDegrees);
            light.castsShadows = node.value("castsShadows", light.castsShadows);
            light.sourceRadius = node.value("sourceRadius", light.sourceRadius);
            return light;
        }

        json WriteLight(const LightComponent& light)
        {
            json node = {
                { "type", light.type == LightType::Spot ? "spot" : "point" },
                { "color", ToJson(light.color) },
                { "intensity", light.intensity },
                { "range", light.range },
                { "castsShadows", light.castsShadows },
                { "sourceRadius", light.sourceRadius },
            };

            if (light.type == LightType::Spot)
            {
                node["innerConeDegrees"] = light.innerConeDegrees;
                node["outerConeDegrees"] = light.outerConeDegrees;
            }

            return node;
        }

        ReflectionProbeComponent ReadReflectionProbe(const json& node)
        {
            ReflectionProbeComponent probe;
            probe.extents = ReadFloat3(node, "extents", probe.extents);
            probe.boxOffset = ReadFloat3(node, "boxOffset", probe.boxOffset);
            probe.blendDistance = node.value("blendDistance", probe.blendDistance);
            probe.intensity = node.value("intensity", probe.intensity);
            return probe;
        }

        json WriteReflectionProbe(const ReflectionProbeComponent& probe)
        {
            return {
                { "extents", ToJson(probe.extents) },
                { "boxOffset", ToJson(probe.boxOffset) },
                { "blendDistance", probe.blendDistance },
                { "intensity", probe.intensity },
            };
        }

        std::string ToGenericUtf8(const std::filesystem::path& path)
        {
            return ToUtf8(path.generic_wstring());
        }

        SceneCamera ReadCamera(const json& node, SceneCamera camera)
        {
            camera.position = ReadFloat3(node, "position", camera.position);
            camera.yawDegrees = node.value("yawDegrees", camera.yawDegrees);
            camera.pitchDegrees = node.value("pitchDegrees", camera.pitchDegrees);
            camera.fovDegrees = node.value("fovDegrees", camera.fovDegrees);
            return camera;
        }

        json WriteCamera(const SceneCamera& camera)
        {
            return {
                { "position", ToJson(camera.position) },
                { "yawDegrees", camera.yawDegrees },
                { "pitchDegrees", camera.pitchDegrees },
                { "fovDegrees", camera.fovDegrees },
            };
        }

        // Enum keys, indexed by the enum's value.
        constexpr const char* ShadowFilterKeys[] = { "hard", "pcf" };
        constexpr const char* AntiAliasingKeys[] = { "none", "taa" };
        constexpr const char* ExposureModeKeys[] = { "manual", "auto" };
        constexpr const char* TonemapperKeys[] = { "agx", "agx-punchy", "aces" };

        // Every saved setting and its key; reading and writing both walk this list.
        template <typename Settings, typename Visitor>
        void VisitRenderSettings(Settings& s, Visitor&& field)
        {
            field("antiAliasing", s.antiAliasing, AntiAliasingKeys);
            field("sunShadows", s.sunShadows);
            field("shadowDistance", s.shadowDistance);
            field("cascadeSplitLambda", s.cascadeSplitLambda);
            field("cascadeResolution", s.cascadeResolution);
            field("shadowFilter", s.shadowFilter, ShadowFilterKeys);
            field("shadowNormalOffset", s.shadowNormalOffset);
            field("localShadows", s.localShadows);
            field("maxShadowedLights", s.maxShadowedLights);
            field("imageBasedLighting", s.imageBasedLighting);
            field("ambientIntensity", s.ambientIntensity);
            field("reflectionIntensity", s.reflectionIntensity);
            field("ambientOcclusion", s.ambientOcclusion);
            field("aoRadius", s.aoRadius);
            field("aoPower", s.aoPower);
            field("specularOcclusion", s.specularOcclusion);
            field("screenSpaceReflections", s.screenSpaceReflections);
            field("ssrMaxRoughness", s.ssrMaxRoughness);
            field("ssrThickness", s.ssrThickness);
            field("reflectionProbes", s.reflectionProbes);
            field("contactShadows", s.contactShadows);
            field("contactShadowLength", s.contactShadowLength);
            field("rayTracedShadows", s.rayTracedShadows);
            field("rayTracedAmbientOcclusion", s.rayTracedAmbientOcclusion);
            field("rayTracedReflections", s.rayTracedReflections);
            field("rtReflectionMaxRoughness", s.rtReflectionMaxRoughness);
            field("rtDenoiser", s.rtDenoiser);
            field("globalIllumination", s.globalIllumination);
            field("giProbeSpacing", s.giProbeSpacing);
            field("giRaysPerProbe", s.giRaysPerProbe);
            field("giHysteresis", s.giHysteresis);
            field("giProbeRelocation", s.giProbeRelocation);
            field("screenSpaceGlobalIllumination", s.screenSpaceGlobalIllumination);
            field("pathTracerMaxBounces", s.pathTracerMaxBounces);
            field("pathTracerMaxSamples", s.pathTracerMaxSamples);
            field("specularAntiAliasing", s.specularAntiAliasing);
            field("multiScatterSpecular", s.multiScatterSpecular);
            field("exposureMode", s.exposureMode, ExposureModeKeys);
            field("exposureCompensation", s.exposureCompensation);
            field("autoExposureMinEV", s.autoExposureMinEV);
            field("autoExposureMaxEV", s.autoExposureMaxEV);
            field("exposureSpeedUp", s.exposureSpeedUp);
            field("exposureSpeedDown", s.exposureSpeedDown);
            field("bloom", s.bloom);
            field("bloomIntensity", s.bloomIntensity);
            field("tonemapper", s.tonemapper, TonemapperKeys);
            field("whiteBalanceKelvin", s.whiteBalanceKelvin);
            field("whiteBalanceTint", s.whiteBalanceTint);
            field("saturation", s.saturation);
            field("contrast", s.contrast);
        }

        // Missing or unknown values keep their defaults, so old files always load.
        RenderSettings ReadRenderSettings(const json& node)
        {
            RenderSettings settings;
            VisitRenderSettings(settings, [&]<typename T>(const char* key, T& value, std::span<const char* const> names = {}) {
                if (!node.contains(key))
                    return;

                if constexpr (std::is_enum_v<T>)
                {
                    const std::string name = node.at(key).get<std::string>();
                    const auto found = std::ranges::find(names, std::string_view(name));

                    if (found != names.end())
                        value = static_cast<T>(found - names.begin());
                }
                else
                {
                    value = node.at(key).get<T>();
                }
            });
            return settings;
        }

        json WriteRenderSettings(const RenderSettings& settings)
        {
            json node = json::object();
            VisitRenderSettings(settings, [&]<typename T>(const char* key, const T& value, std::span<const char* const> names = {}) {
                if constexpr (std::is_enum_v<T>)
                    node[key] = names[static_cast<size_t>(value)];
                else
                    node[key] = value;
            });
            return node;
        }
    }

    Scene LoadScene(const std::filesystem::path& path)
    {
        std::ifstream stream(path);

        if (!stream)
            throw std::runtime_error("Failed to open scene " + ToUtf8(path.wstring()));

        const json root = json::parse(stream);

        const int version = root.value("version", 0);

        if (version < OldestReadableVersion || version > FormatVersion)
            throw std::runtime_error("Unsupported scene version in " + ToUtf8(path.wstring()));

        Scene scene;
        const std::filesystem::path baseDirectory = path.parent_path();

        if (root.contains("environment"))
        {
            const json& environment = root.at("environment");
            SceneEnvironment& target = scene.environment;
            target.sunAzimuthDegrees = environment.value("sunAzimuthDegrees", target.sunAzimuthDegrees);
            target.sunElevationDegrees = environment.value("sunElevationDegrees", target.sunElevationDegrees);
            target.sunIntensity = environment.value("sunIntensity", target.sunIntensity);
            target.sunAngularDiameterDegrees = environment.value("sunAngularDiameterDegrees", target.sunAngularDiameterDegrees);
            // Before exposure moved into the render settings it was a linear multiplier here.
            if (environment.contains("exposure"))
                scene.renderSettings.exposureCompensation = std::log2(std::max(environment.value("exposure", 1.0f), 1e-3f));
        }

        if (root.contains("camera"))
            scene.camera = ReadCamera(root.at("camera"), scene.camera);

        if (root.contains("renderSettings"))
        {
            const float migratedCompensation = scene.renderSettings.exposureCompensation;
            scene.renderSettings = ReadRenderSettings(root.at("renderSettings"));

            if (!root.at("renderSettings").contains("exposureCompensation"))
                scene.renderSettings.exposureCompensation = migratedCompensation;
        }

        for (const json& bookmark : root.value("cameraBookmarks", json::array()))
        {
            const size_t slot = bookmark.value("slot", size_t{ 0 });

            if (slot >= 1 && slot <= Scene::BookmarkCount)
                scene.cameraBookmarks[slot - 1] = ReadCamera(bookmark, {});
        }

        for (const json& node : root.value("entities", json::array()))
        {
            const int parent = node.value("parent", -1);

            if (parent >= static_cast<int>(scene.GetEntities().size()))
                throw std::runtime_error("Entity parent must come before the entity");

            const EntityId id = scene.CreateEntity(node.value("name", std::string("Entity")),
                                                   parent < 0 ? InvalidEntity : static_cast<EntityId>(parent));
            Entity& entity = scene.GetEntity(id);
            entity.transform.position = ReadFloat3(node, "position", entity.transform.position);
            entity.transform.rotationDegrees = ReadFloat3(node, "rotationDegrees", entity.transform.rotationDegrees);
            entity.transform.scale = ReadFloat3(node, "scale", entity.transform.scale);
            entity.active = node.value("active", true);

            if (node.contains("model"))
            {
                const std::filesystem::path relative = ToWide(node.at("model").get<std::string>());
                entity.model = ModelComponent{ .path = (baseDirectory / relative).lexically_normal() };
            }

            if (node.contains("light"))
                entity.light = ReadLight(node.at("light"));

            if (node.contains("reflectionProbe"))
                entity.reflectionProbe = ReadReflectionProbe(node.at("reflectionProbe"));
        }

        return scene;
    }

    void SaveScene(const Scene& scene, const std::filesystem::path& path)
    {
        const std::filesystem::path baseDirectory = std::filesystem::absolute(path).parent_path();

        json root;
        root["version"] = FormatVersion;
        root["environment"] = {
            { "sunAzimuthDegrees", scene.environment.sunAzimuthDegrees },
            { "sunElevationDegrees", scene.environment.sunElevationDegrees },
            { "sunIntensity", scene.environment.sunIntensity },
            { "sunAngularDiameterDegrees", scene.environment.sunAngularDiameterDegrees },
        };
        root["camera"] = WriteCamera(scene.camera);
        root["renderSettings"] = WriteRenderSettings(scene.renderSettings);

        json bookmarks = json::array();

        for (size_t i = 0; i < Scene::BookmarkCount; ++i)
        {
            if (!scene.cameraBookmarks[i])
                continue;

            json bookmark = WriteCamera(*scene.cameraBookmarks[i]);
            bookmark["slot"] = i + 1;
            bookmarks.push_back(std::move(bookmark));
        }

        if (!bookmarks.empty())
            root["cameraBookmarks"] = std::move(bookmarks);

        json entities = json::array();

        for (const Entity& entity : scene.GetEntities())
        {
            json node = {
                { "name", entity.name },
                { "parent", entity.parent == InvalidEntity ? -1 : static_cast<int>(entity.parent) },
                { "position", ToJson(entity.transform.position) },
                { "rotationDegrees", ToJson(entity.transform.rotationDegrees) },
                { "scale", ToJson(entity.transform.scale) },
            };

            if (!entity.active)
                node["active"] = false;

            if (entity.light)
                node["light"] = WriteLight(*entity.light);

            if (entity.reflectionProbe)
                node["reflectionProbe"] = WriteReflectionProbe(*entity.reflectionProbe);

            if (entity.model)
            {
                // relative() is empty across drives; fall back to the absolute path then.
                std::filesystem::path modelPath = std::filesystem::relative(entity.model->path, baseDirectory);
                node["model"] = ToGenericUtf8(modelPath.empty() ? entity.model->path : modelPath);
            }

            entities.push_back(std::move(node));
        }

        root["entities"] = std::move(entities);

        std::ofstream stream(path);

        if (!stream)
            throw std::runtime_error("Failed to write scene " + ToUtf8(path.wstring()));

        stream << root.dump(2) << '\n';
    }
}
