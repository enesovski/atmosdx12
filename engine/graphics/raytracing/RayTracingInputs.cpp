#include "graphics/raytracing/RayTracingInputs.h"

namespace atmos
{
    void DeclareRayTracingReads(RGBuilder& builder, const RayTracingInputs& inputs)
    {
        builder.ReadAccelerationStructure(inputs.tlas);
        DeclareLightingReads(builder, inputs.lighting);
        builder.ReadTexture(inputs.depth);
        builder.ReadTexture(inputs.gbuffer.b);
        builder.ReadTexture(inputs.gbuffer.c);
    }
}
