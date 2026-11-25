#include "graphics/lighting/LightingTypes.h"

namespace atmos
{
    void DeclareLightingReads(RGBuilder& builder, const LightingResources& resources)
    {
        if (resources.cascadeShadowMap.IsValid())
            builder.ReadTexture(resources.cascadeShadowMap);

        if (resources.shadowAtlas.IsValid())
            builder.ReadTexture(resources.shadowAtlas);

        builder.ReadBuffer(resources.clusterLightCounts);
        builder.ReadBuffer(resources.clusterLightIndices);
        builder.ReadBuffer(resources.skyLight.irradianceSH);
        builder.ReadTexture(resources.skyLight.specularCube);
        builder.ReadTexture(resources.skyLight.brdfLut);

        if (resources.reflectionProbes.probeCount > 0)
            builder.ReadTexture(resources.reflectionProbes.cubeArray);

        if (resources.ddgi.IsValid())
        {
            builder.ReadTexture(resources.ddgi.irradiance);
            builder.ReadTexture(resources.ddgi.distance);
            builder.ReadBuffer(resources.ddgi.probeData);
        }
    }

    LightingConstants ResolveLightingConstants(const RGContext& context, const LightingResources& resources,
                                               LightingConstants constants)
    {
        constants.clusterLightCountsIndex = context.GetBuffer(resources.clusterLightCounts).GetSrvIndex();
        constants.clusterLightIndicesIndex = context.GetBuffer(resources.clusterLightIndices).GetSrvIndex();
        constants.irradianceSHIndex = context.GetBuffer(resources.skyLight.irradianceSH).GetSrvIndex();
        constants.specularCubeIndex = context.GetTexture(resources.skyLight.specularCube).GetSrvIndex();
        constants.brdfLutIndex = context.GetTexture(resources.skyLight.brdfLut).GetSrvIndex();
        constants.specularMipCount = static_cast<float>(resources.skyLight.specularMipCount);

        if (resources.cascadeShadowMap.IsValid())
            constants.cascadeShadowMapIndex = context.GetTexture(resources.cascadeShadowMap).GetSrvIndex();
        else
            constants.sunShadowsEnabled = 0;

        if (resources.shadowAtlas.IsValid())
            constants.shadowAtlasIndex = context.GetTexture(resources.shadowAtlas).GetSrvIndex();
        else
            constants.localShadowsEnabled = 0;

        if (resources.reflectionProbes.probeCount > 0)
        {
            constants.probeBufferIndex = resources.reflectionProbes.probeBufferIndex;
            constants.probeCubeArrayIndex = context.GetTexture(resources.reflectionProbes.cubeArray).GetSrvIndex();
            constants.probeCount = resources.reflectionProbes.probeCount;
        }
        else
        {
            constants.probeBufferIndex = NoResource;
            constants.probeCubeArrayIndex = NoResource;
            constants.probeCount = 0;
        }

        if (resources.ddgi.IsValid() && constants.ddgiEnabled)
        {
            constants.ddgiIrradianceIndex = context.GetTexture(resources.ddgi.irradiance).GetSrvIndex();
            constants.ddgiDistanceIndex = context.GetTexture(resources.ddgi.distance).GetSrvIndex();
            constants.ddgiProbeDataIndex = context.GetBuffer(resources.ddgi.probeData).GetSrvIndex();
        }
        else
        {
            constants.ddgiEnabled = 0;
        }

        return constants;
    }
}
