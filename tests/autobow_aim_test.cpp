// Host unit tests for AutoBow geometry, ballistics, target selection, LOS,
// and frame-rate-independent smoothing.
// Build via ./scripts/run_tests.sh.

#include "modules/misc/autobow_aim.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>

namespace {

using bedrocktools::sdk::AABB;
using bedrocktools::sdk::Vec2;
using bedrocktools::sdk::Vec3;

bool near(float a, float b, float eps = 1e-3f) {
    return std::fabs(a - b) <= eps;
}

AABB makeBox(float cx, float minY, float cz, float halfW = 0.3f, float height = 1.8f) {
    return {
        {cx - halfW, minY, cz - halfW},
        {cx + halfW, minY + height, cz + halfW},
    };
}

// Simulates an actual Minecraft Bedrock arrow tick-by-tick and returns the
// closest 3D distance achieved to a (possibly moving) target point.
float simulateArrowMissDistance(const Vec3& launch,
                                const Vec2& anglesDeg,
                                float launchSpeed,
                                const Vec3& targetStart,
                                const Vec3& targetVel,
                                int maxTicks) {
    const Vec3 dir = autobow::anglesToDirection(anglesDeg);
    Vec3 pos = launch;
    Vec3 vel{dir.x * launchSpeed, dir.y * launchSpeed, dir.z * launchSpeed};
    Vec3 tgt = targetStart;

    float bestDist = std::numeric_limits<float>::infinity();
    for (int tick = 0; tick < maxTicks; ++tick) {
        const Vec3 nextPos{pos.x + vel.x, pos.y + vel.y, pos.z + vel.z};
        const Vec3 nextTgt{tgt.x + targetVel.x, tgt.y + targetVel.y, tgt.z + targetVel.z};

        // Relative segment from tick -> tick+1 for continuous collision check.
        const Vec3 relStart{pos.x - tgt.x, pos.y - tgt.y, pos.z - tgt.z};
        const Vec3 relSeg{
            (nextPos.x - nextTgt.x) - relStart.x,
            (nextPos.y - nextTgt.y) - relStart.y,
            (nextPos.z - nextTgt.z) - relStart.z,
        };
        const float segLenSq = relSeg.x * relSeg.x + relSeg.y * relSeg.y + relSeg.z * relSeg.z;
        float s = 0.0f;
        if (segLenSq > 1e-9f) {
            s = std::clamp(-(relStart.x * relSeg.x + relStart.y * relSeg.y + relStart.z * relSeg.z) / segLenSq,
                           0.0f, 1.0f);
        }
        const Vec3 closest{
            relStart.x + relSeg.x * s,
            relStart.y + relSeg.y * s,
            relStart.z + relSeg.z * s,
        };
        const float dist = std::sqrt(closest.x * closest.x + closest.y * closest.y + closest.z * closest.z);
        if (dist < bestDist) bestDist = dist;

        pos = nextPos;
        tgt = nextTgt;
        vel.x *= autobow::arrowDrag;
        vel.y = vel.y * autobow::arrowDrag - autobow::arrowGravity;
        vel.z *= autobow::arrowDrag;
    }
    return bestDist;
}

void testRadioAndConfigHelpers() {
    // Launcher radio format is "<selectedIndex>,<label0>,<label1>,..."
    // matching Crosshair, HitRange, JumpCircle, Wings, and HitSound.
    assert(autobow::targetModeRadioValue(autobow::TargetPlayers) == "0,Players,Mobs,Both");
    assert(autobow::targetModeRadioValue(autobow::TargetMobs) == "1,Players,Mobs,Both");
    assert(autobow::targetModeRadioValue(autobow::TargetBoth) == "2,Players,Mobs,Both");
    // Plain numeric index strings (sent by launcher onModuleConfigChanged):
    assert(autobow::targetModeIndex("0") == autobow::TargetPlayers);
    assert(autobow::targetModeIndex("1") == autobow::TargetMobs);
    assert(autobow::targetModeIndex("2") == autobow::TargetBoth);
    // Full "<index>,<labels>" strings (persisted in config.json):
    assert(autobow::targetModeIndex("0,Players,Mobs,Both") == autobow::TargetPlayers);
    assert(autobow::targetModeIndex("1,Players,Mobs,Both") == autobow::TargetMobs);
    assert(autobow::targetModeIndex("2,Players,Mobs,Both") == autobow::TargetBoth);
    // Legacy/hand-edited label strings still parse cleanly:
    assert(autobow::targetModeIndex("Players") == autobow::TargetPlayers);
    assert(autobow::targetModeIndex("mobs,Players,Mobs,Both") == autobow::TargetMobs);
    assert(autobow::targetModeIndex("BOTH") == autobow::TargetBoth);
    assert(autobow::targetModeIndex("invalid") == autobow::TargetBoth);
    assert(autobow::targetModeIndex("99", autobow::TargetPlayers) == autobow::TargetPlayers);

    assert(autobow::priorityRadioValue(autobow::PriorityCrosshair) == "0,Crosshair,Distance");
    assert(autobow::priorityRadioValue(autobow::PriorityDistance) == "1,Crosshair,Distance");
    assert(autobow::priorityIndex("0") == autobow::PriorityCrosshair);
    assert(autobow::priorityIndex("1") == autobow::PriorityDistance);
    assert(autobow::priorityIndex("1,Crosshair,Distance") == autobow::PriorityDistance);
    assert(autobow::priorityIndex("distance") == autobow::PriorityDistance);
    assert(autobow::priorityIndex("Crosshair,Crosshair,Distance") == autobow::PriorityCrosshair);

    assert(autobow::aimPointRadioValue(autobow::AimHead) == "0,Head,Body,Feet");
    assert(autobow::aimPointRadioValue(autobow::AimBody) == "1,Head,Body,Feet");
    assert(autobow::aimPointRadioValue(autobow::AimFeet) == "2,Head,Body,Feet");
    assert(autobow::aimPointIndex("0") == autobow::AimHead);
    assert(autobow::aimPointIndex("1") == autobow::AimBody);
    assert(autobow::aimPointIndex("2") == autobow::AimFeet);
    assert(autobow::aimPointIndex("2,Head,Body,Feet") == autobow::AimFeet);
    assert(autobow::aimPointIndex("head") == autobow::AimHead);
    assert(autobow::aimPointIndex("Feet,Head,Body,Feet") == autobow::AimFeet);
    assert(autobow::aimPointIndex("invalid", autobow::AimHead) == autobow::AimHead);

    assert(near(autobow::safeRange(2.0f), autobow::minRange));
    assert(near(autobow::safeRange(500.0f), autobow::maxRange));
    assert(near(autobow::safeRange(std::numeric_limits<float>::quiet_NaN()), autobow::defaultRange));
    assert(near(autobow::safeFovAngle(180.0f), 180.0f));
    assert(near(autobow::safeSmoothSpeed(0.0f), autobow::minSmoothSpeed));
}

void testWeaponClassificationAndCharge() {
    assert(autobow::classifyWeaponName("bow", false) == autobow::WeaponKind::Bow);
    assert(autobow::classifyWeaponName("minecraft:bow", false) == autobow::WeaponKind::Bow);
    assert(autobow::classifyWeaponName("BOW", false) == autobow::WeaponKind::Bow);
    assert(autobow::classifyWeaponName("crossbow", false) == autobow::WeaponKind::None);
    assert(autobow::classifyWeaponName("crossbow", true) == autobow::WeaponKind::Crossbow);
    assert(autobow::classifyWeaponName("minecraft:crossbow", true) == autobow::WeaponKind::Crossbow);
    assert(autobow::classifyWeaponName("bowl", true) == autobow::WeaponKind::None);
    assert(autobow::classifyWeaponName("diamond_sword", true) == autobow::WeaponKind::None);
    assert(autobow::classifyWeaponName("", true) == autobow::WeaponKind::None);

    assert(autobow::classifyDescriptionId("item.bow", false) == autobow::WeaponKind::Bow);
    assert(autobow::classifyDescriptionId("item.bow.name", false) == autobow::WeaponKind::Bow);
    assert(autobow::classifyDescriptionId("item.crossbow.name", false) == autobow::WeaponKind::None);
    assert(autobow::classifyDescriptionId("item.crossbow.name", true) == autobow::WeaponKind::Crossbow);
    assert(autobow::classifyDescriptionId("item.bowl.name", true) == autobow::WeaponKind::None);

    assert(near(autobow::bowChargePower(0), 0.0f));
    assert(near(autobow::bowChargePower(10), 0.41667f, 1e-4f));
    assert(near(autobow::bowChargePower(20), 1.0f));
    assert(near(autobow::bowChargePower(60), 1.0f));
}

void testAngleAndCoordinateConventions() {
    // Cardinal directions must match Bedrock Actor::rotation() and hitbox.cpp.
    auto checkDir = [](Vec3 d, float expPitch, float expYaw) {
        const Vec2 a = autobow::directionToAngles(d);
        assert(near(a.x, expPitch, 1e-2f));
        assert(near(autobow::wrapDegrees(a.y - expYaw), 0.0f, 1e-2f));
        const Vec3 back = autobow::anglesToDirection(a);
        const float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        assert(near(back.x, d.x / len, 1e-3f));
        assert(near(back.y, d.y / len, 1e-3f));
        assert(near(back.z, d.z / len, 1e-3f));
    };

    checkDir({0.0f, 0.0f, 10.0f}, 0.0f, 0.0f);       // South (+Z) -> yaw 0
    checkDir({-10.0f, 0.0f, 0.0f}, 0.0f, 90.0f);     // West (-X)  -> yaw +90
    checkDir({10.0f, 0.0f, 0.0f}, 0.0f, -90.0f);     // East (+X)  -> yaw -90
    checkDir({0.0f, 0.0f, -10.0f}, 0.0f, 180.0f);    // North (-Z) -> yaw +/-180
    checkDir({0.0f, 10.0f, 10.0f}, -45.0f, 0.0f);    // Up 45 deg  -> pitch -45
    checkDir({0.0f, -10.0f, 10.0f}, 45.0f, 0.0f);    // Down 45    -> pitch +45

    assert(near(autobow::wrapDegrees(350.0f), -10.0f));
    assert(near(autobow::wrapDegrees(-350.0f), 10.0f));
    assert(near(autobow::wrapDegrees(190.0f), -170.0f));
    assert(near(autobow::wrapDegrees(-190.0f), 170.0f));

    // Crossing the +/-180 yaw seam should turn the short way (+20 deg, not -340 deg).
    const autobow::TurnStep seamStep = autobow::computeTurnStep(
        {0.0f, 170.0f}, {0.0f, -170.0f}, false, 1.0f, 0.05f);
    assert(seamStep.shouldApply);
    assert(near(seamStep.rotationDelta.x, 0.0f, 1e-3f));
    assert(near(seamStep.rotationDelta.y, 20.0f, 1e-3f));
    assert(near(seamStep.turnDelta.x, 0.0f, 1e-3f));
    assert(near(seamStep.turnDelta.y, 20.0f, 1e-3f));

    // Pitch-up request (desired pitch -20 from 0 -> rotationDelta.x = -20) must emit
    // positive turnDelta.x = +20 so CameraOrbitComponent polar angle increases and looks UP.
    const autobow::TurnStep pitchUpStep = autobow::computeTurnStep(
        {0.0f, 0.0f}, {-20.0f, 15.0f}, false, 1.0f, 0.05f);
    assert(pitchUpStep.shouldApply);
    assert(near(pitchUpStep.rotationDelta.x, -20.0f, 1e-3f));
    assert(near(pitchUpStep.rotationDelta.y, 15.0f, 1e-3f));
    assert(near(pitchUpStep.turnDelta.x, 20.0f, 1e-3f));
    assert(near(pitchUpStep.turnDelta.y, 15.0f, 1e-3f));
}

void testExactBallisticsAgainstDiscreteArrowSim() {
    const Vec3 launch{0.0f, 65.52f, 0.0f};
    struct ShotCase {
        Vec3 offset;
        float speed;
    };
    const ShotCase cases[] = {
        {{0.0f, 0.0f, 10.0f}, autobow::bowFullLaunchSpeed},
        {{-18.0f, 0.0f, 17.0f}, autobow::bowFullLaunchSpeed},
        {{30.0f, 8.0f, -33.0f}, autobow::bowFullLaunchSpeed},
        {{-40.0f, -12.0f, -44.0f}, autobow::bowFullLaunchSpeed},
        {{0.0f, 2.0f, 80.0f}, autobow::bowFullLaunchSpeed},
        {{22.0f, 3.0f, 28.0f}, autobow::crossbowLaunchSpeed},
    };

    for (const auto& c : cases) {
        const Vec3 target{launch.x + c.offset.x, launch.y + c.offset.y, launch.z + c.offset.z};
        const auto sol = autobow::solveBallisticAngles(launch, target, c.speed);
        assert(sol.reachable);
        assert(sol.flightTicks > 0.0f);
        // Aim pitch must be elevated above the direct geometric line to compensate for gravity.
        const Vec2 direct = autobow::directionToAngles(c.offset);
        assert(sol.angles.x < direct.x);

        const float miss = simulateArrowMissDistance(
            launch, sol.angles, c.speed, target, {0.0f, 0.0f, 0.0f},
            static_cast<int>(std::ceil(sol.flightTicks)) + 4);
        assert(miss < 0.02f);
    }

    // Physically out-of-range target should gracefully return reachable=false with finite fallback angles.
    const auto farSol = autobow::solveBallisticAngles(launch, {launch.x, launch.y, launch.z + 500.0f});
    assert(!farSol.reachable);
    assert(autobow::finiteVec2(farSol.angles));
}

void testMovingTargetLeadPrediction() {
    const Vec3 eye{0.0f, 65.62f, 0.0f};
    const Vec3 targetStart{0.0f, 65.0f, 30.0f};
    // Target sprinting laterally along +X at 0.28 blocks/tick (~5.6 blocks/sec).
    const Vec3 targetVel{0.28f, 0.0f, 0.0f};

    const auto sol = autobow::solveAimAngles(
        eye, targetStart, targetVel, true, true, autobow::bowFullLaunchSpeed);
    assert(sol.reachable);
    // Target is moving toward +X, which corresponds to negative yaw (left of +Z).
    assert(sol.angles.y < -1.0f);

    const float miss = simulateArrowMissDistance(
        autobow::arrowLaunchOrigin(eye), sol.angles, autobow::bowFullLaunchSpeed,
        targetStart, targetVel, static_cast<int>(std::ceil(sol.flightTicks)) + 4);
    assert(miss < 0.05f);

    // Teleport spike velocity (> 1.5 blocks/tick) must be rejected so crosshair does not flick.
    const auto staticSol = autobow::solveAimAngles(
        eye, targetStart, {0.0f, 0.0f, 0.0f}, true, true, autobow::bowFullLaunchSpeed);
    const auto teleportSol = autobow::solveAimAngles(
        eye, targetStart, {12.0f, 0.0f, 0.0f}, true, true, autobow::bowFullLaunchSpeed);
    assert(near(staticSol.angles.x, teleportSol.angles.x, 1e-4f));
    assert(near(staticSol.angles.y, teleportSol.angles.y, 1e-4f));
}

void testLineOfSightAndCoverPeeking() {
    struct Wall {
        int zPlane;
        int maxY;
    };
    auto isSolid = [](const void* ctx, int /*x*/, int y, int z) -> bool {
        const auto* w = static_cast<const Wall*>(ctx);
        return z == w->zPlane && y <= w->maxY;
    };

    const Vec3 eye{0.5f, 65.62f, 0.5f};
    const AABB targetBox = makeBox(0.5f, 64.0f, 10.5f);

    // Full tall wall at z=5 blocks every point on the target.
    const Wall fullWall{5, 70};
    const autobow::SightTest fullSight{&fullWall, isSolid};
    const auto blocked = autobow::selectVisibleAimPoint(eye, targetBox, autobow::AimBody, fullSight);
    assert(!blocked.visible);

    // Low cover wall up to y=64 (block y=64 covers [64, 65)): Feet & Body blocked, Head clear!
    const Wall lowCover{5, 64};
    const autobow::SightTest coverSight{&lowCover, isSolid};
    const auto peeking = autobow::selectVisibleAimPoint(eye, targetBox, autobow::AimFeet, coverSight);
    assert(peeking.visible);
    assert(peeking.point.y > 65.3f); // Fell back to exposed Head (~65.53)
}

void testTargetSelectionModesAndPriorities() {
    const Vec3 eye{0.0f, 65.62f, 0.0f};
    const Vec2 lookingSouth{0.0f, 0.0f};

    int playerTag = 1;
    int mobTag = 2;
    int invisPlayerTag = 3;
    int farMobTag = 4;

    std::vector<autobow::TargetCandidate> candidates;
    // Close mob slightly off-center (~22 deg off crosshair, dist ~13).
    candidates.push_back({&mobTag, makeBox(5.0f, 64.0f, 12.0f), {}, false, true, false});
    // Further player directly under crosshair (0 deg off crosshair, dist ~25).
    candidates.push_back({&playerTag, makeBox(0.0f, 64.0f, 25.0f), {}, true, false, false});
    // Very close invisible player directly under crosshair.
    candidates.push_back({&invisPlayerTag, makeBox(0.0f, 64.0f, 8.0f), {}, true, false, true});
    // Out-of-range mob at 80 blocks.
    candidates.push_back({&farMobTag, makeBox(0.0f, 64.0f, 80.0f), {}, false, true, false});

    autobow::TargetSelectionConfig cfg{};
    cfg.maxRange = 48.0f;
    cfg.fovAngle = 90.0f;
    cfg.ignoreInvisible = true;

    // Mode = Players -> skips invisible player and mob, locks visible player.
    cfg.targetMode = autobow::TargetPlayers;
    cfg.priority = autobow::PriorityDistance;
    auto res = autobow::selectBestTarget(candidates, eye, lookingSouth, cfg);
    assert(res.found && res.actor == &playerTag);

    // Mode = Mobs -> ignores players, picks in-range mob (ignores 80m mob).
    cfg.targetMode = autobow::TargetMobs;
    cfg.priority = autobow::PriorityCrosshair;
    res = autobow::selectBestTarget(candidates, eye, lookingSouth, cfg);
    assert(res.found && res.actor == &mobTag);

    // Mode = Both + Priority = Crosshair -> picks centered player over closer off-center mob.
    cfg.targetMode = autobow::TargetBoth;
    cfg.priority = autobow::PriorityCrosshair;
    res = autobow::selectBestTarget(candidates, eye, lookingSouth, cfg);
    assert(res.found && res.actor == &playerTag);

    // Mode = Both + Priority = Distance -> picks closer mob (13m) over farther player (25m).
    cfg.priority = autobow::PriorityDistance;
    res = autobow::selectBestTarget(candidates, eye, lookingSouth, cfg);
    assert(res.found && res.actor == &mobTag);

    // ignoreInvisible = false -> invisible player at 8m wins Distance priority.
    cfg.ignoreInvisible = false;
    res = autobow::selectBestTarget(candidates, eye, lookingSouth, cfg);
    assert(res.found && res.actor == &invisPlayerTag);

    // FOV filtering: narrow 10-deg cone excludes the 22-deg off-center mob.
    cfg.ignoreInvisible = true;
    cfg.targetMode = autobow::TargetMobs;
    cfg.fovAngle = 10.0f;
    res = autobow::selectBestTarget(candidates, eye, lookingSouth, cfg);
    assert(!res.found);

    // 180-deg FOV targets behind the player too.
    std::vector<autobow::TargetCandidate> behindOnly = {
        {&mobTag, makeBox(0.0f, 64.0f, -15.0f), {}, false, true, false},
    };
    cfg.fovAngle = 90.0f;
    assert(!autobow::selectBestTarget(behindOnly, eye, lookingSouth, cfg).found);
    cfg.fovAngle = 180.0f;
    assert(autobow::selectBestTarget(behindOnly, eye, lookingSouth, cfg).found);

    // Sticky target hysteresis keeps lock on nearly tied previous target.
    int mobA = 10;
    int mobB = 11;
    std::vector<autobow::TargetCandidate> tied = {
        {&mobA, makeBox(0.0f, 64.0f, 20.5f), {}, false, true, false},
        {&mobB, makeBox(0.0f, 64.0f, 20.0f), {}, false, true, false},
    };
    cfg.priority = autobow::PriorityDistance;
    cfg.fovAngle = 90.0f;
    assert(autobow::selectBestTarget(tied, eye, lookingSouth, cfg, {}, nullptr).actor == &mobB);
    assert(autobow::selectBestTarget(tied, eye, lookingSouth, cfg, {}, &mobA).actor == &mobA);
}

void testFramerateIndependentSmoothingAndPendingTracker() {
    // 3 frames at 60 FPS (dt = 0.05/3) must advance identically to 1 tick at 20 FPS (dt = 0.05).
    const Vec2 start{0.0f, 0.0f};
    const Vec2 target{-15.0f, 40.0f};
    const float speed = 0.45f;

    const auto oneTick = autobow::computeTurnStep(start, target, true, speed, 0.05f);
    assert(oneTick.shouldApply);

    Vec2 cur = start;
    for (int f = 0; f < 3; ++f) {
        const auto step = autobow::computeTurnStep(cur, target, true, speed, 0.05f / 3.0f);
        assert(step.shouldApply);
        cur.x = autobow::clampPitch(cur.x - step.turnDelta.x);
        cur.y = autobow::wrapDegrees(cur.y + step.turnDelta.y);
    }
    assert(near(cur.x, start.x + oneTick.rotationDelta.x, 1e-3f));
    assert(near(cur.y, start.y + oneTick.rotationDelta.y, 1e-3f));

    // PendingTurnTracker prevents overshoot when Actor::rotation() lags for multiple frames.
    autobow::PendingTurnTracker tracker;
    const Vec2 staleObserved{0.0f, 0.0f};
    float totalQueuedPitch = 0.0f;
    float totalQueuedYaw = 0.0f;
    for (int f = 0; f < 4; ++f) {
        const Vec2 eff = tracker.effectiveRotation(staleObserved, 0.016f);
        const auto step = autobow::computeTurnStep(eff, {-18.0f, 30.0f}, false, 1.0f, 0.016f);
        if (step.shouldApply) {
            totalQueuedPitch += -step.turnDelta.x;
            totalQueuedYaw += step.turnDelta.y;
            tracker.recordApplied(step.rotationDelta);
        }
    }
    // Instant snap queued {-18, +30} on frame 0 and 0 on frames 1..3 -> zero overshoot!
    assert(near(totalQueuedPitch, -18.0f, 1e-3f));
    assert(near(totalQueuedYaw, 30.0f, 1e-3f));

    // Partial flush (1-frame pipeline delay): applying half the pending delta preserves
    // the remaining in-flight portion instead of double-queuing it.
    const Vec2 partialSync = tracker.effectiveRotation({-10.0f, 20.0f}, 0.016f);
    assert(near(partialSync.x, -18.0f, 1e-3f));
    assert(near(partialSync.y, 30.0f, 1e-3f));

    // Once the game flushes the rest, pending delta drains cleanly to zero.
    const Vec2 afterSync = tracker.effectiveRotation({-18.0f, 30.0f}, 0.016f);
    assert(near(afterSync.x, -18.0f, 1e-4f));
    assert(near(afterSync.y, 30.0f, 1e-4f));
    assert(near(tracker.pendingDelta.x, 0.0f, 1e-4f));
    assert(near(tracker.pendingDelta.y, 0.0f, 1e-4f));
}

// Reproduces the exact 1.26.60.X libminecraftpe.so camera pipeline:
//   0x8A42D24 (offset = -forward) -> 0x11E9B648 (cartesianToSpherical) ->
//   0x11E9D96C (applyTurnDelta updates [+0x34] azimuth & [+0x38] polar) ->
//   0x11E9AA08 (sphericalToCartesian) -> 0x135228FC (Vec3 -> ActorRotation).
void testBedrockCameraOrbitClosedLoopConvergence() {
    auto wrapRadians = [](float r) {
        r = std::fmod(r + autobow::pi, 2.0f * autobow::pi);
        if (r < 0.0f) r += 2.0f * autobow::pi;
        return r - autobow::pi;
    };

    auto vec3ToActorRot = [](const Vec3& v) -> Vec2 {
        const float horiz = std::hypot(v.x, v.z);
        const float yaw = autobow::wrapDegrees(std::atan2(v.z, v.x) * autobow::radToDeg - 90.0f);
        const float pitch = -std::atan2(v.y, horiz) * autobow::radToDeg;
        return {pitch, yaw};
    };

    struct OrbitCase {
        Vec2 start;
        Vec2 desired;
        bool smooth;
        bool oneFrameLag;
    };
    const OrbitCase cases[] = {
        {{0.0f, 0.0f}, {-25.0f, 35.0f}, true, false},    // Target above & right
        {{0.0f, 0.0f}, {+22.0f, -40.0f}, true, false},   // Target below & left
        {{-10.0f, 170.0f}, {+18.0f, -165.0f}, true, true}, // Across +/-180 yaw seam with 1-frame lag
        {{+15.0f, -175.0f}, {-32.0f, 160.0f}, false, true}, // Instant snap across seam with 1-frame lag
    };

    for (const auto& c : cases) {
        // Initialize CameraOrbitComponent (mAzimuth, mPolar) from start ActorRotation.
        const Vec3 fwd0 = autobow::anglesToDirection(c.start);
        const Vec3 off0{-fwd0.x, -fwd0.y, -fwd0.z};
        float azimuth = std::atan2(off0.z, off0.x);
        float polar = std::acos(std::clamp(off0.y, -1.0f, 1.0f));

        autobow::PendingTurnTracker tracker;
        Vec2 observedRot = c.start;
        Vec2 queuedDelta{0.0f, 0.0f};
        bool hasQueued = false;

        auto applyOrbitDelta = [&](const Vec2& td) {
            azimuth = wrapRadians(azimuth + td.y * autobow::degToRad);
            polar = std::clamp(polar + td.x * autobow::degToRad, 0.01f, autobow::pi - 0.01f);
            // 0x11E9AA08: Ry(-azimuth) * Rz(pi/2 - polar) * (1, 0, 0)
            const float a2 = 0.5f * autobow::pi - polar;
            const float x1 = std::cos(a2);
            const float y1 = std::sin(a2);
            const Vec3 off{x1 * std::cos(-azimuth), y1, -x1 * std::sin(-azimuth)};
            const Vec3 fwd{-off.x, -off.y, -off.z};
            observedRot = vec3ToActorRot(fwd);
        };

        for (int frame = 0; frame < 45; ++frame) {
            if (c.oneFrameLag && hasQueued) {
                applyOrbitDelta(queuedDelta);
                hasQueued = false;
            }
            const Vec2 eff = tracker.effectiveRotation(observedRot, 0.016f);
            const auto step = autobow::computeTurnStep(eff, c.desired, c.smooth, 0.45f, 0.016f);
            if (step.shouldApply) {
                if (c.oneFrameLag) {
                    queuedDelta = step.turnDelta;
                    hasQueued = true;
                } else {
                    applyOrbitDelta(step.turnDelta);
                }
                tracker.recordApplied(step.rotationDelta);
            }
            // Pitch must NEVER diverge toward +/-90 deg.
            assert(std::fabs(observedRot.x) < 85.0f);
        }
        if (c.oneFrameLag && hasQueued) {
            applyOrbitDelta(queuedDelta);
        }

        assert(near(observedRot.x, c.desired.x, 0.15f));
        assert(near(autobow::wrapDegrees(observedRot.y - c.desired.y), 0.0f, 0.15f));
    }
}

} // namespace

int main() {
    testRadioAndConfigHelpers();
    testWeaponClassificationAndCharge();
    testAngleAndCoordinateConventions();
    testExactBallisticsAgainstDiscreteArrowSim();
    testMovingTargetLeadPrediction();
    testLineOfSightAndCoverPeeking();
    testTargetSelectionModesAndPriorities();
    testFramerateIndependentSmoothingAndPendingTracker();
    testBedrockCameraOrbitClosedLoopConvergence();
    std::cout << "autobow_aim_test passed\n";
    return 0;
}
