#pragma once

#include <DirectXMath.h>

#include <filesystem>
#include <optional>
#include <vector>

namespace atmos::editor
{
    struct CameraPose
    {
        DirectX::XMFLOAT3 position{};
        float yawDegrees = 0.0f;
        float pitchDegrees = 0.0f;
    };

    // A scripted camera move for repeatable motion tests (--camera-path). The file is a JSON array of
    // keyframes: { "time": seconds, "position": [x, y, z], "yaw": degrees, "pitch": degrees }.
    // Positions follow a Catmull-Rom spline through the keys; angles are interpolated linearly.
    class CameraPath
    {
    public:
        // Logs and returns nullopt when the file is missing or has fewer than two keyframes.
        static std::optional<CameraPath> Load(const std::filesystem::path& path);

        float GetDuration() const { return keys_.back().time; }
        CameraPose Sample(float time) const;

    private:
        struct Key
        {
            float time;
            CameraPose pose;
        };

        std::vector<Key> keys_;
    };
}
