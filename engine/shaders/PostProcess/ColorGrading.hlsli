#ifndef ATMOS_COLOR_GRADING_HLSLI
#define ATMOS_COLOR_GRADING_HLSLI

#include "Common.hlsli"

// Display transforms from scene-linear (Rec.709 primaries) to display-linear [0, 1].

// Mirrors Tonemapper in scene/RenderSettings.h.
static const uint TonemapperAgX = 0;
static const uint TonemapperAgXPunchy = 1;
static const uint TonemapperAces = 2;

// AgX (Troy Sobotka; Blender 4's default view transform), in the polynomial fit by Benjamin
// Wrensch. Bright saturated colors desaturate toward white instead of skewing in hue.
float3 AgXContrast(float3 x)
{
    float3 x2 = x * x;
    float3 x4 = x2 * x2;
    return 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + 0.4298 * x2 + 0.1191 * x - 0.00232;
}

// Blender's AgX looks, applied in the encoded [0, 1] space: a power curve, then saturation.
float3 ApplyAgXLook(float3 color, float power, float saturation)
{
    float luma = Luminance(color);
    color = pow(color, power);
    return luma + saturation * (color - luma);
}

float3 TonemapAgX(float3 color, bool punchy)
{
    // Rows are the columns of the reference GLSL matrices, since mul(vector, matrix) is used.
    const float3x3 inset = float3x3(0.842479062253094, 0.0423282422610123, 0.0423756549057051,
                                    0.0784335999999992, 0.878468636469772, 0.0784336,
                                    0.0792237451477643, 0.0791661274605434, 0.879142973793104);
    const float3x3 outset = float3x3(1.19687900512017, -0.0528968517574562, -0.0529716355144438,
                                     -0.0980208811401368, 1.15190312990417, -0.0980434501171241,
                                     -0.0990297440797205, -0.0989611768448433, 1.15107367264116);
    const float MinEV = -12.47393;
    const float MaxEV = 4.026069;

    color = mul(max(color, 1e-10), inset);
    color = (clamp(log2(color), MinEV, MaxEV) - MinEV) / (MaxEV - MinEV);
    color = AgXContrast(color);

    if (punchy)
        color = ApplyAgXLook(color, 1.35, 1.4);

    color = mul(color, outset);
    return pow(saturate(color), 2.2);
}

// ACES filmic (Stephen Hill's fit of the RRT + sRGB ODT): the classic film look, more contrast.
float3 TonemapAces(float3 color)
{
    const float3x3 input = float3x3(0.59719, 0.35458, 0.04823,
                                    0.07600, 0.90834, 0.01566,
                                    0.02840, 0.13383, 0.83777);
    const float3x3 output = float3x3(1.60475, -0.53108, -0.07367,
                                     -0.10208, 1.10813, -0.00605,
                                     -0.00327, -0.07276, 1.07602);

    color = mul(input, color);
    float3 a = color * (color + 0.0245786) - 0.000090537;
    float3 b = color * (0.983729 * color + 0.4329510) + 0.238081;
    color = mul(output, a / b);
    return saturate(color);
}

// Contrast around middle grey in log space, then saturation around luminance.
float3 GradeColor(float3 color, float contrast, float saturation)
{
    const float MiddleGrey = 0.18;
    color = MiddleGrey * pow(max(color, 0.0) / MiddleGrey, contrast);
    return max(lerp(Luminance(color), color, saturation), 0.0);
}

float3 LinearToSRGB(float3 color)
{
    float3 low = color * 12.92;
    float3 high = 1.055 * pow(max(color, 0.0), 1.0 / 2.4) - 0.055;
    return lerp(low, high, step(0.0031308, color));
}

// Jimenez's interleaved gradient noise: cheap, well-distributed dither against 8-bit banding.
float InterleavedGradientNoise(float2 pixel, uint frame)
{
    pixel += 5.588238 * float(frame % 64);
    return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

#endif
