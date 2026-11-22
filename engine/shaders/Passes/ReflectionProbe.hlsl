#include "Lighting/BRDF.hlsli"
#include "Lighting/Sampling.hlsli"

// Reflection-probe filtering (graphics/lighting/ReflectionProbes.cpp):
//   CSCopyFace    one rendered face into the raw capture cube (mip 0)
//   CSDownsample  the capture's mip chain, 2x2 box per face
//   CSPrefilter   GGX-prefiltered mip of the probe's cube in the array, with filtered importance
//                 sampling (Krivanek & Colbert 2008): each sample reads the capture mip whose texel
//                 matches the sample's solid angle, so rough mips do not sparkle

// Mirrors ProbeConstants in ReflectionProbes.cpp.
struct ProbeConstants
{
    uint sourceIndex;
    uint outputUav;
    uint outputSize;
    uint sliceOffset;
    float roughness;
    uint sourceSize;
    uint sourceMipCount;
    uint padding;
};

ConstantBuffer<ProbeConstants> Constants : register(b0);

static const float MaxRadiance = 60000.0;  // half-float range

[numthreads(8, 8, 1)]
void CSCopyFace(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= Constants.outputSize))
        return;

    Texture2D<float4> source = ResourceDescriptorHeap[Constants.sourceIndex];
    RWTexture2DArray<float4> output = ResourceDescriptorHeap[Constants.outputUav];

    float3 color = source[id.xy].rgb;
    color = any(isnan(color)) ? 0.0 : min(color, MaxRadiance);
    output[uint3(id.xy, Constants.sliceOffset)] = float4(color, 1.0);
}

[numthreads(8, 8, 1)]
void CSDownsample(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= Constants.outputSize))
        return;

    RWTexture2DArray<float4> source = ResourceDescriptorHeap[Constants.sourceIndex];
    RWTexture2DArray<float4> output = ResourceDescriptorHeap[Constants.outputUav];
    uint2 base = id.xy * 2;

    float4 sum = source[uint3(base, id.z)] + source[uint3(base + uint2(1, 0), id.z)] +
                 source[uint3(base + uint2(0, 1), id.z)] + source[uint3(base + uint2(1, 1), id.z)];
    output[id] = sum * 0.25;
}

[numthreads(8, 8, 1)]
void CSPrefilter(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= Constants.outputSize))
        return;

    TextureCube<float4> source = ResourceDescriptorHeap[Constants.sourceIndex];
    RWTexture2DArray<float4> output = ResourceDescriptorHeap[Constants.outputUav];
    float3 normal = GetCubeDirection(id.z, (id.xy + 0.5) / Constants.outputSize);
    uint slice = Constants.sliceOffset + id.z;

    if (Constants.roughness <= 0.0)
    {
        output[uint3(id.xy, slice)] = float4(source.SampleLevel(LinearClamp, normal, 0).rgb, 1.0);
        return;
    }

    static const uint SampleCount = 64;
    float alpha = Constants.roughness * Constants.roughness;
    float texelSolidAngle = 4.0 * PI / (6.0 * Constants.sourceSize * Constants.sourceSize);
    float3 color = 0.0;
    float weight = 0.0;

    // Split-sum assumption: view = normal = reflection direction.
    for (uint i = 0; i < SampleCount; ++i)
    {
        float3 halfVector = ImportanceSampleGGX(Hammersley(i, SampleCount), normal, Constants.roughness);
        float NoH = saturate(dot(normal, halfVector));
        float3 lightDirection = 2.0 * NoH * halfVector - normal;
        float NoL = saturate(dot(normal, lightDirection));

        if (NoL <= 0.0)
            continue;

        // pdf of the light direction: D(h) NoH / (4 VoH), with VoH = NoH here.
        float pdf = D_GGX(NoH, alpha) / 4.0;
        float sampleSolidAngle = 1.0 / (SampleCount * pdf + 1e-6);
        float mip = clamp(0.5 * log2(sampleSolidAngle / texelSolidAngle) + 1.0, 0.0, Constants.sourceMipCount - 1.0);

        color += source.SampleLevel(LinearClamp, lightDirection, mip).rgb * NoL;
        weight += NoL;
    }

    output[uint3(id.xy, slice)] = float4(color / max(weight, 1e-4), 1.0);
}
