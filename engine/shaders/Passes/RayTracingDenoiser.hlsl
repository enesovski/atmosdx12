#include "Common.hlsli"
#include "Scene/GBuffer.hlsli"

// Denoiser for one-ray-per-pixel signals in [0, 1] per channel (RT shadows, RT AO), after SVGF
// (Schied et al. 2017) without the variance guide:
//   CSTemporal  reprojects the accumulated history with the motion vectors, rejects it where the
//               depth no longer matches, and blends in the new frame by 1 / history length
//   CSAtrous    edge-aware 3x3 a-trous filter (Dammertz 2010); run with steps 1, 2 and 4. Depth and
//               normal differences stop it at edges, and it filters less as the history grows
// The temporal output is next frame's history, so the spatial filter never feeds back.

// Mirrors DenoiserConstants in RayTracingDenoiser.cpp.
struct DenoiserConstants
{
    uint depthIndex;
    uint normalIndex;      // GBuffer B
    uint velocityIndex;
    uint inputIndex;       // noisy signal (temporal) or previous iteration (a-trous)
    uint historyIndex;     // previous accumulated signal
    uint historyMetaIndex; // previous (history length, linear depth)
    uint metaIndex;        // this frame's (history length, linear depth), for the a-trous passes
    uint outputUav;
    uint metaUav;
    uint stepSize;
    uint flags;
    float outputPower;     // a-trous: raises w to this power (RT AO's visibility exponent); 1 = none
};

ConstantBuffer<DenoiserConstants> Constants : register(b0);

// Mirrors DenoiserFlags in RayTracingDenoiser.cpp.
static const uint DenoiserFlagResetHistory = 1u << 0;

static const float MaxHistoryLength = 32.0;

[numthreads(8, 8, 1)]
void CSTemporal(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(View.viewportSize)))
        return;

    Texture2D<float4> input = ResourceDescriptorHeap[Constants.inputIndex];
    RWTexture2D<float4> output = ResourceDescriptorHeap[Constants.outputUav];
    RWTexture2D<float2> meta = ResourceDescriptorHeap[Constants.metaUav];
    Texture2D<float> depthTexture = ResourceDescriptorHeap[Constants.depthIndex];

    float4 current = input[id.xy];
    float depth = depthTexture[id.xy];
    float linearDepth = depth > 0.0 ? GetLinearDepth(depth) : 0.0;

    if (depth <= 0.0 || (Constants.flags & DenoiserFlagResetHistory))
    {
        output[id.xy] = current;
        meta[id.xy] = float2(1.0, linearDepth);
        return;
    }

    // Where this surface was last frame, and how far from the camera it should have been.
    float2 uv = (id.xy + 0.5) * View.inverseViewportSize;
    Texture2D<float2> velocity = ResourceDescriptorHeap[Constants.velocityIndex];
    float2 previousUv = uv - velocity[id.xy];
    float3 position = ReconstructWorldPosition(uv, depth);
    float expectedDepth = mul(float4(position, 1.0), View.previousViewProjection).w;

    float historyLength = 0.0;
    float4 history = 0.0;

    if (all(previousUv > 0.0) && all(previousUv < 1.0))
    {
        // Bilinear over the 2x2 history texels around the reprojected point, keeping only taps that
        // saw the same surface (nearest-texel history drifts and swims under camera motion).
        Texture2D<float4> historyTexture = ResourceDescriptorHeap[Constants.historyIndex];
        Texture2D<float2> historyMeta = ResourceDescriptorHeap[Constants.historyMetaIndex];
        float2 position = previousUv * View.viewportSize - 0.5;
        int2 base = int2(floor(position));
        float2 f = position - base;
        int2 maxPixel = int2(View.viewportSize) - 1;
        float weightSum = 0.0;

        [unroll]
        for (uint i = 0; i < 4; ++i)
        {
            int2 offset = int2(i & 1, i >> 1);
            int2 texel = clamp(base + offset, 0, maxPixel);
            float2 previousMeta = historyMeta[texel];

            if (abs(previousMeta.y - expectedDepth) >= 0.05 * expectedDepth)
                continue;

            float2 bilinear = lerp(1.0 - f, f, float2(offset));
            float weight = bilinear.x * bilinear.y;
            history += historyTexture[texel] * weight;
            historyLength += previousMeta.x * weight;
            weightSum += weight;
        }

        if (weightSum > 1e-3)
        {
            history /= weightSum;
            historyLength /= weightSum;
        }
        else
        {
            history = 0.0;
            historyLength = 0.0;
        }
    }

    historyLength = min(historyLength + 1.0, MaxHistoryLength);
    output[id.xy] = lerp(history, current, 1.0 / historyLength);
    meta[id.xy] = float2(historyLength, linearDepth);
}

[numthreads(8, 8, 1)]
void CSAtrous(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(View.viewportSize)))
        return;

    Texture2D<float4> input = ResourceDescriptorHeap[Constants.inputIndex];
    Texture2D<float2> meta = ResourceDescriptorHeap[Constants.metaIndex];
    Texture2D<float4> normals = ResourceDescriptorHeap[Constants.normalIndex];
    RWTexture2D<float4> output = ResourceDescriptorHeap[Constants.outputUav];

    float4 center = input[id.xy];
    float2 centerMeta = meta[id.xy];

    if (centerMeta.y <= 0.0)
    {
        output[id.xy] = center;
        return;
    }

    float3 centerNormal = DecodeOctahedral(normals[id.xy].xy);
    static const float kernel[2] = { 0.5, 0.25 };
    int2 maxPixel = int2(View.viewportSize) - 1;
    float depthScale = -1.0 / (0.02 * centerMeta.y * Constants.stepSize);

    float4 sum = 0.0;
    float weightSum = 0.0;

    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            int2 pixel = clamp(int2(id.xy) + int2(x, y) * int(Constants.stepSize), 0, maxPixel);
            float sampleDepth = meta[pixel].y;
            float3 sampleNormal = DecodeOctahedral(normals[pixel].xy);

            // exp2 of the relative depth gap, and the normal cosine to the 32nd power by squaring.
            float depthWeight = sampleDepth > 0.0 ? exp2(abs(sampleDepth - centerMeta.y) * depthScale) : 0.0;
            float normalWeight = saturate(dot(centerNormal, sampleNormal));
            normalWeight *= normalWeight;
            normalWeight *= normalWeight;
            normalWeight *= normalWeight;
            normalWeight *= normalWeight;
            normalWeight *= normalWeight;

            float weight = kernel[abs(x)] * kernel[abs(y)] * depthWeight * normalWeight;
            sum += input[pixel] * weight;
            weightSum += weight;
        }
    }

    float4 filtered = weightSum > 1e-5 ? sum / weightSum : center;

    // A long history is already smooth: keep more of its detail.
    float strength = max(1.0 - centerMeta.x / MaxHistoryLength, 0.3);
    float4 result = lerp(center, filtered, strength);
    result.w = pow(saturate(result.w), Constants.outputPower);
    output[id.xy] = result;
}
