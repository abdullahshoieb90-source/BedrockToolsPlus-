// Host unit tests for pure Trajectory Preview (PTP) physics, collision, item
// classification, geometry builders, and launcher config formatting.
//
// Build: g++ -std=c++20 -Wall -Wextra -I include -I src
//        tests/trajectory_physics_test.cpp -o /tmp/trajectory_physics_test
// Run:   /tmp/trajectory_physics_test

#include "modules/visual/trajectory_physics.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* message) {
    if (condition) {
        std::printf("  ok   %s\n", message);
    } else {
        std::printf("  FAIL %s\n", message);
        ++g_failures;
    }
}

bool near(float a, float b, float eps = 1e-3f) {
    return std::fabs(a - b) <= eps;
}

void testBowDrawCurve() {
    check(near(trajectory::bowDrawPower(0.0f), 0.0f), "bow draw 0 ticks -> 0.0");
    check(near(trajectory::bowDrawPower(10.0f), (0.25f + 1.0f) / 3.0f, 1e-4f),
          "bow draw 10 ticks -> exact Bedrock quadratic curve");
    check(near(trajectory::bowDrawPower(20.0f), 1.0f), "bow draw 20 ticks -> full power 1.0");
    check(near(trajectory::bowDrawPower(50.0f), 1.0f), "bow draw >20 ticks clamps at 1.0");
}

void testItemClassification() {
    using K = trajectory::ProjectileKind;
    check(trajectory::classifyItemName("bow") == K::Bow, "raw bow");
    check(trajectory::classifyItemName("minecraft:bow") == K::Bow, "namespaced bow");
    check(trajectory::classifyItemName("crossbow") == K::CrossbowArrow, "raw crossbow");
    check(trajectory::classifyItemName("trident") == K::Trident, "raw trident");
    check(trajectory::classifyItemName("ender_pearl") == K::EnderPearl, "raw ender_pearl");
    check(trajectory::classifyItemName("snowball") == K::Snowball, "raw snowball");
    check(trajectory::classifyItemName("egg") == K::Egg, "raw egg");
    check(trajectory::classifyItemName("blue_egg") == K::Egg, "raw blue_egg");
    check(trajectory::classifyItemName("brown_egg") == K::Egg, "raw brown_egg");
    check(trajectory::classifyItemName("splash_potion") == K::SplashPotion, "raw splash_potion");
    check(trajectory::classifyItemName("lingering_potion") == K::LingeringPotion, "raw lingering_potion");
    check(trajectory::classifyItemName("experience_bottle") == K::ExperienceBottle, "raw experience_bottle");
    check(trajectory::classifyItemName("wind_charge") == K::WindCharge, "raw wind_charge");
    check(trajectory::classifyItemName("fishing_rod") == K::FishingRod, "raw fishing_rod");
    check(trajectory::classifyItemName("diamond_sword") == K::None, "non-projectile rejected");

    check(trajectory::classifyDescriptionId("item.bow") == K::Bow, "desc item.bow");
    check(trajectory::classifyDescriptionId("item.wind_charge.name") == K::WindCharge,
          "desc item.wind_charge.name");
    check(trajectory::classifyDescriptionId("item.ender_pearl") == K::EnderPearl,
          "desc item.ender_pearl");
}

void testProjectileSpecs() {
    using K = trajectory::ProjectileKind;
    trajectory::ProjectileFilterConfig cfg{};

    // Bow: idle vs drawing vs onlyWhenAiming
    trajectory::HeldItemInfo bow{};
    bow.baseKind = K::Bow;
    auto spec = trajectory::buildProjectileSpec(bow, cfg);
    check(spec.valid && near(spec.initialSpeed, 3.0f) && !spec.liveBowDraw,
          "idle bow previews full-charge speed 3.0");

    bow.isDrawing = true;
    bow.drawTicks = 10;
    spec = trajectory::buildProjectileSpec(bow, cfg);
    check(spec.valid && spec.liveBowDraw &&
              near(spec.initialSpeed, trajectory::bowDrawPower(10.0f) * 3.0f),
          "actively drawn bow uses live charge power");
    check(trajectory::effectiveInitialSpeed(spec, 0.05f) > spec.initialSpeed,
          "sub-tick bow interpolation smoothly advances draw speed");

    cfg.onlyWhenAiming = true;
    bow.isDrawing = false;
    check(!trajectory::buildProjectileSpec(bow, cfg).valid,
          "onlyWhenAiming hides idle bow");

    // Crossbow: charged arrow, charged firework, multishot
    trajectory::HeldItemInfo xbow{};
    xbow.baseKind = K::CrossbowArrow;
    xbow.crossbowCharged = true;
    xbow.hasMultishot = true;
    spec = trajectory::buildProjectileSpec(xbow, cfg);
    check(spec.valid && spec.kind == K::CrossbowArrow && spec.shotCount == 3 &&
              near(spec.yawSpreadDeg[0], -10.0f) && near(spec.yawSpreadDeg[1], 0.0f) &&
              near(spec.yawSpreadDeg[2], 10.0f) && near(spec.initialSpeed, 3.15f) &&
              near(spec.spawnOffsetY, -0.1f),
          "multishot loaded crossbow produces 3 arrow arcs at -10/0/+10 deg with 3.15 speed");

    xbow.crossbowLoadedFirework = true;
    spec = trajectory::buildProjectileSpec(xbow, cfg);
    check(spec.valid && spec.kind == K::CrossbowFirework && near(spec.gravity, 0.0f) &&
              near(spec.airDrag, 1.0f) && near(spec.initialSpeed, 1.6f) && spec.shotCount == 3,
          "multishot firework crossbow uses straight-line 1.6 b/tick physics");

    // Uncharged crossbow hidden when onlyWhenAiming is on
    xbow.crossbowCharged = false;
    xbow.isDrawing = false;
    check(!trajectory::buildProjectileSpec(xbow, cfg).valid,
          "onlyWhenAiming hides uncharged idle crossbow");

    // Trident: Riptide suppressed, normal throw matches thrown_trident.json (power=4, g=0.1)
    cfg.onlyWhenAiming = false;
    trajectory::HeldItemInfo trident{};
    trident.baseKind = K::Trident;
    trident.hasRiptide = true;
    check(!trajectory::buildProjectileSpec(trident, cfg).valid,
          "riptide trident suppresses throw preview");
    trident.hasRiptide = false;
    spec = trajectory::buildProjectileSpec(trident, cfg);
    check(spec.valid && near(spec.initialSpeed, 4.0f) && near(spec.gravity, 0.10f) &&
              near(spec.airDrag, 0.99f) && near(spec.spawnOffsetY, -0.1f),
          "normal trident uses Bedrock 4.0 speed and 0.10 gravity");

    // Ender pearl: ender_pearl.json (power=1.5, g=0.025, inertia=1.0, offset=0)
    trajectory::HeldItemInfo pearl{};
    pearl.baseKind = K::EnderPearl;
    spec = trajectory::buildProjectileSpec(pearl, cfg);
    check(spec.valid && near(spec.initialSpeed, 1.5f) && near(spec.gravity, 0.025f) &&
              near(spec.airDrag, 1.0f) && near(spec.spawnOffsetY, 0.0f),
          "ender pearl uses Bedrock 0.025 gravity, 1.0 inertia, and zero eye drop");

    // Snowball vs Egg spawn offset (snowball.json defines offset=[0,-0.1,0], egg.json does not)
    trajectory::HeldItemInfo snowball{};
    snowball.baseKind = K::Snowball;
    spec = trajectory::buildProjectileSpec(snowball, cfg);
    check(spec.valid && near(spec.initialSpeed, 1.5f) && near(spec.gravity, 0.03f) &&
              near(spec.airDrag, 0.99f) && near(spec.spawnOffsetY, -0.1f),
          "snowball uses 1.5 speed, 0.03 gravity, 0.99 drag, -0.1 spawn offset");

    trajectory::HeldItemInfo egg{};
    egg.baseKind = K::Egg;
    spec = trajectory::buildProjectileSpec(egg, cfg);
    check(spec.valid && near(spec.initialSpeed, 1.5f) && near(spec.gravity, 0.03f) &&
              near(spec.airDrag, 0.99f) && near(spec.spawnOffsetY, 0.0f),
          "egg uses 1.5 speed, 0.03 gravity, 0.99 drag, zero spawn offset");

    // Splash potion & XP bottle (Bedrock xp_bottle.json matches splash_potion.json: 0.5 / 0.05 / -20)
    trajectory::HeldItemInfo splash{};
    splash.baseKind = K::SplashPotion;
    spec = trajectory::buildProjectileSpec(splash, cfg);
    check(spec.valid && near(spec.initialSpeed, 0.5f) && near(spec.gravity, 0.05f) &&
              near(spec.pitchOffsetDeg, -20.0f) && near(spec.spawnOffsetY, 0.0f),
          "splash potion applies 0.5 speed, 0.05 gravity, -20 deg pitch offset, zero eye drop");

    trajectory::HeldItemInfo xp{};
    xp.baseKind = K::ExperienceBottle;
    spec = trajectory::buildProjectileSpec(xp, cfg);
    check(spec.valid && near(spec.initialSpeed, 0.5f) && near(spec.gravity, 0.05f) &&
              near(spec.pitchOffsetDeg, -20.0f) && near(spec.spawnOffsetY, 0.0f),
          "experience bottle uses Bedrock 0.5 speed, 0.05 gravity, -20 deg pitch offset");

    // Wind charge straight line
    trajectory::HeldItemInfo wind{};
    wind.baseKind = K::WindCharge;
    spec = trajectory::buildProjectileSpec(wind, cfg);
    check(spec.valid && near(spec.gravity, 0.0f) && near(spec.airDrag, 1.0f) &&
              near(spec.spawnOffsetY, 0.0f),
          "wind charge has zero gravity, zero air drag, and zero eye drop");

    // Fishing rod respects opt-in toggle
    trajectory::HeldItemInfo rod{};
    rod.baseKind = K::FishingRod;
    check(!trajectory::buildProjectileSpec(rod, cfg).valid,
          "fishing rod off by default");
    cfg.showFishingRod = true;
    spec = trajectory::buildProjectileSpec(rod, cfg);
    check(spec.valid && near(spec.initialSpeed, 1.3f) && near(spec.airDrag, 0.92f),
          "fishing rod enabled uses 1.3 default projectile power and 0.92 drag");
}

void testDirectionAndMultishotRotation() {
    // Facing +Z (yaw 0, pitch 0)
    const auto fwd = trajectory::directionFromRotation(0.0f, 0.0f, 0.0f);
    check(near(fwd.x, 0.0f) && near(fwd.y, 0.0f) && near(fwd.z, 1.0f),
          "yaw=0 pitch=0 faces +Z");

    // Bedrock ProjectileComponent::adjustRotation (0xc3eed54):
    // adjustedPitch = pitch + cos(pitch * degToRad) * angleOffsetDeg
    check(near(trajectory::adjustedProjectilePitch(0.0f, -20.0f), -20.0f, 1e-4f),
          "pitchOffset at horizon (0 deg) applies full -20 deg");
    check(near(trajectory::adjustedProjectilePitch(60.0f, -20.0f), 50.0f, 1e-3f),
          "pitchOffset at 60 deg scales by cos(60 deg)=0.5 -> 50 deg");
    check(near(trajectory::adjustedProjectilePitch(90.0f, -20.0f), 90.0f, 1e-3f),
          "pitchOffset looking straight down (90 deg) does not deflect off feet");
    check(near(trajectory::adjustedProjectilePitch(-90.0f, -20.0f), -90.0f, 1e-3f),
          "pitchOffset looking straight up (-90 deg) does not deflect behind head");

    // Splash potion upward pitch offset (-20 deg at horizon -> +Y component)
    const auto lob = trajectory::directionFromRotation(0.0f, 0.0f, -20.0f);
    check(lob.y > 0.33f && lob.z > 0.93f, "negative pitchOffset pitches projectile upward");

    // Eye height matches Bedrock standing / sneaking / crawling poses
    const auto eyeStand = trajectory::eyePositionFromBox({{0.0f, 64.0f, 0.0f}, {0.6f, 65.8f, 0.6f}});
    const auto eyeSneak = trajectory::eyePositionFromBox({{0.0f, 64.0f, 0.0f}, {0.6f, 65.5f, 0.6f}});
    const auto eyeCrawl = trajectory::eyePositionFromBox({{0.0f, 64.0f, 0.0f}, {0.6f, 64.6f, 0.6f}});
    check(near(eyeStand.y, 65.62f, 1e-3f) && near(eyeSneak.y, 65.27f, 1e-3f) &&
              near(eyeCrawl.y, 64.40f, 1e-3f),
          "eyePositionFromBox matches standing (1.62), sneaking (1.27), and crawling (0.40)");

    // Multishot rotation +/-10 deg stays symmetric around center direction
    const auto left = trajectory::rotateDirectionYaw(fwd, -10.0f);
    const auto right = trajectory::rotateDirectionYaw(fwd, +10.0f);
    check(near(left.x, -right.x) && near(left.z, right.z) && near(left.y, 0.0f) &&
              std::fabs(left.x) > 0.17f,
          "multishot +/-10 deg spread is symmetric in XZ");

    // Right vector when facing +Z is -X in Minecraft coordinates
    const auto r0 = trajectory::rightVectorFromYaw(0.0f);
    check(near(r0.x, -1.0f) && near(r0.z, 0.0f), "right vector at yaw=0 is -X");
}

void testSixFaceBlockDda() {
    auto singleBlockAtOrigin = [](const void*, int x, int y, int z) -> bool {
        return x == 0 && y == 0 && z == 0;
    };
    const trajectory::SolidBlockQuery q{nullptr, singleBlockAtOrigin};

    // Hit Up face (+Y -> downward)
    auto h = trajectory::raycastSolidBlock({0.5f, 2.0f, 0.5f}, {0.5f, -0.5f, 0.5f}, q);
    check(h.hit && h.block.x == 0 && h.block.y == 0 && h.block.z == 0 &&
              h.face == blockoutline::Up && near(h.position.y, 1.0f),
          "DDA hits Up face at y=1");

    // Hit Down face (-Y -> upward)
    h = trajectory::raycastSolidBlock({0.5f, -1.5f, 0.5f}, {0.5f, 0.5f, 0.5f}, q);
    check(h.hit && h.face == blockoutline::Down && near(h.position.y, 0.0f),
          "DDA hits Down face at y=0");

    // Hit North face (-Z -> +Z)
    h = trajectory::raycastSolidBlock({0.5f, 0.5f, -2.0f}, {0.5f, 0.5f, 0.5f}, q);
    check(h.hit && h.face == blockoutline::North && near(h.position.z, 0.0f),
          "DDA hits North face at z=0");

    // Hit South face (+Z -> -Z)
    h = trajectory::raycastSolidBlock({0.5f, 0.5f, 2.0f}, {0.5f, 0.5f, 0.5f}, q);
    check(h.hit && h.face == blockoutline::South && near(h.position.z, 1.0f),
          "DDA hits South face at z=1");

    // Hit West face (-X -> +X)
    h = trajectory::raycastSolidBlock({-2.0f, 0.5f, 0.5f}, {0.5f, 0.5f, 0.5f}, q);
    check(h.hit && h.face == blockoutline::West && near(h.position.x, 0.0f),
          "DDA hits West face at x=0");

    // Hit East face (+X -> -X)
    h = trajectory::raycastSolidBlock({2.0f, 0.5f, 0.5f}, {0.5f, 0.5f, 0.5f}, q);
    check(h.hit && h.face == blockoutline::East && near(h.position.x, 1.0f),
          "DDA hits East face at x=1");
}

void testSimulationAndPriority() {
    // Flat floor at y < 64
    auto flatFloor = [](const void*, int, int y, int) -> bool { return y < 64; };
    const trajectory::SolidBlockQuery floorQuery{nullptr, flatFloor};

    trajectory::HeldItemInfo bow{};
    bow.baseKind = trajectory::ProjectileKind::Bow;
    const auto bowSpec = trajectory::buildProjectileSpec(bow, {});

    // Horizontal bow shot from y=65.52 along +Z should curve downward and hit floor y=64
    const auto arc = trajectory::simulateTrajectory(
        bowSpec, {0.5f, 65.52f, 0.5f}, {0.0f, 0.0f}, 0.0f, 0.0f, floorQuery, {});
    check(arc.hitKind == trajectory::HitKind::Block && arc.hitFace == blockoutline::Up &&
              arc.hitBlock.y == 63 && near(arc.hitPos.y, 64.0f, 0.02f) &&
              arc.hitPos.z > 20.0f && arc.hitPos.z < 30.0f,
          "horizontal full-power bow arrow arcs into y=64 floor ~24 blocks away");

    // Wind charge at pitch=0 flies straight horizontally without dropping
    trajectory::HeldItemInfo wind{};
    wind.baseKind = trajectory::ProjectileKind::WindCharge;
    const auto windSpec = trajectory::buildProjectileSpec(wind, {});
    const auto windArc = trajectory::simulateTrajectory(
        windSpec, {0.5f, 65.5f, 0.5f}, {0.0f, 0.0f}, 0.0f, 0.0f, floorQuery, {});
    check(windArc.hitKind == trajectory::HitKind::None &&
              near(windArc.points.back().y, 65.5f) && windArc.points.back().z > 100.0f,
          "wind charge flies straight with zero drop");

    // Bedrock Ender Pearl thrown straight up reaches ~45.75 blocks above spawn (g=0.025, drag=1.0)
    trajectory::HeldItemInfo pearl{};
    pearl.baseKind = trajectory::ProjectileKind::EnderPearl;
    const auto pearlSpec = trajectory::buildProjectileSpec(pearl, {});
    const auto pearlUp = trajectory::simulateTrajectory(
        pearlSpec, {0.5f, 65.62f, 0.5f}, {-90.0f, 0.0f}, 0.0f, 0.0f, floorQuery, {});
    float pearlPeak = 65.62f;
    for (const auto& pt : pearlUp.points) {
        if (pt.y > pearlPeak) pearlPeak = pt.y;
    }
    const float pearlRise = pearlPeak - 65.62f;
    check(pearlRise > 44.5f && pearlRise < 46.5f,
          "Bedrock ender pearl thrown straight up reaches ~45.7 blocks");

    // Bedrock Splash Potion thrown straight down (pitch=+90) lands at player's feet
    trajectory::HeldItemInfo splash{};
    splash.baseKind = trajectory::ProjectileKind::SplashPotion;
    const auto splashSpec = trajectory::buildProjectileSpec(splash, {});
    const auto splashDown = trajectory::simulateTrajectory(
        splashSpec, {0.5f, 65.62f, 0.5f}, {90.0f, 0.0f}, 0.0f, 0.0f, floorQuery, {});
    check(splashDown.hitKind == trajectory::HitKind::Block &&
              near(splashDown.hitPos.x, 0.5f, 0.02f) &&
              near(splashDown.hitPos.z, 0.5f, 0.02f) &&
              near(splashDown.hitPos.y, 64.0f, 0.02f),
          "splash potion aimed straight down lands directly at feet (cos(90)=0)");

    // Entity standing in front of a wall wins over the wall behind it
    auto wallAtZ10 = [](const void*, int, int, int z) -> bool { return z >= 10; };
    const trajectory::SolidBlockQuery wallQuery{nullptr, wallAtZ10};
    int fakeMobToken = 42;
    std::vector<trajectory::TargetEntity> entities{{
        &fakeMobToken,
        {{0.2f, 64.0f, 6.0f}, {0.8f, 66.0f, 6.6f}},
        false,
    }};
    const auto hitEntity = trajectory::simulateTrajectory(
        bowSpec, {0.5f, 65.5f, 0.5f}, {0.0f, 0.0f}, 0.0f, 0.0f, wallQuery, entities);
    check(hitEntity.hitKind == trajectory::HitKind::Entity && hitEntity.hitActor == &fakeMobToken &&
              hitEntity.hitPos.z < 6.5f,
          "entity in front of wall takes priority over wall behind it");

    // Wall in front of entity wins over entity behind wall
    auto wallAtZ4 = [](const void*, int, int, int z) -> bool { return z >= 4; };
    const trajectory::SolidBlockQuery frontWallQuery{nullptr, wallAtZ4};
    const auto hitWall = trajectory::simulateTrajectory(
        bowSpec, {0.5f, 65.5f, 0.5f}, {0.0f, 0.0f}, 0.0f, 0.0f, frontWallQuery, entities);
    check(hitWall.hitKind == trajectory::HitKind::Block && hitWall.hitBlock.z == 4,
          "wall in front of entity blocks trajectory before reaching entity");
}

void testGeometryAndConfigHelpers() {
    const std::vector<trajectory::Vec3> line{
        {0.0f, 65.0f, 0.0f},
        {0.0f, 65.0f, 5.0f},
        {0.0f, 65.0f, 10.0f},
    };

    const auto blended = trajectory::applyHandStartBlend(line, {0.0f, 0.0f}, false);
    check(blended.size() == line.size() &&
              blended.front().x < -0.1f && // right-hand offset along -X at yaw=0
              near(blended.back().x, line.back().x) &&
              near(blended.back().y, line.back().y) &&
              near(blended.back().z, line.back().z),
          "hand start blend offsets origin toward right hand while pinning exact impact point");

    const auto dashes = trajectory::buildDashedSegments(line, 0.5f, 0.5f);
    check(dashes.size() >= 9 && dashes.size() <= 11,
          "dashed builder splits 10-block path into ~10 dashes");

    const auto dots = trajectory::buildDottedPoints(line, 0.5f);
    check(dots.size() >= 19 && dots.size() <= 22 &&
              near(dots.back().z, 10.0f, 0.2f),
          "dotted builder produces evenly spaced dots reaching end point");

    const auto ring = trajectory::buildBlockImpactMarker({3.5f, 64.0f, 7.5f}, blockoutline::Up);
    check(ring.size() == 18 && near(ring.front().first.y, 64.015f, 1e-4f),
          "block impact marker creates 16-seg ring + 2 cross lines lifted 0.015 off Up face");

    // Radio index formatting and parsing
    check(trajectory::formatLineStyleRadio(trajectory::StyleSolid) == "0,Solid,Dashed,Dotted",
          "formatLineStyleRadio solid");
    check(trajectory::formatLineStyleRadio(trajectory::StyleDashed) == "1,Solid,Dashed,Dotted",
          "formatLineStyleRadio dashed");
    check(trajectory::parseLineStyleRadio("2") == trajectory::StyleDotted,
          "parseLineStyleRadio numeric launcher index");
    check(trajectory::parseLineStyleRadio("1,Solid,Dashed,Dotted") == trajectory::StyleDashed,
          "parseLineStyleRadio full serialized string");
    check(trajectory::parseLineStyleRadio("Dotted") == trajectory::StyleDotted,
          "parseLineStyleRadio legacy label string");

    std::uint32_t parsedColor = 0;
    check(trajectory::parseColorHex("#33DDFF", parsedColor) && parsedColor == 0xFF33DDFFu &&
              trajectory::formatColorHex(parsedColor) == "#33DDFF",
          "hex color parse/format roundtrip");
}

void testLocalWorldGate() {
    trajectory::LocalWorldGate gate;
    int levelA = 1;
    int levelB = 2;
    int levelC = 3;
    int sp1 = 10;
    int sp2 = 20;

    // 1. Fail-closed before any world loads.
    check(!gate.isAllowed(), "LocalWorldGate starts fail-closed");

    // 2. Remote multiplayer server (only LocalPlayer ticks, zero ServerPlayer ticks).
    bool anyAllowedOnServer = false;
    for (int i = 0; i < 100; ++i) {
        if (gate.onLocalPlayerTick(&levelA) || gate.isAllowed()) {
            anyAllowedOnServer = true;
        }
    }
    check(!anyAllowedOnServer, "remote server with zero ServerPlayer ticks is always blocked");

    // 3. Joining a local world where ServerPlayer ticks before first LocalPlayer tick.
    gate.onLevelDestroyed();
    gate.onServerPlayerTick(&sp1);
    check(!gate.isAllowed(), "gate waits for client level tick before confirming");
    check(gate.onLocalPlayerTick(&levelA) && gate.isAllowed(),
          "singleplayer confirms immediately when ServerPlayer ticked during world load");

    // 4. Local world where LocalPlayer ticks first, then ServerPlayer ticks.
    gate.reset();
    check(!gate.onLocalPlayerTick(&levelA), "unconfirmed before first ServerPlayer tick");
    gate.onServerPlayerTick(&sp1);
    check(gate.isAllowed() && gate.onLocalPlayerTick(&levelA),
          "confirms immediately once ServerPlayer ticks in local world");

    // 5. Tolerates brief integrated server lag spikes (< kMaxLocalTicksWithoutServer)
    //    and closes fail-closed if ServerPlayer stops ticking for too long.
    for (int i = 0; i < trajectory::LocalWorldGate::kMaxLocalTicksWithoutServer - 5; ++i) {
        gate.onLocalPlayerTick(&levelA);
    }
    check(gate.isAllowed(), "brief singleplayer lag spike keeps gate open");
    for (int i = 0; i < 10; ++i) {
        gate.onLocalPlayerTick(&levelA);
    }
    check(!gate.isAllowed(), "prolonged loss of ServerPlayer ticks closes gate fail-closed");

    // 6. Multi-ServerPlayer (e.g. friend leaves local world) keeps gate open while host stays.
    gate.onServerPlayerTick(&sp1);
    gate.onServerPlayerTick(&sp2);
    check(gate.onLocalPlayerTick(&levelA) && gate.isAllowed(),
          "local host with 2 ServerPlayers stays allowed");
    check(!gate.onServerPlayerDestroyed(&sp2) && gate.isAllowed(),
          "removing one of two ServerPlayers keeps local host allowed");
    check(gate.onServerPlayerDestroyed(&sp1) && !gate.isAllowed(),
          "destroying last ServerPlayer immediately closes gate");

    // 7. Singleplayer -> Leave -> Remote server -> Leave -> Singleplayer #2.
    gate.onLevelDestroyed();
    gate.onServerPlayerTick(&sp1);
    check(gate.onLocalPlayerTick(&levelA) && gate.isAllowed(), "singleplayer #1 allowed");
    gate.onServerPlayerDestroyed(&sp1);
    gate.onLevelDestroyed();
    check(!gate.isAllowed(), "leaving singleplayer closes gate");
    check(!gate.onLocalPlayerTick(&levelB) && !gate.isAllowed(),
          "joining remote server after singleplayer stays blocked");
    gate.onLevelDestroyed();
    gate.onServerPlayerTick(&sp2);
    check(gate.onLocalPlayerTick(&levelC) && gate.isAllowed(),
          "returning to singleplayer #2 re-enables gate");

    // 8. Failsafe: direct ClientLevel* pointer change without dtor callbacks
    //    (singleplayer -> remote server) must still immediately close gate.
    check(!gate.onLocalPlayerTick(&levelB) && !gate.isAllowed(),
          "switching ClientLevel* without dtors immediately blocks remote server");
    check(!gate.onLocalPlayerTick(&levelB) && !gate.isAllowed(),
          "remote server remains blocked on subsequent ticks after direct level switch");
}

} // namespace

int main() {
    std::printf("trajectory_physics_test:\n");
    testBowDrawCurve();
    testItemClassification();
    testProjectileSpecs();
    testDirectionAndMultishotRotation();
    testSixFaceBlockDda();
    testSimulationAndPriority();
    testGeometryAndConfigHelpers();
    testLocalWorldGate();

    if (g_failures > 0) {
        std::printf("FAILED (%d failures)\n", g_failures);
        return 1;
    }
    std::printf("ALL PASSED\n");
    return 0;
}
