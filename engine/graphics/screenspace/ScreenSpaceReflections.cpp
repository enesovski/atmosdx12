#include "graphics/screenspace/ScreenSpaceReflections.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/GraphicsConfig.h"
#include "graphics/d3d12/ShaderCompiler.h"
#include "graphics/passes/GBufferPass.h"
#include "scene/RenderSettings.h"

namespace atmos
{
    namespace
    {
        constexpr uint32_t GroupSize = 8;
        constexpr DXGI_FORMAT TraceFormat = DXGI_FORMAT_R16G16B16A16_UNORM;  // hit uv, confidence, pdf / (1 + pdf)
        constexpr DXGI_FORMAT HitDistanceFormat = DXGI_FORMAT_R16_FLOAT;

        // Mirrors SsrConstants in Passes/ScreenSpaceReflections.hlsl.
        struct SsrConstants
        {
            uint32_t depthIndex;
            uint32_t normalIndex;      // GBuffer B
            uint32_t materialIndex;    // GBuffer C
            uint32_t hiZIndex;
            uint32_t velocityIndex;
            uint32_t inputIndex;       // trace result (resolve) or resolve result (temporal)
            uint32_t hitDistanceIndex;
            uint32_t historyIndex;
            uint32_t previousColorIndex;
            uint32_t outputUav;
            uint32_t hitDistanceUav;
            uint32_t frameIndex;
            float maxRoughness;
            float thickness;
            uint32_t flags;            // SsrFlags
        };

        // Mirrors the SsrFlag values in Passes/ScreenSpaceReflections.hlsl.
        namespace SsrFlags
        {
            constexpr uint32_t ResetHistory = 1u << 0;
            constexpr uint32_t ColorValid = 1u << 1;
        }

        PipelineState CreatePipeline(const GraphicsDevice& device, const ShaderCompiler& compiler, const wchar_t* entry,
                                     const wchar_t* name)
        {
            return PipelineState::CreateCompute(device, {
                .debugName = name,
                .computeShader = compiler.Compile(L"Passes/ScreenSpaceReflections.hlsl", entry, ShaderStage::Compute).Get(),
            });
        }

        uint32_t GroupCount(uint32_t size)
        {
            return (size + GroupSize - 1) / GroupSize;
        }
    }

    ScreenSpaceReflections::ScreenSpaceReflections(GraphicsDevice& device, const ShaderCompiler& compiler)
        : device_(device),
          tracePipeline_(CreatePipeline(device, compiler, L"CSTrace", L"SSR Trace")),
          resolvePipeline_(CreatePipeline(device, compiler, L"CSResolve", L"SSR Resolve")),
          temporalPipeline_(CreatePipeline(device, compiler, L"CSTemporal", L"SSR Temporal"))
    {
    }

    void ScreenSpaceReflections::EnsureTextures(uint32_t width, uint32_t height)
    {
        if (previousColor_.IsValid() && previousColor_.GetWidth() == width && previousColor_.GetHeight() == height)
            return;

        for (uint32_t i = 0; i < 2; ++i)
        {
            history_[i] = Texture(device_, {
                .width = width,
                .height = height,
                .format = Format,
                .usage = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess,
                .debugName = i == 0 ? L"SSR History 0" : L"SSR History 1",
            });
        }

        previousColor_ = Texture(device_, {
            .width = width,
            .height = height,
            .format = GraphicsConfig::HdrColorFormat,
            .usage = TextureUsage::ShaderResource,
            .debugName = L"SSR Previous Color",
        });

        historyValid_ = false;
        previousColorValid_ = false;
    }

    RGTexture ScreenSpaceReflections::AddToGraph(RenderGraph& graph, RGTexture depth, const DepthPyramidResult& hiZ,
                                                 const GBufferTargets& gbuffer, uint32_t width, uint32_t height,
                                                 const RenderSettings& settings, uint32_t frameNumber, bool reset)
    {
        EnsureTextures(width, height);

        const bool colorValid = previousColorValid_;
        const DirectX::XMFLOAT4X4 colorViewProjection = colorViewProjection_;

        const uint32_t previous = current_;
        current_ ^= 1;

        const RGTexture history = graph.ImportTexture(history_[previous], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        const RGTexture output = graph.ImportTexture(history_[current_], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        const RGTexture previousColor = graph.ImportTexture(previousColor_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        const uint32_t halfWidth = (width + 1) / 2;
        const uint32_t halfHeight = (height + 1) / 2;
        const RGTexture trace = graph.CreateTexture(
            { .width = halfWidth, .height = halfHeight, .format = TraceFormat, .debugName = L"SSR Rays" });
        const RGTexture resolved = graph.CreateTexture(
            { .width = width, .height = height, .format = Format, .debugName = L"SSR Resolved" });
        const RGTexture hitDistance = graph.CreateTexture(
            { .width = width, .height = height, .format = HitDistanceFormat, .debugName = L"SSR Hit Distance" });

        const SsrConstants base{
            .frameIndex = frameNumber,
            .maxRoughness = settings.ssrMaxRoughness,
            .thickness = settings.ssrThickness,
            .flags = (reset || !historyValid_ ? SsrFlags::ResetHistory : 0u) | (colorValid ? SsrFlags::ColorValid : 0u),
        };

        historyValid_ = true;

        graph.AddPass(L"SSR Trace",
            [&](RGBuilder& builder) {
                builder.ReadTexture(depth);
                builder.ReadTexture(gbuffer.b);
                builder.ReadTexture(gbuffer.c);
                builder.ReadTexture(hiZ.texture);
                builder.ReadWriteTexture(trace);
            },
            [this, base, depth, gbuffer, hiZ, trace, halfWidth, halfHeight](RGContext& context) {
                SsrConstants constants = base;
                constants.depthIndex = context.GetTexture(depth).GetSrvIndex();
                constants.normalIndex = context.GetTexture(gbuffer.b).GetSrvIndex();
                constants.materialIndex = context.GetTexture(gbuffer.c).GetSrvIndex();
                constants.hiZIndex = context.GetTexture(hiZ.texture).GetSrvIndex();
                constants.outputUav = context.GetTexture(trace).GetUavIndex();
                context.commands.SetPipeline(tracePipeline_);
                context.commands.SetRootConstants(constants);
                context.commands.Dispatch(GroupCount(halfWidth), GroupCount(halfHeight));
            });

        graph.AddPass(L"SSR Resolve",
            [&](RGBuilder& builder) {
                builder.ReadTexture(depth);
                builder.ReadTexture(gbuffer.b);
                builder.ReadTexture(gbuffer.c);
                builder.ReadTexture(trace);
                builder.ReadTexture(previousColor);
                builder.ReadWriteTexture(resolved);
                builder.ReadWriteTexture(hitDistance);
            },
            [this, base, depth, gbuffer, trace, previousColor, resolved, hitDistance, width, height,
             colorViewProjection](RGContext& context) {
                SsrConstants constants = base;
                constants.depthIndex = context.GetTexture(depth).GetSrvIndex();
                constants.normalIndex = context.GetTexture(gbuffer.b).GetSrvIndex();
                constants.materialIndex = context.GetTexture(gbuffer.c).GetSrvIndex();
                constants.inputIndex = context.GetTexture(trace).GetSrvIndex();
                constants.previousColorIndex = context.GetTexture(previousColor).GetSrvIndex();
                constants.outputUav = context.GetTexture(resolved).GetUavIndex();
                constants.hitDistanceUav = context.GetTexture(hitDistance).GetUavIndex();
                context.commands.SetPipeline(resolvePipeline_);
                context.commands.SetRootConstants(constants);
                context.commands.SetConstantBuffer(RootSlot::PassConstants, colorViewProjection);
                context.commands.Dispatch(GroupCount(width), GroupCount(height));
            });

        graph.AddPass(L"SSR Temporal",
            [&](RGBuilder& builder) {
                builder.ReadTexture(depth);
                builder.ReadTexture(gbuffer.c);
                builder.ReadTexture(gbuffer.velocity);
                builder.ReadTexture(resolved);
                builder.ReadTexture(hitDistance);
                builder.ReadTexture(history);
                builder.ReadWriteTexture(output);
            },
            [this, base, depth, gbuffer, resolved, hitDistance, history, output, width, height](RGContext& context) {
                SsrConstants constants = base;
                constants.depthIndex = context.GetTexture(depth).GetSrvIndex();
                constants.materialIndex = context.GetTexture(gbuffer.c).GetSrvIndex();
                constants.velocityIndex = context.GetTexture(gbuffer.velocity).GetSrvIndex();
                constants.inputIndex = context.GetTexture(resolved).GetSrvIndex();
                constants.hitDistanceIndex = context.GetTexture(hitDistance).GetSrvIndex();
                constants.historyIndex = context.GetTexture(history).GetSrvIndex();
                constants.outputUav = context.GetTexture(output).GetUavIndex();
                context.commands.SetPipeline(temporalPipeline_);
                context.commands.SetRootConstants(constants);
                context.commands.Dispatch(GroupCount(width), GroupCount(height));
            });

        return output;
    }

    void ScreenSpaceReflections::AddColorCopy(RenderGraph& graph, RGTexture sceneColor,
                                              const DirectX::XMFLOAT4X4& viewProjection)
    {
        if (!previousColor_.IsValid())
            return;

        const RGTexture destination = graph.ImportTexture(previousColor_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        graph.AddPass(L"SSR Color Copy",
            [&](RGBuilder& builder) {
                builder.CopySource(sceneColor);
                builder.CopyDestination(destination);
            },
            [sceneColor, destination](RGContext& context) {
                context.commands.CopyTexture(context.GetTexture(destination), context.GetTexture(sceneColor));
            });

        previousColorValid_ = true;
        colorViewProjection_ = viewProjection;
    }
}
