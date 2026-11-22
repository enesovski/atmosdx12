#include "graphics/screenspace/DepthPyramid.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/ShaderCompiler.h"

#include <format>

namespace atmos
{
    namespace
    {
        constexpr uint32_t GroupSize = 8;

        // Mirrors DepthPyramidConstants in Passes/DepthPyramid.hlsl.
        struct DepthPyramidConstants
        {
            uint32_t sourceIndex;   // depth SRV (mip 0) or the previous mip's UAV
            uint32_t outputUav;
            uint32_t sourceWidth;   // the render size for mip 0
            uint32_t sourceHeight;
            uint32_t outputWidth;
            uint32_t outputHeight;
        };

        PipelineState CreatePipeline(const GraphicsDevice& device, const ShaderCompiler& compiler, const wchar_t* entry,
                                     const wchar_t* name)
        {
            return PipelineState::CreateCompute(device, {
                .debugName = name,
                .computeShader = compiler.Compile(L"Passes/DepthPyramid.hlsl", entry, ShaderStage::Compute).Get(),
            });
        }

        uint32_t AlignUp(uint32_t value, uint32_t alignment)
        {
            return (value + alignment - 1) / alignment * alignment;
        }
    }

    DepthPyramid::DepthPyramid(const GraphicsDevice& device, const ShaderCompiler& compiler)
        : copyPipeline_(CreatePipeline(device, compiler, L"CSCopyDepth", L"Hi-Z Copy")),
          downsamplePipeline_(CreatePipeline(device, compiler, L"CSDownsample", L"Hi-Z Downsample"))
    {
    }

    DepthPyramidResult DepthPyramid::AddToGraph(RenderGraph& graph, RGTexture depth, uint32_t width, uint32_t height) const
    {
        constexpr uint32_t alignment = 1u << (MipCount - 1);

        const DepthPyramidResult result{
            .texture = graph.CreateTexture({
                .width = AlignUp(width, alignment),
                .height = AlignUp(height, alignment),
                .mipLevels = MipCount,
                .format = Format,
                .debugName = L"Hi-Z",
            }),
            .width = AlignUp(width, alignment),
            .height = AlignUp(height, alignment),
        };

        // Every mip is written through a UAV, so the whole pyramid stays in UNORDERED_ACCESS and
        // consecutive passes only need UAV barriers; each pass reads the previous mip's UAV.
        graph.AddPass(L"Hi-Z Mip 0",
            [&](RGBuilder& builder) {
                builder.ReadTexture(depth);
                builder.ReadWriteTexture(result.texture);
            },
            [this, depth, result, width, height](RGContext& context) {
                context.commands.SetPipeline(copyPipeline_);
                context.commands.SetRootConstants(DepthPyramidConstants{
                    context.GetTexture(depth).GetSrvIndex(), context.GetTexture(result.texture).GetUavIndex(0), width, height,
                    result.width, result.height });
                context.commands.Dispatch((result.width + GroupSize - 1) / GroupSize, (result.height + GroupSize - 1) / GroupSize);
            });

        for (uint32_t mip = 1; mip < MipCount; ++mip)
        {
            const uint32_t sourceWidth = result.width >> (mip - 1);
            const uint32_t sourceHeight = result.height >> (mip - 1);
            const uint32_t outputWidth = result.width >> mip;
            const uint32_t outputHeight = result.height >> mip;

            graph.AddPass(std::format(L"Hi-Z Mip {}", mip),
                [&](RGBuilder& builder) { builder.ReadWriteTexture(result.texture); },
                [this, texture = result.texture, mip, sourceWidth, sourceHeight, outputWidth, outputHeight](RGContext& context) {
                    const Texture& pyramid = context.GetTexture(texture);
                    context.commands.SetPipeline(downsamplePipeline_);
                    context.commands.SetRootConstants(DepthPyramidConstants{
                        pyramid.GetUavIndex(mip - 1), pyramid.GetUavIndex(mip), sourceWidth, sourceHeight, outputWidth,
                        outputHeight });
                    context.commands.Dispatch((outputWidth + GroupSize - 1) / GroupSize,
                                              (outputHeight + GroupSize - 1) / GroupSize);
                });
        }

        return result;
    }
}
