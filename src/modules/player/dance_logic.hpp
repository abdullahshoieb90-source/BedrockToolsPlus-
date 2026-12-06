#pragma once

#include <array>
#include <cmath>
#include <cstddef>

namespace bedrocktools::dance {

// The list is intentionally small and data-driven. Add another entry here and
// a case in poseAt() to create a new procedural dance; the on-screen menu picks
// it up automatically.
enum class DanceId : int {
    None = -1,
    Spin = 0,
    Headbang,
    Robot,
    Bounce,
    Count,
};

struct DanceDefinition {
    DanceId id;
    const char* label;
    const char* description;
};

inline constexpr std::array<DanceDefinition, 4> kDances{{
    {DanceId::Spin, "Spin", "Continuous spin with a small body bounce."},
    {DanceId::Headbang, "Headbang", "Forward head/body dips on the beat."},
    {DanceId::Robot, "Robot", "Snappy left/right turns and side steps."},
    {DanceId::Bounce, "Bounce", "Rhythmic vertical bounce and sway."},
}};

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kDegreesToRadians = kPi / 180.0f;

struct DancePose {
    float yawOffsetDeg = 0.0f;
    float pitchOffsetDeg = 0.0f;
    float sideOffset = 0.0f;
    float forwardOffset = 0.0f;
    float yOffset = 0.0f;

    bool isIdentity() const {
        return yawOffsetDeg == 0.0f && pitchOffsetDeg == 0.0f &&
               sideOffset == 0.0f && forwardOffset == 0.0f && yOffset == 0.0f;
    }
};

inline float sanitizeSpeed(float speed) {
    return std::isfinite(speed) && speed > 0.0f ? speed : 1.0f;
}

inline float wrapDegrees(float degrees) {
    float wrapped = std::fmod(degrees, 360.0f);
    if (wrapped > 180.0f) wrapped -= 360.0f;
    if (wrapped < -180.0f) wrapped += 360.0f;
    return wrapped;
}

inline float beatPhase(float elapsedSeconds, float speed, float secondsPerBeat) {
    const float safeSpeed = sanitizeSpeed(speed);
    const float safeBeat = secondsPerBeat > 0.0f ? secondsPerBeat : 1.0f;
    return elapsedSeconds * safeSpeed * (2.0f * kPi / safeBeat);
}

// A smooth but quick step, used by Robot so the pose changes in readable
// chunks instead of vibrating every frame.
inline float snapWave(float phase) {
    return std::tanh(std::sin(phase) * 7.0f);
}

inline DancePose poseAt(DanceId id, float elapsedSeconds, float speed) {
    DancePose pose{};
    if (id == DanceId::None || id < DanceId::Spin || id >= DanceId::Count ||
        !std::isfinite(elapsedSeconds)) {
        return pose;
    }

    const float time = std::max(0.0f, elapsedSeconds);
    switch (id) {
        case DanceId::Spin: {
            const float phase = beatPhase(time, speed, 2.0f);
            pose.yawOffsetDeg = wrapDegrees(phase / kDegreesToRadians);
            pose.pitchOffsetDeg = std::sin(phase * 2.0f) * 4.0f;
            pose.sideOffset = std::sin(phase) * 0.035f;
            pose.yOffset = std::abs(std::sin(phase * 2.0f)) * 0.06f;
            break;
        }
        case DanceId::Headbang: {
            const float phase = beatPhase(time, speed, 0.55f);
            const float dip = std::max(0.0f, std::sin(phase));
            pose.pitchOffsetDeg = dip * 22.0f;
            pose.yawOffsetDeg = std::sin(phase * 0.5f) * 10.0f;
            pose.yOffset = dip * 0.025f;
            break;
        }
        case DanceId::Robot: {
            const float phase = beatPhase(time, speed, 0.62f);
            const float step = snapWave(phase);
            pose.yawOffsetDeg = step * 32.0f;
            pose.pitchOffsetDeg = snapWave(phase + kPi * 0.5f) * 7.0f;
            pose.sideOffset = step * 0.07f;
            pose.yOffset = std::abs(step) * 0.02f;
            break;
        }
        case DanceId::Bounce: {
            const float phase = beatPhase(time, speed, 0.46f);
            pose.yOffset = std::abs(std::sin(phase)) * 0.30f;
            pose.yawOffsetDeg = std::sin(phase * 0.5f) * 16.0f;
            pose.pitchOffsetDeg = std::sin(phase) * 5.0f;
            pose.sideOffset = std::sin(phase * 0.5f) * 0.06f;
            break;
        }
        default:
            break;
    }

    if (!std::isfinite(pose.yawOffsetDeg)) pose.yawOffsetDeg = 0.0f;
    if (!std::isfinite(pose.pitchOffsetDeg)) pose.pitchOffsetDeg = 0.0f;
    if (!std::isfinite(pose.sideOffset)) pose.sideOffset = 0.0f;
    if (!std::isfinite(pose.forwardOffset)) pose.forwardOffset = 0.0f;
    if (!std::isfinite(pose.yOffset)) pose.yOffset = 0.0f;
    return pose;
}

inline const DanceDefinition* definition(DanceId id) {
    for (const auto& dance : kDances) {
        if (dance.id == id) return &dance;
    }
    return nullptr;
}

inline const char* label(DanceId id) {
    const auto* dance = definition(id);
    return dance ? dance->label : "Stop";
}

} // namespace bedrocktools::dance
