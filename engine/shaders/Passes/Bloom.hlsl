#include "Common.hlsli"

// Physically based bloom (Jimenez 2014, "Next Generation Post Processing in Call of Duty: AW"):
// no threshold; a chain of 13-tap downsamples, then 3x3 tent upsamples that add each level back.
// The tonemapper mixes a small share of the result into the image, so every bright pixel glows a
// little, in proportion to its energy.

// Mirrors BloomConstants in postprocess/Bloom.cpp.
struct BloomConstants
{
    uint sourceIndex;      // the larger level (downsample) or the smaller level (upsample)
    uint addIndex;         // upsample: the same-size downsample level added back
    uint outputUav;
    uint karisAverage;     // first downsample: weight samples by 1 / (1 + luma) against fireflies
    float2 outputSize;
    float2 sourceTexelSize;
};

ConstantBuffer<BloomConstants> Constants : register(b0);

float3 Sample(Texture2D<float4> source, float2 uv)
{
    return source.SampleLevel(LinearClamp, uv, 0).rgb;
}

float KarisWeight(float3 color)
{
    return 1.0 / (1.0 + Luminance(color));
}

[numthreads(8, 8, 1)]
void CSDownsample(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= (uint2)Constants.outputSize))
        return;

    Texture2D<float4> source = ResourceDescriptorHeap[Constants.sourceIndex];
    float2 uv = (id.xy + 0.5) / Constants.outputSize;
    float2 t = Constants.sourceTexelSize;

    float3 a = Sample(source, uv + t * float2(-2, -2));
    float3 b = Sample(source, uv + t * float2(0, -2));
    float3 c = Sample(source, uv + t * float2(2, -2));
    float3 d = Sample(source, uv + t * float2(-2, 0));
    float3 e = Sample(source, uv);
    float3 f = Sample(source, uv + t * float2(2, 0));
    float3 g = Sample(source, uv + t * float2(-2, 2));
    float3 h = Sample(source, uv + t * float2(0, 2));
    float3 i = Sample(source, uv + t * float2(2, 2));
    float3 j = Sample(source, uv + t * float2(-1, -1));
    float3 k = Sample(source, uv + t * float2(1, -1));
    float3 l = Sample(source, uv + t * float2(-1, 1));
    float3 m = Sample(source, uv + t * float2(1, 1));

    // Five overlapping 2x2 boxes: the center one weighted 0.5, the corner ones 0.125 each.
    float3 boxes[5] = { (j + k + l + m) * 0.25, (a + b + d + e) * 0.25, (b + c + e + f) * 0.25,
                        (d + e + g + h) * 0.25, (e + f + h + i) * 0.25 };
    float boxWeights[5] = { 0.5, 0.125, 0.125, 0.125, 0.125 };

    float3 result = 0.0;
    float total = 0.0;

    [unroll]
    for (int box = 0; box < 5; ++box)
    {
        float weight = boxWeights[box] * (Constants.karisAverage ? KarisWeight(boxes[box]) : 1.0);
        result += boxes[box] * weight;
        total += weight;
    }

    RWTexture2D<float4> output = ResourceDescriptorHeap[Constants.outputUav];
    output[id.xy] = float4(result / total, 1.0);
}

[numthreads(8, 8, 1)]
void CSUpsample(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= (uint2)Constants.outputSize))
        return;

    Texture2D<float4> smaller = ResourceDescriptorHeap[Constants.sourceIndex];
    Texture2D<float4> sameSize = ResourceDescriptorHeap[Constants.addIndex];
    float2 uv = (id.xy + 0.5) / Constants.outputSize;
    float2 t = Constants.sourceTexelSize;

    // 3x3 tent filter over the smaller level.
    float3 blurred = Sample(smaller, uv + t * float2(-1, -1)) + Sample(smaller, uv + t * float2(1, -1)) +
                     Sample(smaller, uv + t * float2(-1, 1)) + Sample(smaller, uv + t * float2(1, 1));
    blurred += 2.0 * (Sample(smaller, uv + t * float2(0, -1)) + Sample(smaller, uv + t * float2(-1, 0)) +
                      Sample(smaller, uv + t * float2(1, 0)) + Sample(smaller, uv + t * float2(0, 1)));
    blurred += 4.0 * Sample(smaller, uv);
    blurred /= 16.0;

    RWTexture2D<float4> output = ResourceDescriptorHeap[Constants.outputUav];
    output[id.xy] = float4(sameSize[id.xy].rgb + blurred, 1.0);
}
