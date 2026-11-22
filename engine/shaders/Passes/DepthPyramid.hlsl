#include "Common.hlsli"

// Hi-Z pyramid (graphics/screenspace/DepthPyramid.cpp): R32G32 with the closest depth (max, reverse-Z)
// in x and the farthest (min) in y. Mip sizes halve exactly, so each texel covers a 2x2 cell.

// Mirrors DepthPyramidConstants in DepthPyramid.cpp.
struct DepthPyramidConstants
{
    uint sourceIndex;
    uint outputUav;
    uint sourceWidth;
    uint sourceHeight;
    uint outputWidth;
    uint outputHeight;
};

ConstantBuffer<DepthPyramidConstants> Constants : register(b0);

// Mip 0: the depth buffer, padded with depth 0 (sky) up to the pyramid's aligned size.
[numthreads(8, 8, 1)]
void CSCopyDepth(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(Constants.outputWidth, Constants.outputHeight)))
        return;

    Texture2D<float> depth = ResourceDescriptorHeap[Constants.sourceIndex];
    bool inside = all(id.xy < uint2(Constants.sourceWidth, Constants.sourceHeight));
    float value = inside ? depth[id.xy] : 0.0;

    RWTexture2D<float2> output = ResourceDescriptorHeap[Constants.outputUav];
    output[id.xy] = float2(value, value);
}

[numthreads(8, 8, 1)]
void CSDownsample(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(Constants.outputWidth, Constants.outputHeight)))
        return;

    RWTexture2D<float2> source = ResourceDescriptorHeap[Constants.sourceIndex];
    uint2 base = id.xy * 2;
    float2 a = source[base];
    float2 b = source[base + uint2(1, 0)];
    float2 c = source[base + uint2(0, 1)];
    float2 d = source[base + uint2(1, 1)];

    RWTexture2D<float2> output = ResourceDescriptorHeap[Constants.outputUav];
    output[id.xy] = float2(max(max(a.x, b.x), max(c.x, d.x)), min(min(a.y, b.y), min(c.y, d.y)));
}
