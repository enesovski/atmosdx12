#ifndef ATMOS_CONTACT_SHADOWS_HLSLI
#define ATMOS_CONTACT_SHADOWS_HLSLI

#include "Common.hlsli"

// Contact shadows: a short screen-space march from a surface toward a light against the depth
// buffer, for the small-scale occlusion shadow maps lose to resolution and bias (Unreal, HDRP).

struct ContactShadowInputs
{
    bool enabled;
    uint depthIndex;   // the camera's depth buffer
    float noise;       // per-pixel [0, 1) dither of the step positions
    float length;      // meters marched
};

ContactShadowInputs NoContactShadows()
{
    ContactShadowInputs inputs;
    inputs.enabled = false;
    inputs.depthIndex = 0;
    inputs.noise = 0.0;
    inputs.length = 0.0;
    return inputs;
}

// 0 when the depth buffer occludes the segment toward the light, else 1.
float TraceContactShadow(ContactShadowInputs inputs, float3 worldPosition, float3 lightDirection, float maxDistance)
{
    static const uint StepCount = 12;

    Texture2D<float> depthBuffer = ResourceDescriptorHeap[inputs.depthIndex];
    float rayLength = min(inputs.length, maxDistance);
    float stepLength = rayLength / StepCount;

    for (uint i = 0; i < StepCount; ++i)
    {
        float t = (i + 0.5 + inputs.noise) * stepLength;
        float4 clip = mul(float4(worldPosition + lightDirection * t, 1.0), View.viewProjection);

        if (clip.w <= 0.0)
            return 1.0;

        float2 uv = ClipToUv(clip);

        if (any(uv <= 0.0) || any(uv >= 1.0))
            return 1.0;

        // Positive delta: the ray point is behind what the depth buffer sees there.
        float sceneDepth = GetLinearDepth(depthBuffer.SampleLevel(PointClamp, uv, 0));
        float delta = clip.w - sceneDepth;
        float bias = 0.002 * clip.w + 0.005;
        float thickness = 0.1 + 0.5 * t;

        if (delta > bias && delta < thickness)
            return 0.0;
    }

    return 1.0;
}

#endif
