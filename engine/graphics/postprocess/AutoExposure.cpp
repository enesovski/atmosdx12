#include "graphics/postprocess/AutoExposure.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/ShaderCompiler.h"
#include "scene/RenderSettings.h"

namespace atmos
{
    namespace
    {
        constexpr uint32_t BinCount = 256;
        constexpr uint32_t HistogramGroupSize = 16;

        // Mirrors AutoExposureConstants in Passes/AutoExposure.hlsl.
        struct AutoExposureConstants
        {
            uint32_t inputIndex;
            uint32_t histogramUav;
            uint32_t stateUav;
            uint32_t mode;
            uint32_t inputSize[2];
            float compensation;
            float deltaSeconds;
            float minEV;
            float maxEV;
            float speedUp;
            float speedDown;
            uint32_t reset;
        };

        PipelineState CreatePipeline(const GraphicsDevice& device, const ShaderCompiler& compiler, const wchar_t* entry,
                                     const wchar_t* name)
        {
            return PipelineState::CreateCompute(device, {
                .debugName = name,
                .computeShader = compiler.Compile(L"Passes/AutoExposure.hlsl", entry, ShaderStage::Compute).Get(),
            });
        }
    }

    AutoExposure::AutoExposure(GraphicsDevice& device, const ShaderCompiler& compiler)
        : state_(device, { .size = 16, .usage = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess,
                           .debugName = L"Exposure State" }),
          clearPipeline_(CreatePipeline(device, compiler, L"CSClear", L"Exposure Histogram Clear")),
          histogramPipeline_(CreatePipeline(device, compiler, L"CSHistogram", L"Exposure Histogram")),
          adaptPipeline_(CreatePipeline(device, compiler, L"CSAdapt", L"Exposure Adapt"))
    {
    }

    RGBuffer AutoExposure::AddToGraph(RenderGraph& graph, RGTexture input, uint32_t width, uint32_t height,
                                      const RenderSettings& settings, float deltaSeconds, bool reset)
    {
        const RGBuffer state = graph.ImportBuffer(state_);
        const RGBuffer histogram = graph.CreateBuffer({ .size = BinCount * 4, .debugName = L"Luminance Histogram" });

        AutoExposureConstants constants{};
        constants.mode = settings.exposureMode == ExposureMode::Auto;
        constants.inputSize[0] = width;
        constants.inputSize[1] = height;
        constants.compensation = settings.exposureCompensation;
        constants.deltaSeconds = deltaSeconds;
        constants.minEV = settings.autoExposureMinEV;
        constants.maxEV = settings.autoExposureMaxEV;
        constants.speedUp = settings.exposureSpeedUp;
        constants.speedDown = settings.exposureSpeedDown;
        constants.reset = reset || !stateValid_;
        stateValid_ = true;

        if (constants.mode)
        {
            graph.AddPass(L"Exposure Histogram",
                [&](RGBuilder& builder) {
                    builder.ReadTexture(input);
                    builder.ReadWriteBuffer(histogram);
                },
                [this, input, histogram, constants](RGContext& context) mutable {
                    constants.inputIndex = context.GetTexture(input).GetSrvIndex();
                    constants.histogramUav = context.GetBuffer(histogram).GetUavIndex();

                    // Clear and fill are two dispatches inside one graph pass, so the UAV barrier
                    // between them is recorded here.
                    context.commands.SetPipeline(clearPipeline_);
                    context.commands.SetRootConstants(constants);
                    context.commands.Dispatch(1);
                    context.commands.UavBarrier(context.GetBuffer(histogram).GetResource());

                    context.commands.SetPipeline(histogramPipeline_);
                    context.commands.SetRootConstants(constants);
                    context.commands.Dispatch((constants.inputSize[0] + HistogramGroupSize - 1) / HistogramGroupSize,
                                              (constants.inputSize[1] + HistogramGroupSize - 1) / HistogramGroupSize);
                });
        }

        graph.AddPass(L"Exposure Adapt",
            [&](RGBuilder& builder) {
                if (constants.mode)
                    builder.ReadWriteBuffer(histogram);

                builder.ReadWriteBuffer(state);
            },
            [this, histogram, state, constants](RGContext& context) mutable {
                constants.histogramUav = constants.mode ? context.GetBuffer(histogram).GetUavIndex() : 0;
                constants.stateUav = context.GetBuffer(state).GetUavIndex();
                context.commands.SetPipeline(adaptPipeline_);
                context.commands.SetRootConstants(constants);
                context.commands.Dispatch(1);
            });

        return state;
    }
}
