#pragma once

// Pure aiming, ballistics, target selection, line-of-sight, and smoothing
// logic for the AutoBow module. Kept free of Minecraft hooks, JNI, and JSON
// dependencies so the entire math and targeting pipeline can be exercised by
// host-side C++20 unit tests.

#include <bedrocktools/sdk/Types.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace autobow {

inline constexpr float pi = 3.14159265358979323846f;
inline constexpr float degToRad = pi / 180.0f;
inline constexpr float radToDeg = 180.0f / pi;

// Slider bounds and defaults (also referenced by ModuleMenu.cpp).
inline constexpr float minRange = 4.0f;
inline constexpr float maxRange = 96.0f;
inline constexpr float defaultRange = 48.0f;

inline constexpr float minFovAngle = 5.0f;
inline constexpr float maxFovAngle = 180.0f;
inline constexpr float defaultFovAngle = 90.0f;

inline constexpr float minSmoothSpeed = 0.05f;
inline constexpr float maxSmoothSpeed = 1.0f;
inline constexpr float defaultSmoothSpeed = 0.45f;

// Bedrock arrow physics verified against BowItem::releaseUsing (1.26.60.X):
// full-charge bow arrow speed is 3.0 blocks/tick, drag 0.99, gravity 0.05.
inline constexpr float bowFullLaunchSpeed = 3.0f;
inline constexpr float crossbowLaunchSpeed = 3.15f;
inline constexpr float arrowDrag = 0.99f;
inline constexpr float arrowGravity = 0.05f;
inline constexpr float arrowSpawnEyeDrop = 0.1f;

// Guardrails for prediction, angle clamping, and sticky-target hysteresis.
inline constexpr float minPitchDeg = -89.9f;
inline constexpr float maxPitchDeg = 89.9f;
inline constexpr float maxPredictSpeedPerTick = 1.5f;
inline constexpr float maxPredictVerticalSpeed = 0.45f;
inline constexpr float maxLeadTicks = 40.0f;
inline constexpr float deadzoneDeg = 0.02f;
inline constexpr float stickyTargetFactor = 0.85f;
inline constexpr float pendingRotationTimeoutSeconds = 0.10f;

// Target filter radio options.
inline constexpr int TargetPlayers = 0;
inline constexpr int TargetMobs = 1;
inline constexpr int TargetBoth = 2;
inline constexpr const char* kTargetModeLabels[] = {"Players", "Mobs", "Both"};
inline constexpr int kTargetModeCount = 3;

// Target selection priority radio options.
inline constexpr int PriorityCrosshair = 0;
inline constexpr int PriorityDistance = 1;
inline constexpr const char* kPriorityLabels[] = {"Crosshair", "Distance"};
inline constexpr int kPriorityCount = 2;

// Aim point along the target collision box.
inline constexpr int AimHead = 0;
inline constexpr int AimBody = 1;
inline constexpr int AimFeet = 2;
inline constexpr const char* kAimPointLabels[] = {"Head", "Body", "Feet"};
inline constexpr int kAimPointCount = 3;

enum class WeaponKind {
    None = 0,
    Bow,
    Crossbow,
};

inline bool finiteVec3(const bedrocktools::sdk::Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

inline bool finiteVec2(const bedrocktools::sdk::Vec2& v) {
    return std::isfinite(v.x) && std::isfinite(v.y);
}

inline bool validBox(const bedrocktools::sdk::AABB& box) {
    if (!finiteVec3(box.min) || !finiteVec3(box.max)) return false;
    const float sx = box.max.x - box.min.x;
    const float sy = box.max.y - box.min.y;
    const float sz = box.max.z - box.min.z;
    return sx > 0.05f && sy > 0.05f && sz > 0.05f &&
           sx < 32.0f && sy < 32.0f && sz < 32.0f;
}

inline float safeRange(float value) {
    if (!std::isfinite(value)) return defaultRange;
    return std::clamp(value, minRange, maxRange);
}

inline float safeFovAngle(float value) {
    if (!std::isfinite(value)) return defaultFovAngle;
    return std::clamp(value, minFovAngle, maxFovAngle);
}

inline float safeSmoothSpeed(float value) {
    if (!std::isfinite(value)) return defaultSmoothSpeed;
    return std::clamp(value, minSmoothSpeed, maxSmoothSpeed);
}

inline int safeTargetMode(int mode) {
    return (mode >= 0 && mode < kTargetModeCount) ? mode : TargetBoth;
}

inline int safePriority(int mode) {
    return (mode >= 0 && mode < kPriorityCount) ? mode : PriorityCrosshair;
}

inline int safeAimPoint(int point) {
    return (point >= 0 && point < kAimPointCount) ? point : AimBody;
}

namespace detail {

inline std::string toLowerAscii(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (unsigned char c : input) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

inline std::string_view stripRadioTail(std::string_view value) {
    const std::size_t comma = value.find(',');
    return comma == std::string_view::npos ? value : value.substr(0, comma);
}

inline std::string formatRadio(int index, const char* const* labels, int count) {
    // Launcher radio format (matching Crosshair, HitRange, JumpCircle, Wings,
    // and HitSound): "<selectedIndex>,<label0>,<label1>,...".
    std::string result = std::to_string(index);
    for (int i = 0; i < count; ++i) {
        result.push_back(',');
        result.append(labels[i]);
    }
    return result;
}

inline int parseRadio(std::string_view value, const char* const* labels, int count, int fallback) {
    std::string_view head = stripRadioTail(value);
    while (!head.empty() && std::isspace(static_cast<unsigned char>(head.front()))) {
        head.remove_prefix(1);
    }
    while (!head.empty() && std::isspace(static_cast<unsigned char>(head.back()))) {
        head.remove_suffix(1);
    }
    if (head.empty()) return fallback;

    // The launcher menu reports a plain 0-based numeric index ("0", "1", ...)
    // on selection changes, and saved configs store "<index>,<label0>,...".
    bool allDigits = true;
    for (char c : head) {
        if (!std::isdigit(static_cast<unsigned char>(c))) {
            allDigits = false;
            break;
        }
    }
    if (allDigits) {
        try {
            const int idx = std::stoi(std::string(head));
            if (idx >= 0 && idx < count) return idx;
        } catch (...) {}
        return fallback;
    }

    // Also accept label names ("Players", "Head", ...) for legacy or hand-edited configs.
    const std::string token = toLowerAscii(head);
    for (int i = 0; i < count; ++i) {
        if (token == toLowerAscii(labels[i])) return i;
    }
    return fallback;
}

} // namespace detail

inline std::string targetModeRadioValue(int mode) {
    return detail::formatRadio(safeTargetMode(mode), kTargetModeLabels, kTargetModeCount);
}

inline int targetModeIndex(std::string_view value, int fallback = TargetBoth) {
    return detail::parseRadio(value, kTargetModeLabels, kTargetModeCount, safeTargetMode(fallback));
}

inline std::string priorityRadioValue(int mode) {
    return detail::formatRadio(safePriority(mode), kPriorityLabels, kPriorityCount);
}

inline int priorityIndex(std::string_view value, int fallback = PriorityCrosshair) {
    return detail::parseRadio(value, kPriorityLabels, kPriorityCount, safePriority(fallback));
}

inline std::string aimPointRadioValue(int point) {
    return detail::formatRadio(safeAimPoint(point), kAimPointLabels, kAimPointCount);
}

inline int aimPointIndex(std::string_view value, int fallback = AimBody) {
    return detail::parseRadio(value, kAimPointLabels, kAimPointCount, safeAimPoint(fallback));
}

// Classifies an item's raw name id (e.g. "bow", "minecraft:bow", "crossbow")
// without false-matching unrelated items like "bowl".
inline WeaponKind classifyWeaponName(std::string_view rawName, bool includeCrossbow) {
    std::string name = detail::toLowerAscii(rawName);
    if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
    if (name == "bow") return WeaponKind::Bow;
    if (includeCrossbow && name == "crossbow") return WeaponKind::Crossbow;
    return WeaponKind::None;
}

// Fallback classifier for Item::getDescriptionId (e.g. "item.bow", "item.bow.name").
inline WeaponKind classifyDescriptionId(std::string_view descId, bool includeCrossbow) {
    std::string id = detail::toLowerAscii(descId);
    if (id.rfind("minecraft:", 0) == 0) id.erase(0, 10);
    if (id.rfind("item.", 0) == 0) id.erase(0, 5);
    if (id.size() > 5 && id.compare(id.size() - 5, 5, ".name") == 0) {
        id.erase(id.size() - 5);
    }
    if (id == "bow") return WeaponKind::Bow;
    if (includeCrossbow && id == "crossbow") return WeaponKind::Crossbow;
    return WeaponKind::None;
}

// Exact Minecraft Bedrock BowItem charge curve (verified in BowItem::releaseUsing).
inline float bowChargePower(int ticksDrawn) {
    if (ticksDrawn <= 0) return 0.0f;
    const float t = static_cast<float>(ticksDrawn) / 20.0f;
    const float power = (t * t + 2.0f * t) / 3.0f;
    return std::clamp(power, 0.0f, 1.0f);
}

inline float launchSpeedForWeapon(WeaponKind kind) {
    switch (kind) {
        case WeaponKind::Crossbow: return crossbowLaunchSpeed;
        case WeaponKind::Bow: return bowFullLaunchSpeed;
        case WeaponKind::None:
        default: return bowFullLaunchSpeed;
    }
}

// Wraps an angle in degrees into (-180, +180].
inline float wrapDegrees(float deg) {
    if (!std::isfinite(deg)) return 0.0f;
    deg = std::fmod(deg + 180.0f, 360.0f);
    if (deg < 0.0f) deg += 360.0f;
    return deg - 180.0f;
}

inline float clampPitch(float pitchDeg) {
    if (!std::isfinite(pitchDeg)) return 0.0f;
    return std::clamp(pitchDeg, minPitchDeg, maxPitchDeg);
}

// Converts Minecraft Bedrock Actor::rotation() Vec2{pitchDeg, yawDeg} to a
// unit look direction vector. Matches hitbox.cpp and 1.26.60.X camera math:
//   yaw = 0 -> +Z, yaw = +90 -> -X, yaw = -90 -> +X, pitch = -90 -> +Y.
inline bedrocktools::sdk::Vec3 anglesToDirection(const bedrocktools::sdk::Vec2& rotDeg) {
    const float pitchR = clampPitch(rotDeg.x) * degToRad;
    const float yawR = rotDeg.y * degToRad;
    const float cosP = std::cos(pitchR);
    return {
        -std::sin(yawR) * cosP,
        -std::sin(pitchR),
         std::cos(yawR) * cosP,
    };
}

// Inverse of anglesToDirection: converts a non-zero world delta (dx, dy, dz)
// into Vec2{pitchDeg, yawDeg}.
inline bedrocktools::sdk::Vec2 directionToAngles(const bedrocktools::sdk::Vec3& delta) {
    if (!finiteVec3(delta)) return {0.0f, 0.0f};
    const float horiz = std::hypot(delta.x, delta.z);
    if (horiz < 1e-6f && std::fabs(delta.y) < 1e-6f) return {0.0f, 0.0f};
    const float pitch = clampPitch(-std::atan2(delta.y, horiz) * radToDeg);
    const float yaw = horiz < 1e-6f ? 0.0f : wrapDegrees(std::atan2(-delta.x, delta.z) * radToDeg);
    return {pitch, yaw};
}

// True 3D angle in degrees between two look rotations (in [0, 180]).
inline float angularDistanceDeg(const bedrocktools::sdk::Vec2& a,
                                const bedrocktools::sdk::Vec2& b) {
    const auto va = anglesToDirection(a);
    const auto vb = anglesToDirection(b);
    const float dot = std::clamp(va.x * vb.x + va.y * vb.y + va.z * vb.z, -1.0f, 1.0f);
    return std::acos(dot) * radToDeg;
}

// Player eye position (clamped to box height so sneaking/swimming stays valid).
inline bedrocktools::sdk::Vec3 eyePosition(const bedrocktools::sdk::AABB& box) {
    if (!validBox(box)) return {0.0f, 0.0f, 0.0f};
    const float height = std::max(0.0f, box.max.y - box.min.y);
    const float eyeHeight = std::min(1.62f, height * 0.9f);
    return {
        (box.min.x + box.max.x) * 0.5f,
        box.min.y + eyeHeight,
        (box.min.z + box.max.z) * 0.5f,
    };
}

inline bedrocktools::sdk::Vec3 arrowLaunchOrigin(const bedrocktools::sdk::Vec3& eye) {
    return {eye.x, eye.y - arrowSpawnEyeDrop, eye.z};
}

inline bedrocktools::sdk::Vec3 aimPointOnBox(const bedrocktools::sdk::AABB& box, int aimPoint) {
    if (!validBox(box)) return {0.0f, 0.0f, 0.0f};
    const float cx = (box.min.x + box.max.x) * 0.5f;
    const float cz = (box.min.z + box.max.z) * 0.5f;
    const float height = box.max.y - box.min.y;
    float frac = 0.55f;
    switch (safeAimPoint(aimPoint)) {
        case AimHead: frac = 0.88f; break;
        case AimFeet: frac = 0.12f; break;
        case AimBody:
        default: frac = 0.55f; break;
    }
    return {cx, box.min.y + height * frac, cz};
}

inline bedrocktools::sdk::Vec3 sanitizeVelocity(const bedrocktools::sdk::Vec3& rawVelocity) {
    if (!finiteVec3(rawVelocity)) return {0.0f, 0.0f, 0.0f};
    const float speedSq = rawVelocity.x * rawVelocity.x +
                          rawVelocity.y * rawVelocity.y +
                          rawVelocity.z * rawVelocity.z;
    if (speedSq > maxPredictSpeedPerTick * maxPredictSpeedPerTick) {
        // Reject teleport / respawn position jumps.
        return {0.0f, 0.0f, 0.0f};
    }
    return {
        rawVelocity.x,
        std::clamp(rawVelocity.y, -maxPredictVerticalSpeed, maxPredictVerticalSpeed),
        rawVelocity.z,
    };
}

struct BallisticSolution {
    bool reachable = false;
    bedrocktools::sdk::Vec2 angles{0.0f, 0.0f}; // {pitchDeg, yawDeg}
    float flightTicks = 0.0f;
};

namespace detail {

// Evaluates exact discrete-equivalent vertical displacement y(theta) and flight
// time t(theta) at horizontal distance R for a Minecraft Bedrock arrow with
// initial speed v0, drag k = 0.99, and gravity g = 0.05 per tick.
inline bool evalArrowAtElevation(float R, float v0, float thetaRad,
                                 float& outY, float& outTicks) {
    const float cosT = std::cos(thetaRad);
    if (cosT <= 1e-4f) return false;
    const float S = R / (v0 * cosT);
    const float oneMinusKt = (1.0f - arrowDrag) * S;
    if (oneMinusKt >= 0.999f) return false;
    const float t = std::log(1.0f - oneMinusKt) / std::log(arrowDrag);
    if (!std::isfinite(t) || t < 0.0f) return false;
    const float drop = (arrowGravity / (1.0f - arrowDrag)) * (t - S);
    outY = R * std::tan(thetaRad) - drop;
    outTicks = t;
    return std::isfinite(outY);
}

} // namespace detail

// Solves the exact low-arc launch angles {pitchDeg, yawDeg} and flight time in
// ticks for a Minecraft arrow launched from `launch` to hit `target` at speed `v0`.
inline BallisticSolution solveBallisticAngles(const bedrocktools::sdk::Vec3& launch,
                                              const bedrocktools::sdk::Vec3& target,
                                              float launchSpeed = bowFullLaunchSpeed) {
    BallisticSolution sol{};
    if (!finiteVec3(launch) || !finiteVec3(target)) return sol;
    const float v0 = (std::isfinite(launchSpeed) && launchSpeed > 0.1f)
        ? launchSpeed : bowFullLaunchSpeed;

    const bedrocktools::sdk::Vec3 delta{
        target.x - launch.x,
        target.y - launch.y,
        target.z - launch.z,
    };
    const float R = std::hypot(delta.x, delta.z);
    if (R < 1e-3f) {
        sol.reachable = true;
        sol.angles = directionToAngles(delta);
        sol.flightTicks = std::min(maxLeadTicks, std::fabs(delta.y) / v0);
        return sol;
    }

    const float yawDeg = wrapDegrees(std::atan2(-delta.x, delta.z) * radToDeg);
    const float directTheta = std::atan2(delta.y, R);

    // Maximum elevation where horizontal speed is still large enough to reach R
    // before air drag completely stalls the arrow.
    const float minCos = ((1.0f - arrowDrag) * R) / (v0 * 0.995f);
    if (minCos >= 1.0f) {
        sol.reachable = false;
        sol.angles = directionToAngles(delta);
        sol.flightTicks = std::min(maxLeadTicks, R / v0);
        return sol;
    }

    // Upper limit of the direct (low) trajectory branch.
    const float maxFeasibleTheta = std::min(44.5f * degToRad, std::acos(std::clamp(minCos, 0.0f, 1.0f)) - 1e-3f);
    if (maxFeasibleTheta <= -89.0f * degToRad) {
        sol.reachable = false;
        sol.angles = directionToAngles(delta);
        sol.flightTicks = std::min(maxLeadTicks, R / v0);
        return sol;
    }

    // Fast path: fixed-point iteration on the exact drag+gravity formula.
    float theta = std::clamp(directTheta, -89.0f * degToRad, maxFeasibleTheta);
    bool converged = false;
    float solvedTicks = 0.0f;
    for (int iter = 0; iter < 14; ++iter) {
        float y = 0.0f;
        float t = 0.0f;
        if (!detail::evalArrowAtElevation(R, v0, theta, y, t)) break;
        const float err = delta.y - y;
        if (std::fabs(err) < 1e-4f) {
            converged = true;
            solvedTicks = t;
            break;
        }
        const float drop = R * std::tan(theta) - y;
        const float nextTheta = std::atan2(delta.y + drop, R);
        if (!std::isfinite(nextTheta) || nextTheta > maxFeasibleTheta) break;
        if (std::fabs(nextTheta - theta) < 1e-6f) {
            theta = nextTheta;
            detail::evalArrowAtElevation(R, v0, theta, y, t);
            converged = std::fabs(delta.y - y) < 0.02f;
            solvedTicks = t;
            break;
        }
        theta = nextTheta;
    }

    // Fallback bracketed bisection on [low, peak] for steep/long-range shots
    // near the maximum range boundary where fixed-point iteration slows down.
    if (!converged) {
        float lo = std::clamp(directTheta, -89.0f * degToRad, maxFeasibleTheta);
        // Find the elevation on [lo, maxFeasibleTheta] that maximizes y(theta).
        float hi = maxFeasibleTheta;
        float bestTheta = lo;
        float bestY = -std::numeric_limits<float>::infinity();
        constexpr int samples = 16;
        for (int i = 0; i <= samples; ++i) {
            const float cand = lo + (hi - lo) * (static_cast<float>(i) / static_cast<float>(samples));
            float y = 0.0f, t = 0.0f;
            if (detail::evalArrowAtElevation(R, v0, cand, y, t) && y > bestY) {
                bestY = y;
                bestTheta = cand;
            }
        }
        if (bestY < delta.y) {
            // Physically unreachable even at peak elevation; return direct angle as safe fallback.
            sol.reachable = false;
            sol.angles = directionToAngles(delta);
            sol.flightTicks = std::min(maxLeadTicks, R / v0);
            return sol;
        }
        float a = lo;
        float b = bestTheta;
        float tMid = R / v0;
        for (int i = 0; i < 24; ++i) {
            const float mid = 0.5f * (a + b);
            float y = 0.0f;
            if (!detail::evalArrowAtElevation(R, v0, mid, y, tMid)) {
                b = mid;
                continue;
            }
            if (y < delta.y) a = mid;
            else b = mid;
        }
        theta = 0.5f * (a + b);
        float yFinal = 0.0f;
        detail::evalArrowAtElevation(R, v0, theta, yFinal, solvedTicks);
        converged = true;
    }

    sol.reachable = converged;
    sol.angles = {clampPitch(-theta * radToDeg), yawDeg};
    sol.flightTicks = std::isfinite(solvedTicks) ? solvedTicks : (R / v0);
    return sol;
}

// Solves final aim angles with optional gravity compensation and target velocity lead.
inline BallisticSolution solveAimAngles(const bedrocktools::sdk::Vec3& eye,
                                        const bedrocktools::sdk::Vec3& targetPoint,
                                        const bedrocktools::sdk::Vec3& rawTargetVelocity,
                                        bool gravityCompensation,
                                        bool predictMovement,
                                        float launchSpeed = bowFullLaunchSpeed) {
    const bedrocktools::sdk::Vec3 launch = gravityCompensation ? arrowLaunchOrigin(eye) : eye;
    const bedrocktools::sdk::Vec3 vel = predictMovement
        ? sanitizeVelocity(rawTargetVelocity)
        : bedrocktools::sdk::Vec3{0.0f, 0.0f, 0.0f};
    const float v0 = (std::isfinite(launchSpeed) && launchSpeed > 0.1f)
        ? launchSpeed : bowFullLaunchSpeed;

    auto solveForPoint = [&](const bedrocktools::sdk::Vec3& point) -> BallisticSolution {
        if (gravityCompensation) {
            return solveBallisticAngles(launch, point, v0);
        }
        const bedrocktools::sdk::Vec3 d{point.x - launch.x, point.y - launch.y, point.z - launch.z};
        const float dist = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        return {true, directionToAngles(d), dist / v0};
    };

    BallisticSolution sol = solveForPoint(targetPoint);
    const bool hasVelocity = (vel.x * vel.x + vel.y * vel.y + vel.z * vel.z) > 1e-8f;
    if (!predictMovement || !hasVelocity) return sol;

    float leadTicks = std::clamp(sol.flightTicks, 0.0f, maxLeadTicks);
    for (int pass = 0; pass < 4; ++pass) {
        const bedrocktools::sdk::Vec3 predicted{
            targetPoint.x + vel.x * leadTicks,
            targetPoint.y + vel.y * leadTicks,
            targetPoint.z + vel.z * leadTicks,
        };
        const BallisticSolution next = solveForPoint(predicted);
        if (!next.reachable && gravityCompensation) break;
        sol = next;
        const float nextLead = std::clamp(next.flightTicks, 0.0f, maxLeadTicks);
        if (std::fabs(nextLead - leadTicks) < 0.02f) break;
        leadTicks = nextLead;
    }
    return sol;
}

// Pure callback interface for native BlockSource::isSolidBlockingBlock queries.
struct SightTest {
    using SolidBlockFn = bool (*)(const void* context, int x, int y, int z);
    const void* context = nullptr;
    SolidBlockFn isSolid = nullptr;
    explicit operator bool() const { return isSolid != nullptr; }
};

inline bool voxelIntersectsBox(int x, int y, int z, const bedrocktools::sdk::AABB& box) {
    constexpr float eps = 1e-4f;
    const float fx = static_cast<float>(x);
    const float fy = static_cast<float>(y);
    const float fz = static_cast<float>(z);
    return fx + 1.0f > box.min.x + eps && fx < box.max.x - eps &&
           fy + 1.0f > box.min.y + eps && fy < box.max.y - eps &&
           fz + 1.0f > box.min.z + eps && fz < box.max.z - eps;
}

// Amanatides & Woo 3D voxel DDA raycast from `from` to `to`. Returns true when
// no solid blocking block lies strictly between the eye voxel and target box.
inline bool hasLineOfSight(const bedrocktools::sdk::Vec3& from,
                           const bedrocktools::sdk::Vec3& to,
                           const bedrocktools::sdk::AABB& targetBox,
                           const SightTest& sight) {
    if (!sight) return true;
    if (!finiteVec3(from) || !finiteVec3(to)) return false;

    const float dx = to.x - from.x;
    const float dy = to.y - from.y;
    const float dz = to.z - from.z;
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (dist < 1e-3f) return true;

    int vx = static_cast<int>(std::floor(from.x));
    int vy = static_cast<int>(std::floor(from.y));
    int vz = static_cast<int>(std::floor(from.z));
    const int endX = static_cast<int>(std::floor(to.x));
    const int endY = static_cast<int>(std::floor(to.y));
    const int endZ = static_cast<int>(std::floor(to.z));

    const float invDist = 1.0f / dist;
    const float dirX = dx * invDist;
    const float dirY = dy * invDist;
    const float dirZ = dz * invDist;

    auto initAxis = [](float origin, float dir, int voxel,
                       int& step, float& tMax, float& tDelta) {
        if (std::fabs(dir) < 1e-7f) {
            step = 0;
            tMax = std::numeric_limits<float>::infinity();
            tDelta = std::numeric_limits<float>::infinity();
            return;
        }
        step = dir > 0.0f ? 1 : -1;
        const float nextBoundary = dir > 0.0f
            ? static_cast<float>(voxel + 1)
            : static_cast<float>(voxel);
        tMax = (nextBoundary - origin) / dir;
        tDelta = std::fabs(1.0f / dir);
    };

    int stepX = 0, stepY = 0, stepZ = 0;
    float tMaxX = 0.0f, tMaxY = 0.0f, tMaxZ = 0.0f;
    float tDeltaX = 0.0f, tDeltaY = 0.0f, tDeltaZ = 0.0f;
    initAxis(from.x, dirX, vx, stepX, tMaxX, tDeltaX);
    initAxis(from.y, dirY, vy, stepY, tMaxY, tDeltaY);
    initAxis(from.z, dirZ, vz, stepZ, tMaxZ, tDeltaZ);

    // Cap steps generously for up to maxRange (96 blocks * 3 axes).
    constexpr int maxSteps = 320;
    for (int step = 0; step < maxSteps; ++step) {
        if (vx == endX && vy == endY && vz == endZ) return true;

        float tNext = 0.0f;
        if (tMaxX <= tMaxY && tMaxX <= tMaxZ) {
            tNext = tMaxX;
            vx += stepX;
            tMaxX += tDeltaX;
        } else if (tMaxY <= tMaxZ) {
            tNext = tMaxY;
            vy += stepY;
            tMaxY += tDeltaY;
        } else {
            tNext = tMaxZ;
            vz += stepZ;
            tMaxZ += tDeltaZ;
        }
        if (tNext >= dist - 1e-3f) return true;
        if (voxelIntersectsBox(vx, vy, vz, targetBox)) continue;
        if (sight.isSolid(sight.context, vx, vy, vz)) return false;
    }
    return true;
}

struct VisibleAimPoint {
    bool visible = false;
    bedrocktools::sdk::Vec3 point{0.0f, 0.0f, 0.0f};
};

// Picks the user's preferred aim point if clear; if blocked by a low wall or
// cover, falls back to another visible point on the target's hitbox (e.g. Head
// when peeking over a wall).
inline VisibleAimPoint selectVisibleAimPoint(const bedrocktools::sdk::Vec3& eye,
                                             const bedrocktools::sdk::AABB& box,
                                             int preferredAimPoint,
                                             const SightTest& sight) {
    if (!validBox(box)) return {};
    const int pref = safeAimPoint(preferredAimPoint);
    const bedrocktools::sdk::Vec3 primary = aimPointOnBox(box, pref);
    if (!sight) return {true, primary};
    if (hasLineOfSight(eye, primary, box, sight)) return {true, primary};

    const std::array<int, 3> fallbacks = {AimHead, AimBody, AimFeet};
    for (int cand : fallbacks) {
        if (cand == pref) continue;
        const bedrocktools::sdk::Vec3 pt = aimPointOnBox(box, cand);
        if (hasLineOfSight(eye, pt, box, sight)) return {true, pt};
    }
    return {false, primary};
}

struct TargetCandidate {
    const void* actor = nullptr;
    bedrocktools::sdk::AABB box{};
    bedrocktools::sdk::Vec3 velocity{0.0f, 0.0f, 0.0f};
    bool isPlayer = false;
    bool isMob = false;
    bool isInvisible = false;
};

struct TargetSelectionConfig {
    int targetMode = TargetBoth;
    int priority = PriorityCrosshair;
    int aimPoint = AimBody;
    float maxRange = defaultRange;
    float fovAngle = defaultFovAngle;
    bool gravityCompensation = true;
    bool predictMovement = true;
    bool requireLineOfSight = true;
    bool ignoreInvisible = true;
    float launchSpeed = bowFullLaunchSpeed;
};

struct TargetSelectionResult {
    bool found = false;
    const void* actor = nullptr;
    bedrocktools::sdk::Vec3 aimPoint{0.0f, 0.0f, 0.0f};
    bedrocktools::sdk::Vec2 desiredAngles{0.0f, 0.0f}; // {pitchDeg, yawDeg}
    float distance = 0.0f;
    float angleFromCrosshairDeg = 0.0f;
};

inline bool matchesTargetMode(const TargetCandidate& candidate, int targetMode) {
    switch (safeTargetMode(targetMode)) {
        case TargetPlayers: return candidate.isPlayer;
        case TargetMobs: return candidate.isMob && !candidate.isPlayer;
        case TargetBoth:
        default: return candidate.isPlayer || candidate.isMob;
    }
}

inline TargetSelectionResult selectBestTarget(const std::vector<TargetCandidate>& candidates,
                                              const bedrocktools::sdk::Vec3& eye,
                                              const bedrocktools::sdk::Vec2& currentRotDeg,
                                              const TargetSelectionConfig& config,
                                              const SightTest& sight = {},
                                              const void* stickyActor = nullptr) {
    TargetSelectionResult best{};
    if (!finiteVec3(eye) || !finiteVec2(currentRotDeg)) return best;

    const float rangeLimit = safeRange(config.maxRange);
    const float rangeLimitSq = rangeLimit * rangeLimit;
    const float fovLimit = safeFovAngle(config.fovAngle);
    const bool checkFov = fovLimit < 179.5f;
    const int prio = safePriority(config.priority);
    const SightTest activeSight = config.requireLineOfSight ? sight : SightTest{};

    float bestScore = std::numeric_limits<float>::infinity();
    const TargetCandidate* winner = nullptr;
    bedrocktools::sdk::Vec3 winnerAimPoint{};
    float winnerDist = 0.0f;
    float winnerAngle = 0.0f;

    for (const auto& cand : candidates) {
        if (!cand.actor || !validBox(cand.box)) continue;
        if (!matchesTargetMode(cand, config.targetMode)) continue;
        if (config.ignoreInvisible && cand.isInvisible) continue;

        const bedrocktools::sdk::Vec3 nominalPoint = aimPointOnBox(cand.box, config.aimPoint);
        const float dx0 = nominalPoint.x - eye.x;
        const float dy0 = nominalPoint.y - eye.y;
        const float dz0 = nominalPoint.z - eye.z;
        const float distSq0 = dx0 * dx0 + dy0 * dy0 + dz0 * dz0;
        // Quick coarse range reject before expensive voxel raycast.
        const float coarsePad = 2.0f;
        if (distSq0 > (rangeLimit + coarsePad) * (rangeLimit + coarsePad)) continue;

        const VisibleAimPoint vis = selectVisibleAimPoint(eye, cand.box, config.aimPoint, activeSight);
        if (!vis.visible) continue;

        const bedrocktools::sdk::Vec3 delta{
            vis.point.x - eye.x,
            vis.point.y - eye.y,
            vis.point.z - eye.z,
        };
        const float distSq = delta.x * delta.x + delta.y * delta.y + delta.z * delta.z;
        if (distSq > rangeLimitSq) continue;

        const bedrocktools::sdk::Vec2 directAngles = directionToAngles(delta);
        const float angleDeg = angularDistanceDeg(currentRotDeg, directAngles);
        if (checkFov && angleDeg > fovLimit) continue;

        const float dist = std::sqrt(distSq);
        float score = (prio == PriorityDistance) ? dist : angleDeg;
        if (stickyActor && cand.actor == stickyActor) {
            score *= stickyTargetFactor;
        }
        if (score < bestScore) {
            bestScore = score;
            winner = &cand;
            winnerAimPoint = vis.point;
            winnerDist = dist;
            winnerAngle = angleDeg;
        }
    }

    if (!winner) return best;

    const BallisticSolution sol = solveAimAngles(
        eye, winnerAimPoint, winner->velocity,
        config.gravityCompensation, config.predictMovement, config.launchSpeed);

    best.found = true;
    best.actor = winner->actor;
    best.aimPoint = winnerAimPoint;
    best.desiredAngles = sol.angles;
    best.distance = winnerDist;
    best.angleFromCrosshairDeg = winnerAngle;
    return best;
}

// Frame-rate-independent smoothing alpha so aiming speed matches across
// 20 Hz ticks and 60/90/120 FPS client updates.
inline float smoothFactorForDeltaTime(float smoothSpeedPerTick, float dtSeconds) {
    const float speed = safeSmoothSpeed(smoothSpeedPerTick);
    if (speed >= 0.999f) return 1.0f;
    const float dt = std::isfinite(dtSeconds) ? std::clamp(dtSeconds, 0.001f, 0.10f) : 0.05f;
    return std::clamp(1.0f - std::pow(1.0f - speed, dt / 0.05f), 0.0f, 1.0f);
}

struct TurnStep {
    bool shouldApply = false;
    // Expected change in Actor::mActorRotationComponent {deltaPitchDeg, deltaYawDeg}
    // (negative pitch looks up, positive yaw turns right).
    bedrocktools::sdk::Vec2 rotationDelta{0.0f, 0.0f};
    // Raw Vec2 passed to LocalPlayer::applyTurnDelta(const Vec2&).
    // Verified in 1.26.60.X libminecraftpe.so (0xAF60400 -> 0x11E9D96C ->
    // 0x11E9AA08 -> 0x135228FC): CameraOrbitComponent adds turnDelta.x * DEG2RAD
    // to spherical polar angle [+0x38] (where actor_pitch = +90° - polar) and
    // turnDelta.y * DEG2RAD to azimuth [+0x34] (where actor_yaw = azimuth + 90°).
    // Thus applyTurnDelta produces dPitch = -turnDelta.x and dYaw = +turnDelta.y,
    // so turnDelta = {-deltaPitchDeg, +deltaYawDeg}.
    bedrocktools::sdk::Vec2 turnDelta{0.0f, 0.0f};
};

// Computes both the expected ActorRotation step and the exact Vec2 to pass to
// LocalPlayer::applyTurnDelta so the crosshair moves from `currentRot` toward
// `desiredRot` with optional smoothing and safe pitch clamping.
inline TurnStep computeTurnStep(const bedrocktools::sdk::Vec2& currentRot,
                                const bedrocktools::sdk::Vec2& desiredRot,
                                bool smoothAim,
                                float smoothSpeedPerTick,
                                float dtSeconds) {
    TurnStep out{};
    if (!finiteVec2(currentRot) || !finiteVec2(desiredRot)) return out;

    const float curPitch = clampPitch(currentRot.x);
    const float targetPitch = clampPitch(desiredRot.x);
    const float rawDeltaPitch = targetPitch - curPitch;
    const float rawDeltaYaw = wrapDegrees(desiredRot.y - currentRot.y);

    if (std::fabs(rawDeltaPitch) < deadzoneDeg && std::fabs(rawDeltaYaw) < deadzoneDeg) {
        return out;
    }

    const float alpha = smoothAim ? smoothFactorForDeltaTime(smoothSpeedPerTick, dtSeconds) : 1.0f;
    const float nextPitch = clampPitch(curPitch + rawDeltaPitch * alpha);
    const float stepPitch = nextPitch - curPitch;
    const float stepYaw = rawDeltaYaw * alpha;

    if (!std::isfinite(stepPitch) || !std::isfinite(stepYaw)) return out;
    if (std::fabs(stepPitch) < 1e-4f && std::fabs(stepYaw) < 1e-4f) return out;

    out.shouldApply = true;
    out.rotationDelta = {stepPitch, stepYaw};
    out.turnDelta = {-stepPitch, stepYaw};
    return out;
}

// Tracks queued ActorRotation increments between frames so that if Bedrock's
// Actor::mActorRotationComponent has not flushed previously queued deltas yet
// (including 1-frame ECS pipeline delay), we never double-queue and overshoot.
struct PendingTurnTracker {
    bool hasObserved = false;
    bedrocktools::sdk::Vec2 lastObservedRot{0.0f, 0.0f};
    bedrocktools::sdk::Vec2 pendingDelta{0.0f, 0.0f}; // in ActorRotation space {+dPitch, +dYaw}
    float staleSeconds = 0.0f;

    void reset() {
        hasObserved = false;
        lastObservedRot = {0.0f, 0.0f};
        pendingDelta = {0.0f, 0.0f};
        staleSeconds = 0.0f;
    }

    static float remainingPending(float pending, float observedChange) {
        if (pending > 0.0f && observedChange > 0.0f) {
            return std::max(0.0f, pending - observedChange);
        }
        if (pending < 0.0f && observedChange < 0.0f) {
            return std::min(0.0f, pending - observedChange);
        }
        return 0.0f;
    }

    bedrocktools::sdk::Vec2 effectiveRotation(const bedrocktools::sdk::Vec2& observedRot,
                                              float dtSeconds) {
        if (!finiteVec2(observedRot)) return {0.0f, 0.0f};
        const float dt = std::isfinite(dtSeconds) ? std::max(0.0f, dtSeconds) : 0.0f;

        if (!hasObserved) {
            hasObserved = true;
            lastObservedRot = observedRot;
            pendingDelta = {0.0f, 0.0f};
            staleSeconds = 0.0f;
            return observedRot;
        }

        const float obsDeltaPitch = observedRot.x - lastObservedRot.x;
        const float obsDeltaYaw = wrapDegrees(observedRot.y - lastObservedRot.y);
        const bool changed = std::fabs(obsDeltaPitch) > 1e-4f || std::fabs(obsDeltaYaw) > 1e-4f;

        if (changed) {
            lastObservedRot = observedRot;
            pendingDelta.x = remainingPending(pendingDelta.x, obsDeltaPitch);
            pendingDelta.y = remainingPending(pendingDelta.y, obsDeltaYaw);
            staleSeconds = 0.0f;
        } else {
            staleSeconds += dt;
            if (staleSeconds >= pendingRotationTimeoutSeconds) {
                pendingDelta = {0.0f, 0.0f};
                staleSeconds = 0.0f;
            }
        }

        return {
            clampPitch(lastObservedRot.x + pendingDelta.x),
            wrapDegrees(lastObservedRot.y + pendingDelta.y),
        };
    }

    void recordApplied(const bedrocktools::sdk::Vec2& actorRotationDelta) {
        if (!finiteVec2(actorRotationDelta)) return;
        pendingDelta.x = std::clamp(pendingDelta.x + actorRotationDelta.x, -180.0f, 180.0f);
        pendingDelta.y = wrapDegrees(pendingDelta.y + actorRotationDelta.y);
    }
};

} // namespace autobow
