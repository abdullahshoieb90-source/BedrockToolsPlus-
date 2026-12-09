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
// 360 = a full circle: angular distance never exceeds 180deg, so any
// setting >= 180 already admits targets anywhere around the player;
// the slider still goes to 360 so the cone reads as a full turn.
inline constexpr float maxFovAngle = 360.0f;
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
//
// This stateless step is kept as the reference/proportional controller.
// The module itself drives the crosshair through AssistSmoother below,
// which wraps the same rate curve in a velocity ramp: at high Strength
// the plain step's factor reaches 1.0, so the turn velocity would jump
// straight to the cap and stop dead at the deadzone -- exactly the snap
// the smoother exists to remove.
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

// ---- Velocity-smoothed assist ---------------------------------------------
//
// AssistSmoother keeps a persistent angular velocity AND acceleration
// (deg/sec and deg/sec^2, in ActorRotation space) and drives them
// toward the proportional controller's desired velocity under both an
// acceleration limit and a jerk limit, plus a braking curve near the
// target:
//
//   desiredVel = rate(Strength) * remainingAngle     (the old step's rate,
//                                                      with Strength capped
//                                                      at 0.80 so the rate
//                                                      stays finite)
//   desiredVel clamped to sqrt(2 * accel * remaining) (can still stop in
//                                                      time -> smooth settle)
//   accel      moves toward the accel that would reach desiredVel this
//              frame, itself limited to a max change of jerk * dt --
//              so the acceleration ramps in/out (an S-curve velocity
//              profile) instead of jumping straight to its limit
//   velocity   += accel * dt
//   step       = trapezoid(vOld, vNew) * dt, clamped per-axis so it can
//                never move away from the target or overshoot it
//
// Both limits grow with Strength (accel quadratically, and the time
// the acceleration is allowed to take to ramp up grows linearly), so
// the smoothing is barely felt at gentle settings (the exponential
// pull is already smooth there) and takes over exactly where the
// plain step would snap: high Strength now eases the turn velocity
// up over several frames, cruises at the same 20deg/tick-equivalent
// rate cap, and brakes into the deadzone instead of stopping dead.
// Reset the smoother whenever the lock is dropped or the target
// changes, so velocity toward a stale target never leaks into the
// next pull.
inline constexpr float maxTurnRateDegPerSec = maxTurnDegPerTick / 0.05f;
inline constexpr float minAccelDegPerSec2 = 1800.0f;
inline constexpr float maxAccelDegPerSec2 = 7000.0f;

// Exponential approach rate (1/sec) for a Strength setting: the rate the
// stateless step's per-tick factor implies, capped so Strength = 1.0
// stays a fast-but-finite pull instead of an instant jump to the target.
inline float turnRateForStrength(float strength) {
    const float s = std::min(safeStrength(strength), 0.80f);
    return std::clamp(-std::log(1.0f - s) / 0.05f, 1.0f, 32.5f);
}

// Turn acceleration limit (deg/sec^2) for a Strength setting. Quadratic
// in Strength: gentle settings keep essentially the plain exponential
// feel, strong settings get a longer, smoother velocity ramp.
inline float maxAccelForStrength(float strength) {
    const float s = safeStrength(strength);
    return minAccelDegPerSec2 + (maxAccelDegPerSec2 - minAccelDegPerSec2) * s * s;
}

// Jerk limit (deg/sec^3): how fast the acceleration itself may change.
// Defined through the time the acceleration is allowed to take to ramp
// from zero to its limit, which grows linearly with Strength (30ms at
// the weakest setting, 80ms at Strength = 1.0) -- so stronger pulls
// not only accelerate harder, they also ease into that acceleration
// more gradually. This is what turns the velocity profile from a
// trapezoid into an S-curve.
inline float maxJerkForStrength(float strength) {
    const float s = safeStrength(strength);
    const float rampSeconds = 0.030f + 0.050f * s;
    return maxAccelForStrength(s) / rampSeconds;
}

struct AssistSmoother {
    // Current turn velocity in ActorRotation space {pitchDeg, yawDeg}/sec:
    // positive pitch velocity looks down, positive yaw turns right.
    bedrocktools::sdk::Vec2 velocityDegPerSec{0.0f, 0.0f};
    // Current turn acceleration in the same space, deg/sec^2. Jerk
    // limiting keeps this continuous between frames.
    bedrocktools::sdk::Vec2 accelDegPerSec2{0.0f, 0.0f};

    void reset() {
        velocityDegPerSec = {0.0f, 0.0f};
        accelDegPerSec2 = {0.0f, 0.0f};
    }

    autobow::TurnStep step(const bedrocktools::sdk::Vec2& currentRot,
                           const bedrocktools::sdk::Vec2& desiredRot,
                           float strength,
                           bool assistPitch,
                           float dtSeconds) {
        autobow::TurnStep out{};
        if (!autobow::finiteVec2(currentRot) || !autobow::finiteVec2(desiredRot)) {
            reset();
            return out;
        }

        const float curPitch = autobow::clampPitch(currentRot.x);
        const float targetPitch = autobow::clampPitch(desiredRot.x);
        const float errorPitch = assistPitch ? (targetPitch - curPitch) : 0.0f;
        const float errorYaw = autobow::wrapDegrees(desiredRot.y - currentRot.y);

        const bool pitchInside = !assistPitch || std::fabs(errorPitch) < deadzoneDeg;
        const bool yawInside = std::fabs(errorYaw) < deadzoneDeg;
        if (pitchInside && yawInside) {
            reset();
            return out;
        }

        const float dt = std::isfinite(dtSeconds) ? std::clamp(dtSeconds, 0.001f, 0.10f) : 0.05f;
        const float rate = turnRateForStrength(strength);
        const float accel = maxAccelForStrength(strength);
        const float jerk = maxJerkForStrength(strength);

        // Desired velocity per axis: proportional to the remaining angle,
        // braked so the turn can still stop before the deadzone edge.
        float desiredVelPitch = 0.0f;
        float desiredVelYaw = 0.0f;
        if (!pitchInside) {
            const float brake = std::sqrt(2.0f * accel * std::max(std::fabs(errorPitch) - deadzoneDeg, 0.0f));
            desiredVelPitch = std::clamp(rate * errorPitch, -brake, brake);
        }
        if (!yawInside) {
            const float brake = std::sqrt(2.0f * accel * std::max(std::fabs(errorYaw) - deadzoneDeg, 0.0f));
            desiredVelYaw = std::clamp(rate * errorYaw, -brake, brake);
        }

        // Jerk-limited acceleration: each axis' acceleration moves
        // toward the value that would reach the desired velocity this
        // frame (clamped to the accel limit), but by at most jerk*dt --
        // the acceleration itself ramps smoothly instead of jumping.
        // Velocity then integrates that acceleration, and the speed is
        // capped at the same rate the stateless step's per-tick cap
        // implies (scaling the acceleration along with the velocity so
        // the two stay consistent).
        auto axisAccel = [&](float vel, float acc, float desiredVel) {
            const float needed = std::clamp((desiredVel - vel) / dt, -accel, accel);
            return acc + std::clamp(needed - acc, -jerk * dt, jerk * dt);
        };
        float newAccelPitch = axisAccel(velocityDegPerSec.x, accelDegPerSec2.x, desiredVelPitch);
        float newAccelYaw = axisAccel(velocityDegPerSec.y, accelDegPerSec2.y, desiredVelYaw);
        if (!assistPitch) newAccelPitch = 0.0f;
        float newVelPitch = velocityDegPerSec.x + newAccelPitch * dt;
        float newVelYaw = velocityDegPerSec.y + newAccelYaw * dt;
        const float speed = std::hypot(newVelPitch, newVelYaw);
        if (speed > maxTurnRateDegPerSec && speed > 1e-6f) {
            const float scale = maxTurnRateDegPerSec / speed;
            newVelPitch *= scale;
            newVelYaw *= scale;
            newAccelPitch *= scale;
            newAccelYaw *= scale;
        }

        // Trapezoid integration: the step is the average of the velocity
        // before and after this frame's acceleration, so a ramp-up frame
        // moves half-way instead of jumping at the new velocity.
        float stepPitch = 0.5f * (velocityDegPerSec.x + newVelPitch) * dt;
        float stepYaw = 0.5f * (velocityDegPerSec.y + newVelYaw) * dt;
        if (!assistPitch) stepPitch = 0.0f;

        // Never move away from the target (e.g. while the velocity is
        // still reversing after the target jumped to the other side) and
        // never overshoot it in one frame.
        if (errorPitch > 0.0f) stepPitch = std::clamp(stepPitch, 0.0f, errorPitch);
        else if (errorPitch < 0.0f) stepPitch = std::clamp(stepPitch, errorPitch, 0.0f);
        else stepPitch = 0.0f;
        if (errorYaw > 0.0f) stepYaw = std::clamp(stepYaw, 0.0f, errorYaw);
        else if (errorYaw < 0.0f) stepYaw = std::clamp(stepYaw, errorYaw, 0.0f);
        else stepYaw = 0.0f;

        // Physical pitch clamp: a step that would cross it is shortened
        // and the pitch velocity is spent.
        const float steppedPitch = curPitch + stepPitch;
        const float clampedPitch = autobow::clampPitch(steppedPitch);
        if (clampedPitch != steppedPitch) {
            stepPitch = clampedPitch - curPitch;
            newVelPitch = 0.0f;
            newAccelPitch = 0.0f;
        }

        velocityDegPerSec = {newVelPitch, newVelYaw};
        accelDegPerSec2 = {newAccelPitch, newAccelYaw};

        if (!std::isfinite(stepPitch) || !std::isfinite(stepYaw)) return out;
        if (std::fabs(stepPitch) < 1e-4f && std::fabs(stepYaw) < 1e-4f) return out;

        out.shouldApply = true;
        out.rotationDelta = {stepPitch, stepYaw};
        out.turnDelta = {-stepPitch, stepYaw};
        return out;
    }
};

} // namespace aimassist
