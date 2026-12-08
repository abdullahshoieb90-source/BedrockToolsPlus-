#pragma once

// Pure target-selection and assist-step logic for the Aim Assist module.
// Kept free of Minecraft hooks, JNI, and JSON dependencies so the whole
// pipeline can be exercised by host-side C++20 unit tests.
//
// Aim Assist is deliberately NOT a snap aimbot (that is what AutoBow does
// while a bow is drawn): it applies only a fraction ("Strength") of the
// remaining angle to the nearest suitable target inside a small cone, so
// the player's own aiming stays in charge and the crosshair is gently
// pulled onto the target instead of teleporting there. Strength = 1.0 is
// the strongest setting and, together with the per-tick turn cap below,
// still converges over a few ticks rather than in a single frame.
//
// The angle math, voxel line-of-sight test, radio parsing, and the
// pending-turn tracker are shared with AutoBow (autobow_aim.hpp): they are
// generic aiming primitives, and duplicating them would only risk the two
// modules disagreeing about what "toward the target" means. What lives
// here is everything AutoBow does not need: direct (non-ballistic) angles,
// the strength-scaled assist step, and the activation gating.

#include "../misc/autobow_aim.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace aimassist {

// Slider bounds and defaults (also referenced by ModuleMenu.cpp). The range
// defaults to a melee-friendly 6 blocks (survival reach is 3, creative 5,
// so the assist engages a little before a swing can connect); it may be
// raised toward bow/trident distances, but for a drawn bow AutoBow remains
// the right tool because it also solves the arrow's gravity drop.
inline constexpr float minRange = 2.0f;
inline constexpr float maxRange = 32.0f;
inline constexpr float defaultRange = 6.0f;

inline constexpr float minFovAngle = 5.0f;
inline constexpr float maxFovAngle = 90.0f;
inline constexpr float defaultFovAngle = 30.0f;

inline constexpr float minStrength = 0.05f;
inline constexpr float maxStrength = 1.0f;
inline constexpr float defaultStrength = 0.35f;

// Per-axis deadzone: below this remaining angle the assist leaves the
// crosshair alone, so a converged target does not jitter around the point.
inline constexpr float deadzoneDeg = 0.25f;
// Hard cap on one tick's correction (scaled by dt, so it is a rate). At the
// strongest setting a 90-degree cone edge still takes several ticks to
// reach, which is what keeps even Strength = 1.0 from reading as a snap.
inline constexpr float maxTurnDegPerTick = 20.0f;
// How long after an attack (AttackEvent / UseItemAsAttack) the
// "While Attacking" activation stays satisfied.
inline constexpr float attackWindowSeconds = 0.30f;
// Fixed one-tick lead used when movement prediction is on. Melee hits
// resolve on the current tick position, so the lead only compensates the
// one-tick network/render delay, unlike AutoBow's flight-time lead.
inline constexpr float predictTicks = 1.0f;

// Activation radio options.
inline constexpr int ActivationAlways = 0;
inline constexpr int ActivationWhileAttacking = 1;
inline constexpr int ActivationWhileHoldingAttack = 2;
inline constexpr const char* kActivationLabels[] = {
    "Always", "While Attacking", "While Holding Attack"};
inline constexpr int kActivationCount = 3;

inline float safeRange(float value) {
    if (!std::isfinite(value)) return defaultRange;
    return std::clamp(value, minRange, maxRange);
}

inline float safeFovAngle(float value) {
    if (!std::isfinite(value)) return defaultFovAngle;
    return std::clamp(value, minFovAngle, maxFovAngle);
}

inline float safeStrength(float value) {
    if (!std::isfinite(value)) return defaultStrength;
    return std::clamp(value, minStrength, maxStrength);
}

inline int safeActivation(int mode) {
    return (mode >= 0 && mode < kActivationCount) ? mode : ActivationAlways;
}

inline std::string activationRadioValue(int mode) {
    return autobow::detail::formatRadio(
        safeActivation(mode), kActivationLabels, kActivationCount);
}

inline int activationIndex(std::string_view value, int fallback = ActivationAlways) {
    return autobow::detail::parseRadio(
        value, kActivationLabels, kActivationCount, safeActivation(fallback));
}

// The target-mode / priority / aim-point radios share AutoBow's labels and
// wire format, so the module reuses those helpers directly.

// Whether the chosen activation mode currently permits assisting.
// `attackFresh` = an attack landed within attackWindowSeconds;
// `attackHeld` = the primary mouse button is currently down.
inline bool isActivationSatisfied(int activationMode, bool attackFresh, bool attackHeld) {
    switch (safeActivation(activationMode)) {
        case ActivationWhileAttacking: return attackFresh;
        case ActivationWhileHoldingAttack: return attackHeld;
        case ActivationAlways:
        default: return true;
    }
}

// True when `secondsSinceAttack` is a finite, non-negative age inside the
// attack window. NaN (no attack recorded yet) never counts as fresh.
inline bool isAttackFresh(float secondsSinceAttack) {
    return std::isfinite(secondsSinceAttack) && secondsSinceAttack >= 0.0f &&
           secondsSinceAttack <= attackWindowSeconds;
}

struct Config {
    int targetMode = autobow::TargetBoth;
    int priority = autobow::PriorityCrosshair;
    int aimPoint = autobow::AimBody;
    int activation = ActivationAlways;
    float maxRange = defaultRange;
    float fovAngle = defaultFovAngle;
    float strength = defaultStrength;
    bool assistPitch = true;
    bool predictMovement = false;
    bool requireLineOfSight = true;
    bool ignoreInvisible = true;
};

struct SelectionResult {
    bool found = false;
    const void* actor = nullptr;
    bedrocktools::sdk::Vec3 aimPoint{0.0f, 0.0f, 0.0f};
    // Direct angles {pitchDeg, yawDeg} from the eye to the aim point (with
    // the optional one-tick prediction lead applied). No gravity drop:
    // a melee swing, trident throw, or crosshair confirmation hits where
    // the crosshair points right now.
    bedrocktools::sdk::Vec2 desiredAngles{0.0f, 0.0f};
    float distance = 0.0f;
    float angleFromCrosshairDeg = 0.0f;
};

// Picks the best target for the assist: inside `maxRange` and the FOV cone,
// visible (when line-of-sight is required), matching the target mode, and
// scored by angle-from-crosshair or distance. The previously locked actor
// gets AutoBow's sticky hysteresis so the assist does not flicker between
// two equally close targets tick to tick.
inline SelectionResult selectBestTarget(
    const std::vector<autobow::TargetCandidate>& candidates,
    const bedrocktools::sdk::Vec3& eye,
    const bedrocktools::sdk::Vec2& currentRotDeg,
    const Config& config,
    const autobow::SightTest& sight = {},
    const void* stickyActor = nullptr) {
    SelectionResult best{};
    if (!autobow::finiteVec3(eye) || !autobow::finiteVec2(currentRotDeg)) return best;

    const float rangeLimit = safeRange(config.maxRange);
    const float rangeLimitSq = rangeLimit * rangeLimit;
    const float fovLimit = safeFovAngle(config.fovAngle);
    const int prio = autobow::safePriority(config.priority);
    const autobow::SightTest activeSight = config.requireLineOfSight ? sight : autobow::SightTest{};

    float bestScore = std::numeric_limits<float>::infinity();
    const autobow::TargetCandidate* winner = nullptr;
    bedrocktools::sdk::Vec3 winnerAimPoint{};
    bedrocktools::sdk::Vec2 winnerDesiredAngles{};
    float winnerDist = 0.0f;
    float winnerAngle = 0.0f;

    for (const auto& cand : candidates) {
        if (!cand.actor || !autobow::validBox(cand.box)) continue;
        if (!autobow::matchesTargetMode(cand, config.targetMode)) continue;
        if (config.ignoreInvisible && cand.isInvisible) continue;

        const bedrocktools::sdk::Vec3 nominalPoint = autobow::aimPointOnBox(cand.box, config.aimPoint);
        const float dx0 = nominalPoint.x - eye.x;
        const float dy0 = nominalPoint.y - eye.y;
        const float dz0 = nominalPoint.z - eye.z;
        const float distSq0 = dx0 * dx0 + dy0 * dy0 + dz0 * dz0;
        // Quick coarse range reject before the expensive voxel raycast.
        const float coarsePad = 2.0f;
        if (distSq0 > (rangeLimit + coarsePad) * (rangeLimit + coarsePad)) continue;

        const autobow::VisibleAimPoint vis =
            autobow::selectVisibleAimPoint(eye, cand.box, config.aimPoint, activeSight);
        if (!vis.visible) continue;

        const bedrocktools::sdk::Vec3 delta{
            vis.point.x - eye.x,
            vis.point.y - eye.y,
            vis.point.z - eye.z,
        };
        const float distSq = delta.x * delta.x + delta.y * delta.y + delta.z * delta.z;
        if (distSq > rangeLimitSq) continue;

        const bedrocktools::sdk::Vec2 directAngles = autobow::directionToAngles(delta);
        const float angleDeg = autobow::angularDistanceDeg(currentRotDeg, directAngles);
        if (angleDeg > fovLimit) continue;

        // Optional one-tick lead: aim where the target is about to be, not
        // where it was when its box was sampled. The FOV/range eligibility
        // above stays based on the current position.
        bedrocktools::sdk::Vec2 desiredAngles = directAngles;
        if (config.predictMovement) {
            const bedrocktools::sdk::Vec3 vel = autobow::sanitizeVelocity(cand.velocity);
            const bedrocktools::sdk::Vec3 predicted{
                vis.point.x + vel.x * predictTicks,
                vis.point.y + vel.y * predictTicks,
                vis.point.z + vel.z * predictTicks,
            };
            const bedrocktools::sdk::Vec3 pDelta{
                predicted.x - eye.x,
                predicted.y - eye.y,
                predicted.z - eye.z,
            };
            desiredAngles = autobow::directionToAngles(pDelta);
        }

        const float dist = std::sqrt(distSq);
        float score = (prio == autobow::PriorityDistance) ? dist : angleDeg;
        if (stickyActor && cand.actor == stickyActor) {
            score *= autobow::stickyTargetFactor;
        }
        if (score < bestScore) {
            bestScore = score;
            winner = &cand;
            winnerAimPoint = vis.point;
            winnerDesiredAngles = desiredAngles;
            winnerDist = dist;
            winnerAngle = angleDeg;
        }
    }

    if (!winner) return best;

    best.found = true;
    best.actor = winner->actor;
    best.aimPoint = winnerAimPoint;
    best.desiredAngles = winnerDesiredAngles;
    best.distance = winnerDist;
    best.angleFromCrosshairDeg = winnerAngle;
    return best;
}

// Computes one assist step from `currentRot` toward `desiredRot`. The step
// is the remaining angle scaled by the frame-rate-independent strength
// factor (the same curve AutoBow uses for its smoothing, with Strength in
// the role of the per-tick speed), optionally pitch-free, and capped to
// maxTurnDegPerTick worth of rotation. Returns AutoBow's TurnStep so the
// verified `turnDelta = {-dPitch, +dYaw}` convention is shared, not
// re-derived: dPitch = -turnDelta.x and dYaw = +turnDelta.y.
inline autobow::TurnStep computeAssistStep(const bedrocktools::sdk::Vec2& currentRot,
                                           const bedrocktools::sdk::Vec2& desiredRot,
                                           float strength,
                                           bool assistPitch,
                                           float dtSeconds) {
    autobow::TurnStep out{};
    if (!autobow::finiteVec2(currentRot) || !autobow::finiteVec2(desiredRot)) return out;

    const float curPitch = autobow::clampPitch(currentRot.x);
    const float targetPitch = autobow::clampPitch(desiredRot.x);
    const float deltaPitch = assistPitch ? (targetPitch - curPitch) : 0.0f;
    const float deltaYaw = autobow::wrapDegrees(desiredRot.y - currentRot.y);

    const bool pitchInside = !assistPitch || std::fabs(deltaPitch) < deadzoneDeg;
    if (pitchInside && std::fabs(deltaYaw) < deadzoneDeg) return out;

    const float dt = std::isfinite(dtSeconds) ? std::clamp(dtSeconds, 0.001f, 0.10f) : 0.05f;
    const float alpha = autobow::smoothFactorForDeltaTime(safeStrength(strength), dt);
    float stepPitch = deltaPitch * alpha;
    float stepYaw = deltaYaw * alpha;

    const float stepLen = std::hypot(stepPitch, stepYaw);
    const float maxStep = maxTurnDegPerTick * (dt / 0.05f);
    if (stepLen > maxStep && stepLen > 1e-6f) {
        const float scale = maxStep / stepLen;
        stepPitch *= scale;
        stepYaw *= scale;
    }

    if (!std::isfinite(stepPitch) || !std::isfinite(stepYaw)) return out;
    if (std::fabs(stepPitch) < 1e-4f && std::fabs(stepYaw) < 1e-4f) return out;

    out.shouldApply = true;
    out.rotationDelta = {stepPitch, stepYaw};
    out.turnDelta = {-stepPitch, stepYaw};
    return out;
}

} // namespace aimassist
