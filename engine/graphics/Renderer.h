#pragma once

#include "graphics/SceneRenderer.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/FrameScheduler.h"
#include "graphics/d3d12/GpuProfiler.h"
#include "graphics/d3d12/GraphicsDevice.h"
#include "graphics/d3d12/ShaderCompiler.h"
#include "graphics/d3d12/SwapChain.h"
#include "graphics/d3d12/UploadAllocator.h"
#include "graphics/rendergraph/RenderGraph.h"
#include "graphics/rendergraph/TransientResourcePool.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

namespace atmos
{
    class IOverlayRenderer;
    struct RenderScene;
    struct RenderView;

    struct RenderFrameStats
    {
        std::vector<RenderPassInfo> passes;  // gpuMilliseconds lags FramesInFlight frames
        std::vector<RenderResourceInfo> resources;
        SceneRenderStats scene;
        size_t pooledTextures = 0;
        size_t pooledBuffers = 0;
        float gpuMilliseconds = 0.0f;
        uint32_t renderWidth = 0;
        uint32_t renderHeight = 0;
    };

    // Owns the GPU and the frame loop: frame slots, swap chain, transient pool and the render graph.
    // What is drawn is decided by SceneRenderer.
    class Renderer
    {
    public:
        // `shaderDirectory` defaults to the shaders copied next to the executable; the editor points it at
        // the source tree so edited shaders reload without a rebuild.
        Renderer(HWND window, uint32_t width, uint32_t height, const GraphicsDeviceOptions& options = {},
                 const std::filesystem::path& shaderDirectory = {});
        ~Renderer();

        Renderer(const Renderer&) = delete;
        Renderer& operator=(const Renderer&) = delete;

        void Resize(uint32_t width, uint32_t height);

        // `target` (optional) receives the scene instead of the back buffer, at the target's size (an editor
        // viewport); it ends up readable by pixel shaders. The scene renders internally at
        // `scene.settings.screenPercentage` of the output size; TAA (or the tonemapper) upsamples. `overlay` (optional) is drawn last into the back
        // buffer: on top of the scene, or over the whole window when the scene went into `target`.
        void Render(const RenderScene& scene, const RenderView& view, IOverlayRenderer* overlay = nullptr,
                    Texture* target = nullptr);

        void WaitIdle();

        GraphicsDevice& GetDevice() { return device_; }
        const GraphicsDevice& GetDevice() const { return device_; }
        const RenderFrameStats& GetFrameStats() const { return frameStats_; }
        void RequestSkyLightRecapture() { sceneRenderer_->RequestSkyLightRecapture(); }
        void RequestReflectionProbeRecapture() { sceneRenderer_->RequestReflectionProbeRecapture(); }

        // Recompiles every shader by rebuilding the scene renderer (waits for the GPU). On a compile error
        // the old renderer keeps running and the error is logged. Returns success.
        bool ReloadShaders();
        const std::filesystem::path& GetShaderDirectory() const { return shaderCompiler_.GetShaderDirectory(); }

        // Captures of the next frame's tonemapped image, before editor overlays:
        //  - a PNG file (written after that frame, which waits for the GPU)
        //  - a GPU copy into `destination`, which must match the output's size and format
        void RequestScreenshot(std::filesystem::path path) { pendingScreenshot_ = std::move(path); }
        void RequestCopy(Texture& destination) { pendingCopy_ = &destination; }

        // Logs the next frame's graph and statistics.
        void RequestFrameDump() { dumpNextFrame_ = true; }

    private:
        void AddOverlayPass(RenderGraph& graph, RGTexture backBuffer, RGTexture sceneTarget,
                            IOverlayRenderer* overlay) const;
        void UpdateFrameStats(const RenderGraph& graph, uint32_t width, uint32_t height);
        PostTonemapHook MakeCaptureHook(Texture* copyDestination, bool screenshot, uint32_t width, uint32_t height);
        void SaveScreenshot(const std::filesystem::path& path, uint32_t width, uint32_t height);
        void LogFrameDump(const RenderGraph& graph) const;

        // Declaration order is construction order; destruction runs after Flush().
        GraphicsDevice device_;
        SwapChain swapChain_;
        FrameScheduler frameScheduler_;
        UploadAllocator uploadAllocator_;
        CommandContext commandContext_;
        ShaderCompiler shaderCompiler_;
        TransientResourcePool transientPool_;
        GpuProfiler gpuProfiler_;
        std::unique_ptr<SceneRenderer> sceneRenderer_;

        RenderFrameStats frameStats_;
        bool dumpNextFrame_ = false;

        std::optional<std::filesystem::path> pendingScreenshot_;
        Texture* pendingCopy_ = nullptr;
        ComPtr<ID3D12Resource> screenshotReadback_;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT screenshotFootprint_{};
        uint64_t screenshotBytes_ = 0;
    };
}
