#ifndef ATMOS_SCENE_DATA_HLSLI
#define ATMOS_SCENE_DATA_HLSLI

#include "Common.hlsli"
#include "Scene/SceneTypes.hlsli"
#include "Scene/ViewData.hlsli"

// Per-draw data written by GpuScene (graphics/GpuScene.h) and fetched through bindless indices.

// Mirrors MeshRootConstants in graphics/GpuScene.h.
struct MeshRootConstants
{
    uint drawIndex;
    uint drawBufferIndex;
    uint materialBufferIndex;
    uint positionBufferIndex;
    uint attributeBufferIndex;
    uint viewBufferIndex;
    uint viewIndex;
};

ConstantBuffer<MeshRootConstants> Draw : register(b0);

DrawData LoadDrawData()
{
    StructuredBuffer<DrawData> draws = ResourceDescriptorHeap[Draw.drawBufferIndex];
    return draws[Draw.drawIndex];
}

MaterialData LoadMaterial(uint materialIndex)
{
    StructuredBuffer<MaterialData> materials = ResourceDescriptorHeap[Draw.materialBufferIndex];
    return materials[materialIndex];
}

float3 LoadPosition(uint vertexId)
{
    return LoadPositionFrom(Draw.positionBufferIndex, vertexId);
}

VertexAttributes LoadAttributes(uint vertexId)
{
    return LoadAttributesFrom(Draw.attributeBufferIndex, vertexId);
}

// Every pass of the same view must produce bit-identical depth (EQUAL test after the prepass).
float4 TransformToClip(float3 localPosition, float4x4 world)
{
    ViewData view = LoadView(Draw.viewBufferIndex, Draw.viewIndex);
    precise float4 worldPosition = mul(float4(localPosition, 1.0), world);
    precise float4 clipPosition = mul(worldPosition, view.viewProjection);
    return clipPosition;
}

// The view's mip bias sharpens textures while TAA accumulates sub-pixel detail.
float4 SampleMaterialTexture(uint textureIndex, float2 uv)
{
    Texture2D<float4> texture = ResourceDescriptorHeap[textureIndex];
    return texture.SampleBias(AnisotropicWrap, uv, View.textureMipBias);
}

#endif
