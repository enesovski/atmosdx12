#include "runtime/RenderSceneBuilder.h"
#include "runtime/AssetManager.h"
#include "graphics/RenderScene.h"
#include "scene/Scene.h"

using namespace DirectX;

namespace atmos
{
    namespace
    {
        void AddLight(const LightComponent& light, const XMFLOAT4X4& world, RenderScene& out)
        {
            const XMMATRIX matrix = XMLoadFloat4x4(&world);

            RenderLight& renderLight = out.lights.emplace_back();
            renderLight.type = light.type == LightType::Spot ? RenderLightType::Spot : RenderLightType::Point;
            XMStoreFloat3(&renderLight.position, matrix.r[3]);
            XMStoreFloat3(&renderLight.direction, XMVector3Normalize(matrix.r[2]));
            renderLight.color = light.color;
            renderLight.intensity = light.intensity;
            renderLight.range = light.range;
            renderLight.innerConeDegrees = light.innerConeDegrees;
            renderLight.outerConeDegrees = light.outerConeDegrees;
            renderLight.castsShadows = light.castsShadows;
            renderLight.sourceRadius = light.sourceRadius;
        }
    }

    void RequestSceneAssets(Scene& scene, AssetManager& assets)
    {
        for (Entity& entity : scene.GetEntities())
        {
            if (entity.model && !entity.model->handle.IsValid())
                entity.model->handle = assets.LoadModel(entity.model->path);
        }
    }

    void BuildRenderScene(const Scene& scene, const AssetManager& assets, RenderScene& out)
    {
        out.sky.sunAzimuthDegrees = scene.environment.sunAzimuthDegrees;
        out.sky.sunElevationDegrees = scene.environment.sunElevationDegrees;
        out.sky.sunIntensity = scene.environment.sunIntensity;
        out.sky.sunAngularDiameterDegrees = scene.environment.sunAngularDiameterDegrees;
        out.settings = scene.renderSettings;
        out.meshInstances.clear();
        out.lights.clear();
        out.reflectionProbes.clear();

        const AssetStats stats = assets.GetStats();
        out.assetRevision = stats.modelsReady + stats.modelsFailed + stats.texturesReady + stats.texturesFailed;
        out.assetsLoading = stats.modelsLoading + stats.texturesLoading > 0;

        const std::vector<XMFLOAT4X4> worldMatrices = scene.ComputeWorldMatrices();
        const std::vector<bool> active = scene.ComputeActiveInHierarchy();
        const std::span<const Entity> entities = scene.GetEntities();

        for (size_t i = 0; i < entities.size(); ++i)
        {
            if (!active[i])
                continue;

            if (entities[i].light)
                AddLight(*entities[i].light, worldMatrices[i], out);

            if (entities[i].reflectionProbe)
            {
                const ReflectionProbeComponent& probe = *entities[i].reflectionProbe;
                const XMFLOAT3 position{ worldMatrices[i]._41, worldMatrices[i]._42, worldMatrices[i]._43 };
                out.reflectionProbes.push_back({
                    .entity = static_cast<uint32_t>(i),
                    .position = position,
                    .boxCenter = { position.x + probe.boxOffset.x, position.y + probe.boxOffset.y,
                                   position.z + probe.boxOffset.z },
                    .extents = probe.extents,
                    .blendDistance = probe.blendDistance,
                    .intensity = probe.intensity,
                });
            }

            if (!entities[i].model)
                continue;

            const LoadedModel* model = assets.GetModel(entities[i].model->handle);

            if (!model)
                continue;

            const XMMATRIX entityWorld = XMLoadFloat4x4(&worldMatrices[i]);

            for (const ModelInstance& instance : model->instances)
            {
                const Mesh* mesh = model->meshes[instance.meshIndex].get();

                if (!mesh)
                    continue;

                MeshInstance& meshInstance = out.meshInstances.emplace_back();
                meshInstance.mesh = mesh;
                meshInstance.materials = model->materialPointers;
                meshInstance.entity = static_cast<uint32_t>(i);
                XMStoreFloat4x4(&meshInstance.world, XMLoadFloat4x4(&instance.transform) * entityWorld);
            }
        }
    }
}
