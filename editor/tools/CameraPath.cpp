#include "tools/CameraPath.h"

#include "core/Log.h"
#include "core/StringUtils.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>

using namespace DirectX;

namespace atmos::editor
{
    std::optional<CameraPath> CameraPath::Load(const std::filesystem::path& path)
    {
        std::ifstream stream(path);

        if (!stream)
        {
            log::Error("Camera path not found: {}", ToUtf8(path.wstring()));
            return std::nullopt;
        }

        CameraPath result;

        try
        {
            for (const nlohmann::json& node : nlohmann::json::parse(stream))
            {
                const nlohmann::json& position = node.at("position");
                result.keys_.push_back({ node.at("time").get<float>(),
                                         { { position.at(0).get<float>(), position.at(1).get<float>(), position.at(2).get<float>() },
                                           node.value("yaw", 0.0f),
                                           node.value("pitch", 0.0f) } });
            }
        }
        catch (const std::exception& e)
        {
            log::Error("Invalid camera path {}: {}", ToUtf8(path.wstring()), e.what());
            return std::nullopt;
        }

        if (result.keys_.size() < 2)
        {
            log::Error("Camera path {} needs at least two keyframes", ToUtf8(path.wstring()));
            return std::nullopt;
        }

        std::ranges::sort(result.keys_, {}, &Key::time);
        return result;
    }

    CameraPose CameraPath::Sample(float time) const
    {
        time = std::clamp(time, keys_.front().time, keys_.back().time);

        size_t segment = 0;

        while (segment + 2 < keys_.size() && time > keys_[segment + 1].time)
            ++segment;

        const Key& a = keys_[segment];
        const Key& b = keys_[segment + 1];
        const Key& before = keys_[segment > 0 ? segment - 1 : segment];
        const Key& after = keys_[std::min(segment + 2, keys_.size() - 1)];
        const float t = b.time > a.time ? (time - a.time) / (b.time - a.time) : 0.0f;

        CameraPose pose;
        XMStoreFloat3(&pose.position, XMVectorCatmullRom(XMLoadFloat3(&before.pose.position), XMLoadFloat3(&a.pose.position),
                                                         XMLoadFloat3(&b.pose.position), XMLoadFloat3(&after.pose.position), t));
        pose.yawDegrees = a.pose.yawDegrees + (b.pose.yawDegrees - a.pose.yawDegrees) * t;
        pose.pitchDegrees = a.pose.pitchDegrees + (b.pose.pitchDegrees - a.pose.pitchDegrees) * t;
        return pose;
    }
}
