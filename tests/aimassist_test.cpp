// Host end-to-end unit tests for AimAssistModule (production aimassist.cpp).
// Exercises the gentle (non-snapping) pull toward a target inside the cone,
// range/FOV rejection, line-of-sight blocking, yaw-only assist, the three
// activation modes (Always / While Attacking / While Holding Attack),
// immediate stop on screen-open, smooth ClientInstanceUpdate steering, and
// JSON config round-trip.
// Build via ./scripts/run_tests.sh.

#include "modules/player/aimassist.cpp"

#include <bedrocktools/events/ClientInstanceUpdateEvent.hpp>
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/events/LocalPlayerTickEvent.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>

#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

struct FakeStateVector {
    Vec3 position{0.0f, 64.0f, 0.0f};
    Vec3 previousPosition{0.0f, 64.0f, 0.0f};
};
static_assert(offsetof(FakeStateVector, position) == off::StateVectorComponent::mPosition);
static_assert(offsetof(FakeStateVector, previousPosition) == off::StateVectorComponent::mPreviousPosition);

struct FakeAABBComponent {
    AABB box{};
};
static_assert(offsetof(FakeAABBComponent, box) == off::AABBShapeComponent::mAABB);

struct FakeDimension {
    std::uint8_t pad[off::Dimension::mBlockSource]{};
    void* blockSource = nullptr;
};
static_assert(offsetof(FakeDimension, blockSource) == off::Dimension::mBlockSource);

struct FakeActor {
    void** vtable = nullptr;
    std::uint8_t pad0[off::Actor::mDimension - sizeof(void*)]{};
    void* dimension = nullptr;
    std::uint8_t pad1[off::Actor::mCategories - off::Actor::mDimension - sizeof(void*)]{};
    std::uint32_t categories = 0;
    std::uint32_t padCat = 0;
    void* stateVector = nullptr;
    void* aabbComp = nullptr;
    void* rotationComp = nullptr;
    std::uint8_t pad2[off::Actor::mRemoved - off::Actor::mActorRotationComponent - sizeof(void*)]{};
    std::uint8_t removed = 0;

    // Extra test-only fields beyond Actor::mRemoved.
    bool invisible = false;
    bool isPlayerFlag = false;
};
static_assert(offsetof(FakeActor, dimension) == off::Actor::mDimension);
static_assert(offsetof(FakeActor, categories) == off::Actor::mCategories);
static_assert(offsetof(FakeActor, stateVector) == off::Actor::mStateVectorComponent);
static_assert(offsetof(FakeActor, aabbComp) ==
              off::Actor::mStateVectorComponent + off::BuiltInActorComponents::mAABBShapeComponent);
static_assert(offsetof(FakeActor, rotationComp) == off::Actor::mActorRotationComponent);
static_assert(offsetof(FakeActor, removed) == off::Actor::mRemoved);

struct FakeClientInstance {
    void** vtable = nullptr;
    void* localPlayer = nullptr;
};

void* fakeGetLocalPlayer(void* client) {
    return static_cast<FakeClientInstance*>(client)->localPlayer;
}

std::array<void*, 160> g_actorVtable{};
std::array<void*, 40> g_clientVtable{};

void initVtables() {
    g_actorVtable.fill(nullptr);
    g_clientVtable.fill(nullptr);
    g_clientVtable[off::VTable::ClientInstanceGetLocalPlayer] = reinterpret_cast<void*>(&fakeGetLocalPlayer);
}

struct TestWorld {
    std::vector<DistanceSortedActor> nearby;
    std::vector<Vec2> appliedDeltas;
    bool applyRotatesPlayer = true;
    int solidWallZ = 999999;
} g_world;

void fakeApplyTurnDelta(void* localPlayer, const Vec2* delta) {
    assert(localPlayer != nullptr && delta != nullptr);
    g_world.appliedDeltas.push_back(*delta);
    if (g_world.applyRotatesPlayer) {
        auto* actor = static_cast<FakeActor*>(localPlayer);
        auto* rot = static_cast<Vec2*>(actor->rotationComp);
        // Matches 1.26.60.X CameraOrbitComponent: positive turnDelta.x
        // increases polar angle -> looks UP (actor pitch decreases);
        // positive turnDelta.y increases azimuth -> turns RIGHT (yaw grows).
        rot->x = autobow::clampPitch(rot->x - delta->x);
        rot->y = autobow::wrapDegrees(rot->y + delta->y);
    }
}

ActorVec fakeFetchNearby(void*, Vec3*, int) {
    if (g_world.nearby.empty()) return {nullptr, nullptr, nullptr};
    return {
        g_world.nearby.data(),
        g_world.nearby.data() + g_world.nearby.size(),
        g_world.nearby.data() + g_world.nearby.size(),
    };
}

bool fakeActorIsPlayer(void* actor) {
    return static_cast<FakeActor*>(actor)->isPlayerFlag;
}

bool fakeActorIsInvisible(void* actor) {
    return static_cast<FakeActor*>(actor)->invisible;
}

bool fakeIsSolidBlockingBlock(void*, const BlockPosI& pos) {
    return pos.z == g_world.solidWallZ;
}

bool near(float a, float b, float eps = 0.05f) {
    return std::fabs(a - b) <= eps;
}

AABB boxAt(float x, float y, float z) {
    return {{x - 0.3f, y, z - 0.3f}, {x + 0.3f, y + 1.8f, z + 0.3f}};
}

struct ActorBundle {
    FakeActor actor{};
    FakeStateVector sv{};
    FakeAABBComponent aabb{};
    Vec2 rot{0.0f, 0.0f};
    FakeDimension dim{};
    int dummyBlockSource = 1;

    void setup(float x, float y, float z, bool isPlayer, bool isMob) {
        actor.vtable = g_actorVtable.data();
        actor.dimension = &dim;
        dim.blockSource = &dummyBlockSource;
        actor.stateVector = &sv;
        actor.aabbComp = &aabb;
        actor.rotationComp = &rot;
        actor.removed = 0;
        actor.isPlayerFlag = isPlayer;
        actor.categories = (isPlayer ? off::ActorCategories::IsPlayer : 0u) |
                           (isMob ? off::ActorCategories::IsMob : 0u);
        sv.position = {x, y, z};
        sv.previousPosition = {x, y, z};
        aabb.box = boxAt(x, y, z);
    }
};

void resetWorld() {
    g_world = TestWorld{};
    std::lock_guard lock(g_stateMutex);
    g_state = RuntimeAimState{};
}

// Runs one tick with a realistic 50 ms step between applies, so the
// frame-rate-independent strength factor sees a full tick of dt.
void tickWithFullDt(AimAssistModule& mod, void* player) {
    {
        std::lock_guard lock(g_stateMutex);
        if (g_state.lastApply != Clock::time_point{}) {
            g_state.lastApply -= std::chrono::milliseconds(50);
        }
    }
    mod.onPlayerTick(player);
}

} // namespace

namespace bedrocktools::memory {
std::uintptr_t resolve(SignatureId id) {
    switch (id) {
        case SignatureId::LocalPlayerApplyTurnDelta:
            return reinterpret_cast<std::uintptr_t>(&fakeApplyTurnDelta);
        case SignatureId::ActorFetchNearbyActorsSorted:
            return reinterpret_cast<std::uintptr_t>(&fakeFetchNearby);
        case SignatureId::ActorIsPlayer:
            return reinterpret_cast<std::uintptr_t>(&fakeActorIsPlayer);
        case SignatureId::ActorIsInvisible:
            return reinterpret_cast<std::uintptr_t>(&fakeActorIsInvisible);
        case SignatureId::BlockSourceIsSolidBlockingBlock:
            return reinterpret_cast<std::uintptr_t>(&fakeIsSolidBlockingBlock);
        default:
            return 0;
    }
}
} // namespace bedrocktools::memory

namespace {

void testAlwaysPullsGentlyAndConverges() {
    resetWorld();
    AimAssistModule mod;
    mod.onInit();
    mod.setMasterEnabled(true);
    // Defaults: Always, range 6, FOV 30, strength 0.35.
    assert(mod.snapshotConfig().activation == aimassist::ActivationAlways);
    assert(near(mod.snapshotConfig().strength, aimassist::defaultStrength));

    ActorBundle self;
    self.setup(0.0f, 64.0f, 0.0f, true, false);

    // Mob 26.6 degrees right of straight ahead (+Z), ~4.5 blocks away.
    ActorBundle mob;
    mob.setup(-2.0f, 64.0f, 4.0f, false, true);
    g_world.nearby = {{&mob.actor, 4.5f, 0.0f}};

    const Vec3 eye = autobow::eyePosition(self.aabb.box);
    const Vec3 aim = autobow::aimPointOnBox(mob.aabb.box, autobow::AimBody);
    const Vec2 expected = autobow::directionToAngles({aim.x - eye.x, aim.y - eye.y, aim.z - eye.z});
    assert(expected.y > 20.0f && expected.y < 35.0f);

    // One tick: a gentle pull, NOT a snap onto the target.
    tickWithFullDt(mod, &self.actor);
    assert(g_world.appliedDeltas.size() == 1);
    assert(self.rot.y > 2.0f);
    assert(self.rot.y < expected.y - 5.0f);

    // Repeated ticks converge onto the aim point.
    for (int i = 0; i < 30; ++i) tickWithFullDt(mod, &self.actor);
    assert(near(self.rot.y, expected.y, 0.5f));
    assert(near(self.rot.x, expected.x, 0.5f));
}

void testOutOfConeAndOutOfRangeNeverPull() {
    resetWorld();
    AimAssistModule mod;
    mod.onInit();
    mod.setMasterEnabled(true);

    ActorBundle self;
    self.setup(0.0f, 64.0f, 0.0f, true, false);

    // Behind the player: outside even the widest cone.
    ActorBundle behind;
    behind.setup(0.0f, 64.0f, -4.0f, false, true);
    g_world.nearby = {{&behind.actor, 4.0f, 0.0f}};
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.empty());

    // Dead ahead but 10 blocks away: beyond the default 6-block range.
    ActorBundle far;
    far.setup(0.0f, 64.0f, 10.0f, false, true);
    g_world.nearby = {{&far.actor, 10.0f, 0.0f}};
    mod.clearRuntimeState();
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.empty());

    // Raising the range admits the same target.
    mod.maxRange = 32.0f;
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.size() == 1);
}

void testWhileAttackingActivation() {
    resetWorld();
    AimAssistModule mod;
    mod.onInit();
    mod.setMasterEnabled(true);
    mod.activation = aimassist::ActivationWhileAttacking;

    ActorBundle self;
    self.setup(0.0f, 64.0f, 0.0f, true, false);
    ActorBundle mob;
    mob.setup(-2.0f, 64.0f, 4.0f, false, true);
    g_world.nearby = {{&mob.actor, 4.5f, 0.0f}};

    // No attack yet: no assist.
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.empty());

    // A swing (AttackEvent / UseItemAsAttack) opens the window.
    mod.onAttack();
    tickWithFullDt(mod, &self.actor);
    assert(g_world.appliedDeltas.size() == 1);
    assert(self.rot.y > 0.0f);

    // The window expires: age the recorded attack past the window and the
    // assist stands down again without forgetting... the attack is stale,
    // so the next tick must not pull.
    {
        std::lock_guard lock(g_stateMutex);
        assert(g_state.hasAttack);
        g_state.lastAttack -= std::chrono::seconds(5);
    }
    const std::size_t before = g_world.appliedDeltas.size();
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.size() == before);
}

void testWhileHoldingAttackActivation() {
    resetWorld();
    AimAssistModule mod;
    mod.onInit();
    mod.setMasterEnabled(true);
    mod.activation = aimassist::ActivationWhileHoldingAttack;

    ActorBundle self;
    self.setup(0.0f, 64.0f, 0.0f, true, false);
    ActorBundle mob;
    mob.setup(-2.0f, 64.0f, 4.0f, false, true);
    g_world.nearby = {{&mob.actor, 4.5f, 0.0f}};

    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.empty());

    // Right button does not count as holding attack, and is never consumed.
    assert(!mod.onMouseEvent(2, true));
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.empty());

    // Primary button held: assist engages; the click is not consumed.
    assert(!mod.onMouseEvent(0, true));
    tickWithFullDt(mod, &self.actor);
    assert(g_world.appliedDeltas.size() == 1);

    // Releasing the button stops the assist on the next tick.
    assert(!mod.onMouseEvent(0, false));
    const std::size_t before = g_world.appliedDeltas.size();
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.size() == before);
}

void testYawOnlyAssistIgnoresPitch() {
    resetWorld();
    AimAssistModule mod;
    mod.onInit();
    mod.setMasterEnabled(true);
    mod.assistPitch = false;

    ActorBundle self;
    self.setup(0.0f, 64.0f, 0.0f, true, false);
    // Target high above and to the right: pitch would need to look up.
    ActorBundle high;
    high.setup(-2.0f, 72.0f, 4.0f, false, true);
    g_world.nearby = {{&high.actor, 9.0f, 0.0f}};
    mod.maxRange = 32.0f;
    mod.fovAngle = 90.0f; // the high target sits ~63 degrees off-axis

    for (int i = 0; i < 10; ++i) tickWithFullDt(mod, &self.actor);
    assert(!g_world.appliedDeltas.empty());
    assert(near(self.rot.x, 0.0f, 0.01f)); // pitch untouched
    assert(self.rot.y > 5.0f);             // yaw still assisted
}

void testLineOfSightBlocksAssist() {
    resetWorld();
    g_world.solidWallZ = 2;
    AimAssistModule mod;
    mod.onInit();
    mod.setMasterEnabled(true);
    mod.requireLineOfSight = true;

    ActorBundle self;
    self.setup(0.0f, 64.0f, 0.0f, true, false);
    ActorBundle mob;
    mob.setup(0.0f, 64.0f, 4.0f, false, true);
    g_world.nearby = {{&mob.actor, 4.0f, 0.0f}};

    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.empty());

    mod.requireLineOfSight = false;
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.size() == 1);
}

void testClientUpdateSteeringAndScreenOpenStop() {
    resetWorld();
    AimAssistModule mod;
    mod.onInit();
    mod.setMasterEnabled(true);

    ActorBundle self;
    self.setup(0.0f, 64.0f, 0.0f, true, false);
    ActorBundle mob;
    mob.setup(-2.0f, 64.0f, 4.0f, false, true);
    g_world.nearby = {{&mob.actor, 4.5f, 0.0f}};

    FakeClientInstance client{};
    client.vtable = g_clientVtable.data();
    client.localPlayer = &self.actor;

    // First tick applies immediately (no client-update cadence yet).
    tickWithFullDt(mod, &self.actor);
    assert(g_world.appliedDeltas.size() == 1);
    const float yawAfterTick = self.rot.y;
    assert(yawAfterTick > 0.0f);

    // Client updates keep steering smoothly between ticks.
    mod.onClientUpdate(&client);
    assert(g_world.appliedDeltas.size() == 2);
    assert(self.rot.y > yawAfterTick);

    // A later tick defers to the active client-update cadence.
    const std::size_t before = g_world.appliedDeltas.size();
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.size() == before);

    // Opening a screen clears the lock at once: no further steering.
    mod.onScreenStateChanged(true);
    mod.onClientUpdate(&client);
    assert(g_world.appliedDeltas.size() == before);
}

void testHighStrengthRampsSmoothly() {
    resetWorld();
    AimAssistModule mod;
    mod.onInit();
    mod.setMasterEnabled(true);
    mod.strength = 1.0f;

    ActorBundle self;
    self.setup(0.0f, 64.0f, 0.0f, true, false);
    ActorBundle mob;
    mob.setup(-2.0f, 64.0f, 4.0f, false, true);
    g_world.nearby = {{&mob.actor, 4.5f, 0.0f}};

    const Vec3 eye = autobow::eyePosition(self.aabb.box);
    const Vec3 aim = autobow::aimPointOnBox(mob.aabb.box, autobow::AimBody);
    const Vec2 expected = autobow::directionToAngles({aim.x - eye.x, aim.y - eye.y, aim.z - eye.z});
    assert(expected.y > 20.0f && expected.y < 35.0f);

    // First tick at Strength 1.0: the velocity ramp (trapezoid average)
    // keeps this well under the stateless step's rate-cap jump (~19deg
    // of yaw here), while still visibly pulling.
    tickWithFullDt(mod, &self.actor);
    assert(g_world.appliedDeltas.size() == 1);
    assert(self.rot.y > 1.0f);
    assert(self.rot.y < expected.y * 0.6f);

    // Repeated ticks: yaw only ever moves toward the aim point -- no
    // overshoot past it and no backwards oscillation while settling.
    float prevYaw = self.rot.y;
    for (int i = 0; i < 30; ++i) {
        tickWithFullDt(mod, &self.actor);
        assert(self.rot.y >= prevYaw - 1e-4f);
        assert(self.rot.y <= expected.y + 0.05f);
        prevYaw = self.rot.y;
    }
    assert(near(self.rot.y, expected.y, 0.5f));
    assert(near(self.rot.x, expected.x, 0.5f));
}

void testFullCircleFovAssistsBehindTarget() {
    resetWorld();
    AimAssistModule mod;
    mod.onInit();
    mod.setMasterEnabled(true);

    ActorBundle self;
    self.setup(0.0f, 64.0f, 0.0f, true, false);
    // Behind-left of the player (~153deg off-axis): outside a 90deg cone.
    ActorBundle behind;
    behind.setup(-2.0f, 64.0f, -4.0f, false, true);
    g_world.nearby = {{&behind.actor, 4.5f, 0.0f}};

    mod.fovAngle = 90.0f;
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.empty());

    // At the 360-degree full-circle setting the same target is admitted
    // and the assist starts turning the player around toward it.
    mod.clearRuntimeState();
    mod.fovAngle = 360.0f;
    tickWithFullDt(mod, &self.actor);
    assert(g_world.appliedDeltas.size() == 1);
    assert(self.rot.y > 1.0f);
}

void testConfigRoundTrip() {
    AimAssistModule mod;
    nlohmann::json saved;
    mod.saveConfig(saved);

    assert(saved["targetMode"].get<std::string>() == "2,Players,Mobs,Both");
    assert(saved["priority"].get<std::string>() == "0,Crosshair,Distance");
    assert(saved["aimPoint"].get<std::string>() == "1,Head,Body,Feet");
    assert(saved["activation"].get<std::string>() == "0,Always,While Attacking,While Holding Attack");
    assert(near(saved["maxRange"].get<float>(), aimassist::defaultRange));
    assert(near(saved["fovAngle"].get<float>(), aimassist::defaultFovAngle));
    assert(near(saved["strength"].get<float>(), aimassist::defaultStrength));
    assert(saved["assistPitch"].get<bool>() == true);
    assert(saved["predictMovement"].get<bool>() == false);
    assert(saved["requireLineOfSight"].get<bool>() == true);
    assert(saved["ignoreInvisible"].get<bool>() == true);
    assert(saved["showScreenButton"].get<bool>() == true);

    // Launcher sends plain numeric index strings on menu selection.
    nlohmann::json launcherUpdate;
    launcherUpdate["activation"] = std::string("1");
    launcherUpdate["targetMode"] = std::string("0");
    mod.loadConfig(launcherUpdate);
    {
        const auto cfg = mod.snapshotConfig();
        assert(cfg.activation == aimassist::ActivationWhileAttacking);
        assert(cfg.targetMode == autobow::TargetPlayers);
    }

    // Out-of-bounds values clamp to Aim Assist's own bounds (not AutoBow's).
    nlohmann::json custom;
    custom["maxRange"] = 500.0f;
    custom["fovAngle"] = 720.0f; // clamps to the 360-degree full-circle max
    custom["strength"] = 0.0f;
    custom["assistPitch"] = false;
    custom["predictMovement"] = true;
    custom["activation"] = std::string("While Holding Attack");
    mod.loadConfig(custom);
    {
        const auto cfg = mod.snapshotConfig();
        assert(near(cfg.maxRange, aimassist::maxRange));
        assert(near(cfg.fovAngle, aimassist::maxFovAngle));
        assert(near(cfg.strength, aimassist::minStrength));
        assert(cfg.assistPitch == false);
        assert(cfg.predictMovement == true);
        assert(cfg.activation == aimassist::ActivationWhileHoldingAttack);
    }

    nlohmann::json resaved;
    mod.saveConfig(resaved);
    assert(resaved["activation"].get<std::string>() ==
           "2,Always,While Attacking,While Holding Attack");
}

void testScreenToggleButton() {
    auto& registry = pl::modmenu::fakeButtons();
    registry.reset();

    AimAssistModule mod;
    mod.moduleId = "aimassist.AimAssist";

    mod.onMenuRegistered();
    const auto* button = registry.find("aimassist_toggle");
    assert(button != nullptr);
    assert(mod.screenButtonRegistered());
    assert(button->moduleId == "aimassist.AimAssist");
    // Crosshair glyph: a ring is drawn in the idle grey.
    assert(button->icon.find("<circle") != std::string::npos);
    assert(button->icon.find("#D0D0D0") != std::string::npos);
    assert(button->icon.find("#7CFF7C") == std::string::npos);

    assert(registry.fire("aimassist_toggle"));
    assert(mod.masterEnabled && mod.enabled);
    button = registry.find("aimassist_toggle");
    assert(button != nullptr);
    assert(button->icon.find("#7CFF7C") != std::string::npos);

    assert(registry.fire("aimassist_toggle"));
    assert(!mod.masterEnabled && !mod.enabled);
}

} // namespace

int main() {
    initVtables();

    testAlwaysPullsGentlyAndConverges();
    testOutOfConeAndOutOfRangeNeverPull();
    testWhileAttackingActivation();
    testWhileHoldingAttackActivation();
    testYawOnlyAssistIgnoresPitch();
    testLineOfSightBlocksAssist();
    testClientUpdateSteeringAndScreenOpenStop();
    testHighStrengthRampsSmoothly();
    testFullCircleFovAssistsBehindTarget();
    testConfigRoundTrip();
    testScreenToggleButton();

    std::cout << "aimassist_test: all assertions passed\n";
    return 0;
}
