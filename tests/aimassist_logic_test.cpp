// Pure-logic unit tests for Aim Assist (aimassist_logic.hpp).
// Covers sanitizers, radio wire format, activation gating, target
// selection (mode / priority / FOV / range / LOS / sticky), movement
// prediction, and the strength-scaled assist step (frame-rate
// independence, deadzone, pitch toggle, turn cap, yaw seam, and the
// verified applyTurnDelta sign convention).
// Build via ./scripts/run_tests.sh.

#include "modules/player/aimassist_logic.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>
#include <vector>

namespace {

using bedrocktools::sdk::AABB;
using bedrocktools::sdk::Vec2;
using bedrocktools::sdk::Vec3;

bool near(float a, float b, float eps = 1e-3f) {
    return std::fabs(a - b) <= eps;
}

AABB boxAt(float x, float y, float z, float halfWidth = 0.3f, float height = 1.8f) {
    return {{x - halfWidth, y, z - halfWidth}, {x + halfWidth, y + height, z + halfWidth}};
}

autobow::TargetCandidate candidateAt(const void* actor, float x, float y, float z,
                                     bool isPlayer, bool isMob) {
    autobow::TargetCandidate cand{};
    cand.actor = actor;
    cand.box = boxAt(x, y, z);
    cand.isPlayer = isPlayer;
    cand.isMob = isMob;
    return cand;
}

// Fake solid-block world: a wall plane at z == solidWallZ.
struct FakeSightWorld {
    int solidWallZ = 999999;
};

bool fakeIsSolid(const void* context, int x, int y, int z) {
    (void)x;
    (void)y;
    return z == static_cast<const FakeSightWorld*>(context)->solidWallZ;
}

// Applies a TurnStep the way 1.26.60.X CameraOrbitComponent does:
// positive turnDelta.x looks up (pitch decreases), positive turnDelta.y
// turns right (yaw increases).
Vec2 applyStep(Vec2 rot, const autobow::TurnStep& step) {
    rot.x = autobow::clampPitch(rot.x - step.turnDelta.x);
    rot.y = autobow::wrapDegrees(rot.y + step.turnDelta.y);
    return rot;
}

} // namespace

int main() {
    // ---- Sanitizers -------------------------------------------------------
    assert(near(aimassist::safeRange(0.5f), aimassist::minRange));
    assert(near(aimassist::safeRange(500.0f), aimassist::maxRange));
    assert(near(aimassist::safeRange(6.0f), 6.0f));
    assert(near(aimassist::safeRange(std::numeric_limits<float>::quiet_NaN()), aimassist::defaultRange));
    assert(near(aimassist::safeFovAngle(1.0f), aimassist::minFovAngle));
    assert(near(aimassist::safeFovAngle(180.0f), 180.0f)); // inside the 360 max
    assert(near(aimassist::safeFovAngle(720.0f), aimassist::maxFovAngle));
    assert(near(aimassist::maxFovAngle, 360.0f));
    assert(near(aimassist::safeStrength(0.0f), aimassist::minStrength));
    assert(near(aimassist::safeStrength(2.0f), aimassist::maxStrength));
    assert(near(aimassist::safeStrength(std::numeric_limits<float>::quiet_NaN()), aimassist::defaultStrength));
    assert(aimassist::safeActivation(99) == aimassist::ActivationAlways);
    assert(aimassist::safeActivation(-1) == aimassist::ActivationAlways);

    // ---- Radio wire format -------------------------------------------------
    assert(aimassist::activationRadioValue(aimassist::ActivationAlways) ==
           "0,Always,While Attacking,While Holding Attack");
    assert(aimassist::activationRadioValue(aimassist::ActivationWhileHoldingAttack) ==
           "2,Always,While Attacking,While Holding Attack");
    assert(aimassist::activationIndex("0") == aimassist::ActivationAlways);
    assert(aimassist::activationIndex("1") == aimassist::ActivationWhileAttacking);
    assert(aimassist::activationIndex("2,Always,While Attacking,While Holding Attack") ==
           aimassist::ActivationWhileHoldingAttack);
    assert(aimassist::activationIndex("while attacking") == aimassist::ActivationWhileAttacking);
    assert(aimassist::activationIndex("nonsense", aimassist::ActivationWhileAttacking) ==
           aimassist::ActivationWhileAttacking);

    // ---- Activation gating ---------------------------------------------------
    assert(aimassist::isActivationSatisfied(aimassist::ActivationAlways, false, false));
    assert(!aimassist::isActivationSatisfied(aimassist::ActivationWhileAttacking, false, true));
    assert(aimassist::isActivationSatisfied(aimassist::ActivationWhileAttacking, true, false));
    assert(!aimassist::isActivationSatisfied(aimassist::ActivationWhileHoldingAttack, true, false));
    assert(aimassist::isActivationSatisfied(aimassist::ActivationWhileHoldingAttack, false, true));
    assert(aimassist::isAttackFresh(0.0f));
    assert(aimassist::isAttackFresh(aimassist::attackWindowSeconds));
    assert(!aimassist::isAttackFresh(aimassist::attackWindowSeconds + 0.01f));
    assert(!aimassist::isAttackFresh(-0.1f));
    assert(!aimassist::isAttackFresh(std::numeric_limits<float>::quiet_NaN()));

    // ---- Target selection ----------------------------------------------------
    // Eye at (0, 65, 0) roughly (box at origin, eye height clamped);
    // looking south (+Z, yaw 0). Targets are placed in front of the eye.
    const Vec3 eye{0.0f, 64.9f, 0.0f};
    const Vec2 lookingSouth{0.0f, 0.0f};
    int mobA = 1, mobB = 2, playerC = 3;

    aimassist::Config cfg{};
    cfg.maxRange = 6.0f;
    cfg.fovAngle = 30.0f;

    {
        std::vector<autobow::TargetCandidate> cands = {
            candidateAt(&mobA, 0.0f, 64.0f, 4.0f, false, true),    // dead ahead, 4 blocks
            candidateAt(&mobB, 2.0f, 64.0f, 4.0f, false, true),    // ~26.6 deg off-axis
            candidateAt(&playerC, 0.0f, 64.0f, 2.0f, true, false), // dead ahead, 2 blocks
        };
        cfg.targetMode = autobow::TargetMobs;
        cfg.priority = autobow::PriorityCrosshair;
        auto res = aimassist::selectBestTarget(cands, eye, lookingSouth, cfg);
        assert(res.found && res.actor == &mobA); // smallest angle wins for mobs

        cfg.targetMode = autobow::TargetPlayers;
        res = aimassist::selectBestTarget(cands, eye, lookingSouth, cfg);
        assert(res.found && res.actor == &playerC);

        cfg.targetMode = autobow::TargetBoth;
        cfg.priority = autobow::PriorityDistance;
        res = aimassist::selectBestTarget(cands, eye, lookingSouth, cfg);
        assert(res.found && res.actor == &playerC); // nearest wins

        cfg.priority = autobow::PriorityCrosshair;
        res = aimassist::selectBestTarget(cands, eye, lookingSouth, cfg);
        assert(res.found && res.actor == &mobA); // tied angle with playerC? mobA/playerC both ~0 deg;
        // playerC is at z=2 dead ahead too, so either dead-ahead target may
        // win on angle; both angles are ~0. Accept either dead-ahead actor.
        assert(res.actor == &mobA || res.actor == &playerC);
        assert(res.angleFromCrosshairDeg < 2.0f);
        assert(res.distance > 0.0f && res.distance <= cfg.maxRange + 0.5f);
    }

    // Out of range: nothing inside 6 blocks.
    {
        std::vector<autobow::TargetCandidate> far = {
            candidateAt(&mobA, 0.0f, 64.0f, 10.0f, false, true),
        };
        cfg.targetMode = autobow::TargetBoth;
        assert(!aimassist::selectBestTarget(far, eye, lookingSouth, cfg).found);
        cfg.maxRange = 32.0f;
        assert(aimassist::selectBestTarget(far, eye, lookingSouth, cfg).found);
        cfg.maxRange = 6.0f;
    }

    // Outside the cone: a 60-degree-off-axis target needs a cone wider
    // than 60; a target behind the player (~180deg) needs the cone
    // widened past 180 -- the 360 maximum is a full circle and admits
    // targets in every direction. (sin60, cos60) direction at 4 blocks.
    {
        const float off60x = 4.0f * 0.866f;
        const float off60z = 4.0f * 0.5f;
        std::vector<autobow::TargetCandidate> side = {
            candidateAt(&mobA, off60x, 64.0f, off60z, false, true),
        };
        assert(!aimassist::selectBestTarget(side, eye, lookingSouth, cfg).found);
        cfg.fovAngle = 90.0f;
        assert(aimassist::selectBestTarget(side, eye, lookingSouth, cfg).found);
        cfg.fovAngle = 30.0f;

        // 120 degrees off-axis: rejected at 90, admitted at 180.
        std::vector<autobow::TargetCandidate> backSide = {
            candidateAt(&mobA, 4.0f * 0.866f, 64.0f, -4.0f * 0.5f, false, true),
        };
        cfg.fovAngle = 90.0f;
        assert(!aimassist::selectBestTarget(backSide, eye, lookingSouth, cfg).found);
        cfg.fovAngle = 180.0f;
        assert(aimassist::selectBestTarget(backSide, eye, lookingSouth, cfg).found);

        std::vector<autobow::TargetCandidate> behind = {
            candidateAt(&mobA, 0.0f, 64.0f, -4.0f, false, true),
        };
        cfg.fovAngle = 90.0f;
        assert(!aimassist::selectBestTarget(behind, eye, lookingSouth, cfg).found);
        cfg.fovAngle = 360.0f; // full circle
        assert(aimassist::selectBestTarget(behind, eye, lookingSouth, cfg).found);
        cfg.fovAngle = 30.0f;
    }

    // Invisible targets are skipped when ignoreInvisible is on.
    {
        auto ghost = candidateAt(&mobA, 0.0f, 64.0f, 3.0f, false, true);
        ghost.isInvisible = true;
        std::vector<autobow::TargetCandidate> cands = {ghost};
        cfg.ignoreInvisible = true;
        assert(!aimassist::selectBestTarget(cands, eye, lookingSouth, cfg).found);
        cfg.ignoreInvisible = false;
        assert(aimassist::selectBestTarget(cands, eye, lookingSouth, cfg).found);
        cfg.ignoreInvisible = true;
    }

    // Line of sight: a full wall between eye and target blocks the assist;
    // without the requirement the same target is eligible again.
    {
        FakeSightWorld world;
        world.solidWallZ = 2; // wall plane at z=2, target at z=4
        const autobow::SightTest sight{&world, &fakeIsSolid};
        std::vector<autobow::TargetCandidate> cands = {
            candidateAt(&mobA, 0.0f, 64.0f, 4.0f, false, true),
        };
        cfg.requireLineOfSight = true;
        assert(!aimassist::selectBestTarget(cands, eye, lookingSouth, cfg, sight).found);
        cfg.requireLineOfSight = false;
        assert(aimassist::selectBestTarget(cands, eye, lookingSouth, cfg, sight).found);
        cfg.requireLineOfSight = true;
    }

    // Sticky hysteresis: equidistant targets, crosshair priority picks the
    // first; with mobB as the sticky actor it wins instead.
    {
        std::vector<autobow::TargetCandidate> tied = {
            candidateAt(&mobA, -1.0f, 64.0f, 4.0f, false, true),
            candidateAt(&mobB, 1.0f, 64.0f, 4.0f, false, true),
        };
        cfg.priority = autobow::PriorityDistance;
        cfg.targetMode = autobow::TargetMobs;
        assert(aimassist::selectBestTarget(tied, eye, lookingSouth, cfg).actor == &mobA);
        assert(aimassist::selectBestTarget(tied, eye, lookingSouth, cfg, {}, &mobB).actor == &mobB);
        cfg.priority = autobow::PriorityCrosshair;
    }

    // Aim point heights: Head aims higher (more negative pitch from a
    // same-level eye) than Feet.
    {
        std::vector<autobow::TargetCandidate> cands = {
            candidateAt(&mobA, 0.0f, 64.0f, 5.0f, false, true),
        };
        cfg.aimPoint = autobow::AimHead;
        const auto head = aimassist::selectBestTarget(cands, eye, lookingSouth, cfg);
        cfg.aimPoint = autobow::AimFeet;
        const auto feet = aimassist::selectBestTarget(cands, eye, lookingSouth, cfg);
        assert(head.found && feet.found);
        assert(head.desiredAngles.x < feet.desiredAngles.x); // head pitch looks up more
        cfg.aimPoint = autobow::AimBody;
    }

    // Movement prediction: a target strafing right leads the desired yaw
    // further right than the direct yaw; teleport-speed velocity is
    // sanitized away (no lead).
    {
        auto mover = candidateAt(&mobA, 0.0f, 64.0f, 5.0f, false, true);
        mover.velocity = {0.2f, 0.0f, 0.0f}; // blocks/tick, strafing +X
        std::vector<autobow::TargetCandidate> cands = {mover};
        cfg.predictMovement = false;
        const auto direct = aimassist::selectBestTarget(cands, eye, lookingSouth, cfg);
        cfg.predictMovement = true;
        const auto led = aimassist::selectBestTarget(cands, eye, lookingSouth, cfg);
        assert(direct.found && led.found);
        // +X is to the... yaw convention: yaw = atan2(-dx, dz); moving +X
        // makes the lead point's yaw more negative than the direct yaw.
        assert(led.desiredAngles.y < direct.desiredAngles.y - 0.5f);

        mover.velocity = {50.0f, 0.0f, 0.0f}; // teleport: sanitized to zero
        cands = {mover};
        const auto sanitized = aimassist::selectBestTarget(cands, eye, lookingSouth, cfg);
        assert(sanitized.found);
        assert(near(sanitized.desiredAngles.y, direct.desiredAngles.y, 0.05f));
        cfg.predictMovement = false;
    }

    // ---- Assist step ---------------------------------------------------------
    {
        const Vec2 cur{0.0f, 0.0f};
        const Vec2 target{0.0f, 20.0f}; // 20 degrees right

        // Strength 1.0 at one tick: capped by maxTurnDegPerTick, not a snap.
        auto step = aimassist::computeAssistStep(cur, target, 1.0f, true, 0.05f);
        assert(step.shouldApply);
        assert(step.rotationDelta.y <= aimassist::maxTurnDegPerTick + 1e-3f);
        assert(near(step.rotationDelta.x, 0.0f));
        // Sign convention: dYaw = +turnDelta.y, dPitch = -turnDelta.x.
        assert(step.turnDelta.y > 0.0f);
        const Vec2 next = applyStep(cur, step);
        assert(next.y > 0.0f && next.y <= 20.0f + 1e-3f);

        // Gentle strength moves only part of the way in one tick.
        auto gentle = aimassist::computeAssistStep(cur, target, 0.1f, true, 0.05f);
        assert(gentle.shouldApply);
        assert(gentle.rotationDelta.y < step.rotationDelta.y * 0.5f);
        assert(gentle.rotationDelta.y > 1.0f); // 10% of 20 deg = 2 deg

        // Frame-rate independence: three 60fps steps of strength 0.35 cover
        // (roughly) more than one 20fps step of the same strength over the
        // same wall time is NOT expected -- the per-second rate is matched:
        // applying alpha(dt) repeatedly for 0.05s total lands at the same
        // place regardless of subdivision.
        Vec2 coarse = cur;
        for (int i = 0; i < 1; ++i) {
            coarse = applyStep(coarse, aimassist::computeAssistStep(coarse, target, 0.35f, true, 0.05f));
        }
        Vec2 fine = cur;
        for (int i = 0; i < 3; ++i) {
            fine = applyStep(fine, aimassist::computeAssistStep(fine, target, 0.35f, true, 0.05f / 3.0f));
        }
        assert(near(coarse.y, fine.y, 0.05f));
        assert(coarse.y > 3.0f && coarse.y < 10.0f); // ~35% of 20 deg, capped notwithstanding

        // Convergence: repeated gentle steps approach but the player keeps
        // agency -- after 1 second at strength 0.35 the remaining error is
        // small but the crosshair was never snapped in one tick.
        Vec2 pos = cur;
        for (int i = 0; i < 20; ++i) {
            pos = applyStep(pos, aimassist::computeAssistStep(pos, target, 0.35f, true, 0.05f));
        }
        assert(std::fabs(autobow::wrapDegrees(target.y - pos.y)) < 0.5f);
    }

    // Deadzone: sub-deadzone error produces no step.
    {
        const Vec2 cur{5.0f, 5.0f};
        const Vec2 almost{5.0f + aimassist::deadzoneDeg * 0.5f, 5.0f - aimassist::deadzoneDeg * 0.5f};
        assert(!aimassist::computeAssistStep(cur, almost, 1.0f, true, 0.05f).shouldApply);
        const Vec2 outside{5.0f, 5.0f + 2.0f};
        assert(aimassist::computeAssistStep(cur, outside, 1.0f, true, 0.05f).shouldApply);
    }

    // Yaw-only assist: pitch error is ignored entirely.
    {
        const Vec2 cur{0.0f, 0.0f};
        const Vec2 target{-30.0f, 10.0f}; // up 30, right 10
        auto yawOnly = aimassist::computeAssistStep(cur, target, 0.5f, false, 0.05f);
        assert(yawOnly.shouldApply);
        assert(near(yawOnly.rotationDelta.x, 0.0f));
        assert(yawOnly.rotationDelta.y > 0.0f);
        auto withPitch = aimassist::computeAssistStep(cur, target, 0.5f, true, 0.05f);
        assert(withPitch.rotationDelta.x < 0.0f); // pitch decreases = looks up
        assert(withPitch.turnDelta.x > 0.0f);     // -dPitch
    }

    // Yaw seam: turning right across +180/-180 takes the short way.
    {
        const Vec2 cur{0.0f, 170.0f};
        const Vec2 target{0.0f, -170.0f}; // 20 degrees right across the seam
        auto step = aimassist::computeAssistStep(cur, target, 0.5f, true, 0.05f);
        assert(step.shouldApply);
        assert(step.rotationDelta.y > 0.0f); // rightward, not -340
        assert(step.rotationDelta.y <= 20.0f);
        const Vec2 next = applyStep(cur, step);
        assert(near(autobow::wrapDegrees(next.y - 180.0f), step.rotationDelta.y - 10.0f, 0.05f) ||
               std::fabs(autobow::wrapDegrees(target.y - next.y)) < 20.0f);
    }

    // Pitch clamping: a target straight overhead never asks for > 89.9.
    {
        const Vec2 cur{80.0f, 0.0f};
        const Vec2 target{120.0f, 0.0f};
        auto step = aimassist::computeAssistStep(cur, target, 1.0f, true, 0.05f);
        // Clamped target pitch is 89.9, so the step is at most 9.9 degrees.
        assert(step.shouldApply);
        assert(step.rotationDelta.x <= 9.9f + 1e-3f);
        const Vec2 next = applyStep(cur, step);
        assert(next.x <= 89.9f);
    }

    // Non-finite inputs never produce a step.
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        assert(!aimassist::computeAssistStep({nan, 0.0f}, {0.0f, 10.0f}, 0.5f, true, 0.05f).shouldApply);
        assert(!aimassist::computeAssistStep({0.0f, 0.0f}, {0.0f, nan}, 0.5f, true, 0.05f).shouldApply);
    }

    // ---- Velocity-smoothed assist (AssistSmoother) ---------------------------
    {
        // Rate/accel curves: monotonic in Strength, rate capped so
        // Strength = 1.0 is finite (no instant jump), accel grows with
        // Strength so the smoothing engages hardest exactly there.
        assert(aimassist::turnRateForStrength(0.05f) < aimassist::turnRateForStrength(0.35f));
        assert(aimassist::turnRateForStrength(0.35f) < aimassist::turnRateForStrength(1.0f));
        assert(aimassist::turnRateForStrength(1.0f) <= 32.5f + 1e-3f);
        assert(near(aimassist::turnRateForStrength(1.0f), aimassist::turnRateForStrength(0.80f), 1e-3f));
        assert(aimassist::maxAccelForStrength(0.05f) < aimassist::maxAccelForStrength(0.35f));
        assert(aimassist::maxAccelForStrength(0.35f) < aimassist::maxAccelForStrength(1.0f));
        assert(near(aimassist::maxAccelForStrength(1.0f), aimassist::maxAccelDegPerSec2, 1e-3f));
        // Jerk: strongest setting eases into its acceleration the most
        // gradually (longest accel ramp time).
        assert(aimassist::maxJerkForStrength(1.0f) > aimassist::maxJerkForStrength(0.35f));

        // Ramp-up at Strength 1.0, 60 fps: the first frame moves far less
        // than the rate cap (the stateless step would jump straight to
        // 400deg/s * dt = 6.67deg), the second frame moves more as the
        // velocity builds, and no frame ever exceeds the rate cap or
        // overshoots the target.
        {
            aimassist::AssistSmoother smoother;
            const Vec2 target{0.0f, 60.0f};
            Vec2 pos{0.0f, 0.0f};
            const float dt = 1.0f / 60.0f;
            float firstStep = 0.0f, secondStep = 0.0f, peakStep = 0.0f;
            for (int i = 0; i < 120; ++i) {
                const auto step = smoother.step(pos, target, 1.0f, true, dt);
                if (!step.shouldApply) break;
                assert(step.rotationDelta.y >= -1e-6f); // never reverses
                assert(step.rotationDelta.y <= aimassist::maxTurnRateDegPerSec * dt + 1e-3f);
                if (i == 0) {
                    firstStep = step.rotationDelta.y;
                    // Jerk-limited: after one frame the acceleration is
                    // still well below its limit (S-curve ramp-up).
                    assert(smoother.accelDegPerSec2.y > 0.0f);
                    assert(smoother.accelDegPerSec2.y < aimassist::maxAccelForStrength(1.0f) * 0.5f);
                }
                if (i == 1) secondStep = step.rotationDelta.y;
                peakStep = std::max(peakStep, step.rotationDelta.y);
                pos = applyStep(pos, step);
                assert(pos.y <= target.y + 1e-3f); // never overshoots
            }
            assert(firstStep > 0.0f && firstStep < 1.0f); // jerk ramp: ~0.2deg
            assert(secondStep > firstStep * 2.0f); // velocity still ramping
            assert(peakStep <= aimassist::maxTurnRateDegPerSec * dt + 1e-3f);
            assert(std::fabs(target.y - pos.y) < 0.3f); // settled in the deadzone
        }

        // Braking: once close to the target at Strength 1.0 the per-frame
        // steps only shrink -- the turn settles instead of stopping dead
        // or buzzing around the aim point.
        {
            aimassist::AssistSmoother smoother;
            const Vec2 target{0.0f, 30.0f};
            Vec2 pos{0.0f, 0.0f};
            const float dt = 1.0f / 60.0f;
            float prevStep = -1.0f;
            bool braking = false;
            for (int i = 0; i < 180; ++i) {
                const float errorBefore = target.y - pos.y;
                const auto step = smoother.step(pos, target, 1.0f, true, dt);
                if (!step.shouldApply) break;
                if (errorBefore < 8.0f) {
                    if (braking) assert(step.rotationDelta.y <= prevStep + 1e-3f);
                    braking = true;
                }
                prevStep = step.rotationDelta.y;
                pos = applyStep(pos, step);
                assert(pos.y <= target.y + 1e-3f);
            }
            assert(braking);
            assert(std::fabs(target.y - pos.y) < 0.3f);
        }

        // Default strength keeps the gentle exponential feel: first tick
        // moves less than the stateless 35% step (the trapezoid averages
        // the ramp), then converges without overshoot.
        {
            aimassist::AssistSmoother smoother;
            const Vec2 target{0.0f, 20.0f};
            Vec2 pos{0.0f, 0.0f};
            const auto first = smoother.step(pos, target, 0.35f, true, 0.05f);
            assert(first.shouldApply);
            assert(first.rotationDelta.y > 2.0f && first.rotationDelta.y < 7.0f);
            assert(first.turnDelta.y > 0.0f); // sign convention preserved
            pos = applyStep(pos, first);
            for (int i = 0; i < 40; ++i) {
                pos = applyStep(pos, smoother.step(pos, target, 0.35f, true, 0.05f));
                assert(pos.y <= target.y + 1e-3f);
            }
            assert(std::fabs(target.y - pos.y) < 0.5f);
        }

        // Frame-rate independence (approximately): tick-rate and
        // 60 fps subdivisions of the same second land together.
        {
            const Vec2 target{0.0f, 20.0f};
            aimassist::AssistSmoother coarseSmoother, fineSmoother;
            Vec2 coarse{0.0f, 0.0f}, fine{0.0f, 0.0f};
            for (int i = 0; i < 20; ++i) {
                coarse = applyStep(coarse, coarseSmoother.step(coarse, target, 0.35f, true, 0.05f));
            }
            for (int i = 0; i < 60; ++i) {
                fine = applyStep(fine, fineSmoother.step(fine, target, 0.35f, true, 0.05f / 3.0f));
            }
            assert(std::fabs(target.y - coarse.y) < 0.5f);
            assert(std::fabs(target.y - fine.y) < 0.5f);
            assert(near(coarse.y, fine.y, 1.0f));
        }

        // Deadzone entry spends the velocity: no step, no leftover spin.
        {
            aimassist::AssistSmoother smoother;
            Vec2 pos{0.0f, 0.0f};
            const Vec2 target{0.0f, 20.0f};
            for (int i = 0; i < 3; ++i) {
                pos = applyStep(pos, smoother.step(pos, target, 0.5f, true, 0.05f));
            }
            assert(smoother.velocityDegPerSec.y > 1.0f);
            const auto settled = smoother.step(pos, pos, 0.5f, true, 0.05f);
            assert(!settled.shouldApply);
            assert(near(smoother.velocityDegPerSec.y, 0.0f));
            assert(near(smoother.accelDegPerSec2.y, 0.0f));
        }

        // Target reversal: leftover velocity toward the old side must
        // never move the crosshair further that way, and the new target
        // is reached without overshoot.
        {
            aimassist::AssistSmoother smoother;
            const float dt = 1.0f / 60.0f;
            Vec2 pos{0.0f, 0.0f};
            const Vec2 right{0.0f, 30.0f};
            // Six frames at 60fps: enough for the jerk-limited ramp to
            // bring the turn velocity up to speed toward the right.
            for (int i = 0; i < 6; ++i) {
                pos = applyStep(pos, smoother.step(pos, right, 1.0f, true, dt));
            }
            const float reversalY = pos.y;
            assert(reversalY > 5.0f);
            const Vec2 left{0.0f, -30.0f};
            for (int i = 0; i < 180; ++i) {
                pos = applyStep(pos, smoother.step(pos, left, 1.0f, true, dt));
                assert(pos.y <= reversalY + 1e-3f);
                assert(pos.y >= left.y - 1e-3f);
            }
            assert(std::fabs(left.y - pos.y) < 0.3f);
        }

        // Yaw-only, yaw seam, and pitch clamp behave like the stateless
        // step.
        {
            aimassist::AssistSmoother smoother;
            auto yawOnly = smoother.step({0.0f, 0.0f}, {-30.0f, 10.0f}, 0.5f, false, 0.05f);
            assert(yawOnly.shouldApply);
            assert(near(yawOnly.rotationDelta.x, 0.0f));
            assert(yawOnly.rotationDelta.y > 0.0f);

            aimassist::AssistSmoother seamSmoother;
            auto seam = seamSmoother.step({0.0f, 170.0f}, {0.0f, -170.0f}, 0.5f, true, 0.05f);
            assert(seam.shouldApply);
            assert(seam.rotationDelta.y > 0.0f); // short way right across +/-180

            aimassist::AssistSmoother pitchSmoother;
            auto pitch = pitchSmoother.step({80.0f, 0.0f}, {120.0f, 0.0f}, 1.0f, true, 0.05f);
            assert(pitch.shouldApply);
            assert(pitch.rotationDelta.x <= 9.9f + 1e-3f);
            assert(applyStep({80.0f, 0.0f}, pitch).x <= 89.9f);
        }
    }

    std::cout << "aimassist_logic_test: all assertions passed\n";
    return 0;
}
