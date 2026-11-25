#include "graphics/raytracing/RayTracedAmbientOcclusion.h"
#include "graphics/GpuScene.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/ShaderCompiler.h"
#include "graphics/raytracing/RayTracingScene.h"

namespace atmos
{
    namespace
    {
        constexpr uint32_t GroupSize = 8;

        // Mirrors RtaoConstants in Passes/RayTracedAmbientOcclusion.hlsl.
        struct RtaoConstants
        {
            RayTracingSceneIndices scene;
            uint32_t depthIndex;
            uint32_t normalIndex;
            uint32_t outputUav;
            uint32_t frameIndex;
            float radius;
        };
    }

    RayTracedAmbientOcclusion::RayTracedAmbientOcclusion(GraphicsDevice& device, const ShaderCompiler& compiler)
        : tracePipeline_(PipelineState::CreateCompute(device, {
              .debugName = L"RTAO",
              .computeShader = compiler.Compile(L"Passes/RayTracedAmbientOcclusion.hlsl", L"CSTrace", ShaderStage::Compute).Get(),
          })),
          denoiser_(device, compiler, L"RTAO Denoise")
    {
    }

    RGTexture RayTracedAmbientOcclusion::AddToGraph(RenderGraph& graph, const RayTracingInputs& inputs, float radius,
                                                    float power)
    {
        const RGTexture noisy = graph.CreateTexture({ .width = inputs.width, .height = inputs.height,
                                                      .format = RayTracingDenoiser::Format, .debugName = L"RTAO Rays" });

        graph.AddPass(L"RTAO",
            [&](RGBuilder& builder) {
                builder.ReadAccelerationStructure(inputs.tlas);
                builder.ReadTexture(inputs.depth);
                builder.ReadTexture(inputs.gbuffer.b);
                builder.ReadWriteTexture(noisy);
            },
            [this, inputs, noisy, radius](RGContext& context) {
                context.commands.SetPipeline(tracePipeline_);
                context.commands.SetRootConstants(RtaoConstants{
                    .scene = inputs.scene->GetIndices(context, inputs.tlas, *inputs.gpuScene),
                    .depthIndex = context.GetTexture(inputs.depth).GetSrvIndex(),
                    .normalIndex = context.GetTexture(inputs.gbuffer.b).GetSrvIndex(),
                    .outputUav = context.GetTexture(noisy).GetUavIndex(),
                    .frameIndex = inputs.frameNumber,
                    .radius = radius,
                });
                context.commands.Dispatch((inputs.width + GroupSize - 1) / GroupSize, (inputs.height + GroupSize - 1) / GroupSize);
            });

        if (!inputs.denoise)
            return noisy;

        return denoiser_.AddToGraph(graph, noisy, inputs.depth, inputs.gbuffer.b, inputs.gbuffer.velocity, inputs.width,
                                    inputs.height, inputs.resetHistory, power);
    }
}
