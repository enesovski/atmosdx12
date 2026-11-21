#include "Common.hlsli"

// Histogram auto exposure (Unreal's eye adaptation):
//   CSClear      zero the 256-bin histogram
//   CSHistogram  bin every pixel's log2 luminance
//   CSAdapt      average the bins between the percentiles (the brighter half), adapt toward it and
//                write the exposure multiplier the tonemapper uses
// State buffer (persistent, raw): [0] adapted log2 luminance, [1] exposure, [2] target log2 luminance.

// Mirrors AutoExposureConstants in postprocess/AutoExposure.cpp.
struct AutoExposureConstants
{
    uint inputIndex;
    uint histogramUav;
    uint stateUav;
    uint mode;              // 0 manual, 1 auto
    uint2 inputSize;
    float compensation;     // stops
    float deltaSeconds;
    float minEV;            // clamp of the adapted average, log2 luminance
    float maxEV;
    float speedUp;
    float speedDown;
    uint reset;
};

ConstantBuffer<AutoExposureConstants> Constants : register(b0);

static const uint BinCount = 256;
static const float HistogramMinLog = -12.0;  // bin 0 holds everything darker, including black
static const float HistogramLogRange = 24.0;
static const float LowPercentile = 0.50;
static const float HighPercentile = 0.95;
static const float MiddleGrey = 0.18;

groupshared uint Bins[BinCount];

uint GetBin(float3 color)
{
    float luminance = Luminance(color);

    if (luminance < 1e-5)
        return 0;

    float t = saturate((log2(luminance) - HistogramMinLog) / HistogramLogRange);
    return uint(t * (BinCount - 2)) + 1;
}

float GetBinLog(uint bin)
{
    return HistogramMinLog + (bin - 0.5) / (BinCount - 2) * HistogramLogRange;
}

[numthreads(BinCount, 1, 1)]
void CSClear(uint index : SV_GroupIndex)
{
    RWByteAddressBuffer histogram = ResourceDescriptorHeap[Constants.histogramUav];
    histogram.Store(index * 4, 0);
}

[numthreads(16, 16, 1)]
void CSHistogram(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex)
{
    Bins[index] = 0;
    GroupMemoryBarrierWithGroupSync();

    if (all(id.xy < Constants.inputSize))
    {
        Texture2D<float4> input = ResourceDescriptorHeap[Constants.inputIndex];
        InterlockedAdd(Bins[GetBin(input[id.xy].rgb)], 1);
    }

    GroupMemoryBarrierWithGroupSync();

    if (Bins[index] > 0)
    {
        RWByteAddressBuffer histogram = ResourceDescriptorHeap[Constants.histogramUav];
        histogram.InterlockedAdd(index * 4, Bins[index]);
    }
}

[numthreads(1, 1, 1)]
void CSAdapt()
{
    RWByteAddressBuffer histogram = ResourceDescriptorHeap[Constants.histogramUav];
    RWByteAddressBuffer state = ResourceDescriptorHeap[Constants.stateUav];

    if (Constants.mode == 0)
    {
        state.Store3(0, asuint(float3(0.0, exp2(Constants.compensation), 0.0)));
        return;
    }

    float total = 0.0;

    for (uint bin = 1; bin < BinCount; ++bin)
        total += histogram.Load(bin * 4);

    // Average of the samples between the percentiles: the brighter half of the image, minus the
    // brightest 5%, so large shadowed areas do not push exposure up until lit surfaces blow out.
    float low = total * LowPercentile;
    float high = total * HighPercentile;
    float accumulated = 0.0;
    float weightedLog = 0.0;
    float weight = 0.0;

    for (uint i = 1; i < BinCount; ++i)
    {
        float count = histogram.Load(i * 4);
        float inside = clamp(accumulated + count, low, high) - clamp(accumulated, low, high);
        weightedLog += inside * GetBinLog(i);
        weight += inside;
        accumulated += count;
    }

    float target = weight > 0.0 ? weightedLog / weight : 0.0;
    target = clamp(target, Constants.minEV, Constants.maxEV);

    float adapted = asfloat(state.Load(0));
    bool invalid = Constants.reset || isnan(adapted) || isinf(adapted);

    if (invalid)
    {
        adapted = target;
    }
    else
    {
        float speed = target > adapted ? Constants.speedUp : Constants.speedDown;
        adapted += (target - adapted) * (1.0 - exp(-Constants.deltaSeconds * speed));
    }

    float exposure = MiddleGrey / exp2(adapted) * exp2(Constants.compensation);
    state.Store3(0, asuint(float3(adapted, exposure, target)));
}
