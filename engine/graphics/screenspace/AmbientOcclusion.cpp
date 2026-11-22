#include "graphics/screenspace/AmbientOcclusion.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/ShaderCompiler.h"
#include "scene/RenderSettings.h"

namespace atmos
{
    namespace
    {
        constexpr uint32_t GroupSize = 8;

        // Mirrors GtaoConstants in Passes/GTAO.hlsl.
        struct GtaoConstants
        {
            uint32_t depthIndex;
            uint32_t normalIndex;
            uint32_t velocityIndex;
            uint32_t inputIndex;     // the previous step's output
            uint32_t historyIndex;
            uint32_t outputUav;
            uint32_t outputWidth;    // half resolution
            uint32_t outputHeight;
            float radius;            // meters
            float power;
            uint32_t frameIndex;
            uint32_t reset;
        };

        PipelineState CreatePipeline(const GraphicsDevice& device, const ShaderCompiler& compiler, const wchar_t* entry,
                                     const wchar_t* name)
        {
            return PipelineState::CreateCompute(device, {
                .debugName = name,
                .computeShader = compiler.Compile(L"Passes/GTAO.hlsl", entry, ShaderStage::Compute).Get(),
            });
        }
    }

    AmbientOcclusion::AmbientOcclusion(GraphicsDevice& device, const ShaderCompiler& compiler)
        : device_(device),
          gtaoPipeline_(CreatePipeline(device, compiler, L"CSMain", L"GTAO")),
          denoisePipeline_(CreatePipeline(device, compiler, L"CSDenoise", L"GTAO Denoise")),
          temporalPipeline_(CreatePipeline(device, compiler, L"CSTemporal", L"GTAO Temporal"))
    {
    }

    void AmbientOcclusion::EnsureHistory(uint32_t width, uint32_t height)
    {
        if (history_[0].IsValid() && history_[0].GetWidth() == width && history_[0].GetHeight() == height)
            return;

        for (uint32_t i = 0; i < 2; ++i)
        {
            history_[i] = Texture(device_, {
                .width = width,
                .height = height,
                .format = Format,
                .usage = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess,
                .debugName = i == 0 ? L"GTAO History 0" : L"GTAO History 1",
            });
        }

        historyValid_ = false;
    }

    RGTexture AmbientOcclusion::AddToGraph(RenderGraph& graph, RGTexture depth, RGTexture normals, RGTexture velocity,
                                           uint32_t width, uint32_t height, const RenderSettings& settings,
                                           uint32_t frameNumber, bool reset)
    {
        const uint32_t halfWidth = (width + 1) / 2;
        const uint32_t halfHeight = (height + 1) / 2;
        EnsureHistory(halfWidth, halfHeight);

        const uint32_t previous = current_;
        current_ ^= 1;

        const RGTexture history = graph.ImportTexture(history_[previous], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        const RGTexture output = graph.ImportTexture(history_[current_], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        const uint32_t resetHistory = reset || !historyValid_;
        historyValid_ = true;

        auto createTarget = [&](const wchar_t* name) {
            return graph.CreateTexture({ .width = halfWidth, .height = halfHeight, .format = Format, .debugName = name });
        };

        const RGTexture raw = createTarget(L"GTAO Raw");
        const RGTexture denoised = createTarget(L"GTAO Denoised");

        const GtaoConstants base{
            .outputWidth = halfWidth,
            .outputHeight = halfHeight,
            .radius = settings.aoRadius,
            .power = settings.aoPower,
            .frameIndex = frameNumber,
            .reset = resetHistory,
        };

        const auto dispatch = [halfWidth, halfHeight](CommandContext& commands) {
            commands.Dispatch((halfWidth + GroupSize - 1) / GroupSize, (halfHeight + GroupSize - 1) / GroupSize);
        };

        graph.AddPass(L"GTAO",
            [&](RGBuilder& builder) {
                builder.ReadTexture(depth);
                builder.ReadTexture(normals);
                builder.ReadWriteTexture(raw);
            },
            [this, base, depth, normals, raw, dispatch](RGContext& context) {
                GtaoConstants constants = base;
                constants.depthIndex = context.GetTexture(depth).GetSrvIndex();
                constants.normalIndex = context.GetTexture(normals).GetSrvIndex();
                constants.outputUav = context.GetTexture(raw).GetUavIndex();
                context.commands.SetPipeline(gtaoPipeline_);
                context.commands.SetRootConstants(constants);
                dispatch(context.commands);
            });

        graph.AddPass(L"GTAO Denoise",
            [&](RGBuilder& builder) {
                builder.ReadTexture(depth);
                builder.ReadTexture(raw);
                builder.ReadWriteTexture(denoised);
            },
            [this, base, depth, raw, denoised, dispatch](RGContext& context) {
                GtaoConstants constants = base;
                constants.depthIndex = context.GetTexture(depth).GetSrvIndex();
                constants.inputIndex = context.GetTexture(raw).GetSrvIndex();
                constants.outputUav = context.GetTexture(denoised).GetUavIndex();
                context.commands.SetPipeline(denoisePipeline_);
                context.commands.SetRootConstants(constants);
                dispatch(context.commands);
            });

        graph.AddPass(L"GTAO Temporal",
            [&](RGBuilder& builder) {
                builder.ReadTexture(velocity);
                builder.ReadTexture(denoised);
                builder.ReadTexture(history);
                builder.ReadWriteTexture(output);
            },
            [this, base, velocity, denoised, history, output, dispatch](RGContext& context) {
                GtaoConstants constants = base;
                constants.velocityIndex = context.GetTexture(velocity).GetSrvIndex();
                constants.inputIndex = context.GetTexture(denoised).GetSrvIndex();
                constants.historyIndex = context.GetTexture(history).GetSrvIndex();
                constants.outputUav = context.GetTexture(output).GetUavIndex();
                context.commands.SetPipeline(temporalPipeline_);
                context.commands.SetRootConstants(constants);
                dispatch(context.commands);
            });

        return output;
    }
}
