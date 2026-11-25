#ifndef ATMOS_SCENE_TYPES_HLSLI
#define ATMOS_SCENE_TYPES_HLSLI

// Per-draw and material data written by GpuScene (graphics/GpuScene.h), without any bindings, so
// raster passes (Scene/SceneData.hlsli) and ray-tracing passes can both use it.

// Mirrors DrawData in graphics/GpuScene.h.
struct DrawData
{
    float4x4 world;
    float4x4 normalMatrix;
    float4x4 previousWorld;  // previous frame's world, for motion vectors
    uint materialIndex;
    uint3 padding;
};

// Mirrors MaterialGpuData in graphics/Material.h.
struct MaterialData
{
    float4 baseColorFactor;
    float3 emissiveFactor;
    float alphaCutoff;
    float metallicFactor;
    float roughnessFactor;
    uint baseColorTexture;
    uint normalTexture;
    uint metallicRoughnessTexture;
    uint occlusionTexture;
    uint emissiveTexture;
    uint padding;
};

static const uint PositionStride = 12;   // float3
static const uint AttributeStride = 36;  // float3 normal + float4 tangent + float2 uv

struct VertexAttributes
{
    float3 normal;
    float4 tangent;
    float2 uv;
};

float3 LoadPositionFrom(uint bufferIndex, uint vertexId)
{
    ByteAddressBuffer positions = ResourceDescriptorHeap[bufferIndex];
    return asfloat(positions.Load3(vertexId * PositionStride));
}

VertexAttributes LoadAttributesFrom(uint bufferIndex, uint vertexId)
{
    ByteAddressBuffer attributes = ResourceDescriptorHeap[bufferIndex];
    uint offset = vertexId * AttributeStride;

    VertexAttributes result;
    result.normal = asfloat(attributes.Load3(offset));
    result.tangent = asfloat(attributes.Load4(offset + 12));
    result.uv = asfloat(attributes.Load2(offset + 28));
    return result;
}

#endif
