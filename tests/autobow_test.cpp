// Host end-to-end unit tests for AutoBowModule (production autobow.cpp).
// Exercises bow/crossbow draw detection, target mode selection (Players / Mobs /
// Both), LOS blocking, invisible & removed actor filtering, smooth multi-frame
// ClientInstanceUpdate aiming, immediate stop on release/screen-open, and
// JSON config round-trip.
// Build via ./scripts/run_tests.sh.

#include "modules/misc/autobow.cpp"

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

struct FakeItem {
    void** vtable = nullptr;
    std::string descriptionId = "item.bow";
};

struct FakeSharedCounter {
    void* item = nullptr;
};

struct FakeItemStack {
    std::uint8_t pad0[off::Inventory::ItemStackItemCounter]{};
    void* counter = nullptr;
    std::uint8_t pad1[off::Inventory::ItemStackCount - off::Inventory::ItemStackItemCounter - sizeof(void*)]{};
    std::uint8_t count = 1;
    std::uint8_t valid = 1;
    std::string rawNameId = "bow";
};
static_assert(offsetof(FakeItemStack, counter) == off::Inventory::ItemStackItemCounter);
static_assert(offsetof(FakeItemStack, count) == off::Inventory::ItemStackCount);
static_assert(offsetof(FakeItemStack, valid) == off::Inventory::ItemStackValid);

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
    int useDurationRemaining = 0;
    void* carriedItem = nullptr;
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

// Mock vtables.
void* fakeGetCarriedItem(void* player) {
    return static_cast<FakeActor*>(player)->carriedItem;
}

int fakeGetItemUseDuration(void* player) {
    return static_cast<FakeActor*>(player)->useDurationRemaining;
}

const std::string& fakeGetDescriptionId(const void* item) {
    return static_cast<const FakeItem*>(item)->descriptionId;
}

void* fakeGetLocalPlayer(void* client) {
    return static_cast<FakeClientInstance*>(client)->localPlayer;
}

std::array<void*, 160> g_playerVtable{};
std::array<void*, 16> g_itemVtable{};
std::array<void*, 40> g_clientVtable{};

void initVtables() {
    g_playerVtable.fill(nullptr);
    g_playerVtable[off::VTable::PlayerGetCarriedItem] = reinterpret_cast<void*>(&fakeGetCarriedItem);
    g_playerVtable[off::VTable::PlayerGetItemUseDuration] = reinterpret_cast<void*>(&fakeGetItemUseDuration);

    g_itemVtable.fill(nullptr);
    g_itemVtable[off::Inventory::ItemGetDescriptionIdVtableIndex] = reinterpret_cast<void*>(&fakeGetDescriptionId);

    g_clientVtable.fill(nullptr);
    g_clientVtable[off::VTable::ClientInstanceGetLocalPlayer] = reinterpret_cast<void*>(&fakeGetLocalPlayer);
}

// Spy state for native function hooks resolved via bedrocktools::memory::resolve.
struct TestWorld {
    std::vector<DistanceSortedActor> nearby;
    std::vector<Vec2> appliedDeltas;
    bool applyRotatesPlayer = true;
    bool enableRawNameId = true;
    int solidWallZ = 999999; // No wall by default.
    int solidWallMinX = -999;
    int solidWallMaxX = 999;
} g_world;

void fakeApplyTurnDelta(void* localPlayer, const Vec2* delta) {
    assert(localPlayer != nullptr && delta != nullptr);
    g_world.appliedDeltas.push_back(*delta);
    if (g_world.applyRotatesPlayer) {
        auto* actor = static_cast<FakeActor*>(localPlayer);
        auto* rot = static_cast<Vec2*>(actor->rotationComp);
        // Matches 1.26.60.X CameraOrbitComponent (0x11E9D96C -> 0x11E9AA08 -> 0x135228FC):
        // positive turnDelta.x increases polar angle -> looks UP (actor pitch decreases);
        // positive turnDelta.y increases azimuth -> turns RIGHT (actor yaw increases).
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
    return pos.z == g_world.solidWallZ &&
           pos.x >= g_world.solidWallMinX && pos.x <= g_world.solidWallMaxX;
}

std::string fakeGetRawNameId(void* stack) {
    return static_cast<FakeItemStack*>(stack)->rawNameId;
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
        actor.vtable = g_playerVtable.data();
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

struct WeaponBundle {
    FakeItem item{};
    FakeSharedCounter counter{};
    FakeItemStack stack{};

    void setup(const char* rawName, const char* descId) {
        item.vtable = g_itemVtable.data();
        item.descriptionId = descId;
        counter.item = &item;
        stack.counter = &counter;
        stack.count = 1;
        stack.valid = 1;
        stack.rawNameId = rawName;
    }
};

void resetWorld() {
    g_world = TestWorld{};
    std::lock_guard lock(g_stateMutex);
    g_state = RuntimeAimState{};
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
        case SignatureId::ItemStackBaseGetRawNameId:
            return g_world.enableRawNameId
                ? reinterpret_cast<std::uintptr_t>(&fakeGetRawNameId)
                : 0;
        default:
            return 0;
    }
}
} // namespace bedrocktools::memory

namespace {

void testIdleAndNonBowNeverTurnsCamera() {
    resetWorld();
    AutoBowModule mod;
    mod.onInit();
    mod.setMasterEnabled(true);
    mod.smoothAim = false;

    ActorBundle self;
    self.setup(0.0f, 64.0f, 0.0f, true, false);
    WeaponBundle bow;
    bow.setup("bow", "item.bow");
    self.actor.carriedItem = &bow.stack;

    ActorBundle mob;
    mob.setup(-10.0f, 64.0f, 10.0f, false, true);
    g_world.nearby = {{&mob.actor, 14.0f, 0.0f}};

    // Holding bow idle (not drawing): getItemUseDuration == 0 -> must NOT turn camera.
    self.actor.useDurationRemaining = 0;
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.empty());

    // Eating apple (using non-bow item): getItemUseDuration > 0 -> must NOT turn camera.
    WeaponBundle apple;
    apple.setup("apple", "item.apple");
    self.actor.carriedItem = &apple.stack;
    self.actor.useDurationRemaining = 24;
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.empty());

    // Holding "bowl" (prefix trap): must NOT turn camera.
    WeaponBundle bowl;
    bowl.setup("bowl", "item.bowl");
    self.actor.carriedItem = &bowl.stack;
    self.actor.useDurationRemaining = 10;
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.empty());

    // Drawing crossbow when includeCrossbow == false -> must NOT turn camera.
    WeaponBundle crossbow;
    crossbow.setup("crossbow", "item.crossbow");
    self.actor.carriedItem = &crossbow.stack;
    self.actor.useDurationRemaining = 20;
    mod.includeCrossbow = false;
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.empty());

    // Drawing crossbow when includeCrossbow == true -> DOES aim!
    mod.includeCrossbow = true;
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.size() == 1);
    // Target is at (-10, 64, +10) -> yaw should turn positive toward +45 deg (West-South).
    assert(near(self.rot.y, 45.0f, 0.5f));
}

void testTargetModePlayersVsMobsVsBoth() {
    resetWorld();
    AutoBowModule mod;
    mod.onInit();
    mod.setMasterEnabled(true);
    mod.smoothAim = false;
    mod.gravityCompensation = false;
    mod.predictMovement = false;
    mod.priority = autobow::PriorityDistance;

    ActorBundle self;
    self.setup(0.0f, 64.0f, 0.0f, true, false);
    WeaponBundle bow;
    bow.setup("bow", "item.bow");
    self.actor.carriedItem = &bow.stack;
    self.actor.useDurationRemaining = 71980;

    // Player is to our RIGHT (-X, +Z -> yaw = +45 deg, distance ~28.3).
    ActorBundle enemyPlayer;
    enemyPlayer.setup(-20.0f, 64.0f, 20.0f, true, false);
    // Mob is to our LEFT (+X, +Z -> yaw = -45 deg, distance ~14.1).
    ActorBundle zombie;
    zombie.setup(10.0f, 64.0f, 10.0f, false, true);

    g_world.nearby = {
        {&zombie.actor, 14.1f, 0.0f},
        {&enemyPlayer.actor, 28.3f, 0.0f},
    };

    // 1. TargetMode = Players -> must turn RIGHT (+45 deg) to the player, ignoring closer mob.
    self.rot = {0.0f, 0.0f};
    g_world.appliedDeltas.clear();
    mod.targetMode = autobow::TargetPlayers;
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.size() == 1);
    assert(near(self.rot.y, 45.0f, 0.5f));

    // 2. TargetMode = Mobs -> must turn LEFT (-45 deg) to the zombie.
    self.rot = {0.0f, 0.0f};
    g_world.appliedDeltas.clear();
    mod.clearRuntimeState();
    mod.targetMode = autobow::TargetMobs;
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.size() == 1);
    assert(near(self.rot.y, -45.0f, 0.5f));

    // 3. TargetMode = Both + Priority = Distance -> picks closer zombie (-45 deg).
    self.rot = {0.0f, 0.0f};
    g_world.appliedDeltas.clear();
    mod.clearRuntimeState();
    mod.targetMode = autobow::TargetBoth;
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.size() == 1);
    assert(near(self.rot.y, -45.0f, 0.5f));
}

void testLosInvisibleRemovedAndDescriptionFallback() {
    resetWorld();
    g_world.enableRawNameId = false; // Force fallback to Item::getDescriptionId!
    g_world.solidWallZ = 5;
    g_world.solidWallMinX = -2;
    g_world.solidWallMaxX = 2;

    AutoBowModule mod;
    mod.onInit();
    mod.setMasterEnabled(true);
    mod.smoothAim = false;
    mod.gravityCompensation = false;
    mod.predictMovement = false;
    mod.requireLineOfSight = true;
    mod.ignoreInvisible = true;
    mod.targetMode = autobow::TargetBoth;
    mod.priority = autobow::PriorityDistance;

    ActorBundle self;
    self.setup(0.5f, 64.0f, 0.5f, true, false);
    WeaponBundle bow;
    bow.setup("ignored", "item.bow.name");
    self.actor.carriedItem = &bow.stack;
    self.actor.useDurationRemaining = 71975;

    // 1. Closest mob is behind the solid wall at z=5 (x=0.5, z=10.5).
    ActorBundle walledMob;
    walledMob.setup(0.5f, 64.0f, 10.5f, false, true);
    // 2. Invisible player in clear view.
    ActorBundle invisPlayer;
    invisPlayer.setup(-5.0f, 64.0f, 12.0f, true, false);
    invisPlayer.actor.invisible = true;
    // 3. Removed/dead mob in clear view.
    ActorBundle removedMob;
    removedMob.setup(4.0f, 64.0f, 10.0f, false, true);
    removedMob.actor.removed = 1;
    // 4. Visible live mob to the left (+X = 12, +Z = 12 -> yaw = -45 deg).
    ActorBundle visibleMob;
    visibleMob.setup(12.5f, 64.0f, 12.5f, false, true);

    g_world.nearby = {
        {&walledMob.actor, 10.0f, 0.0f},
        {&invisPlayer.actor, 13.0f, 0.0f},
        {&removedMob.actor, 10.5f, 0.0f},
        {&visibleMob.actor, 17.0f, 0.0f},
    };

    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.size() == 1);
    assert(near(self.rot.y, -45.0f, 1.0f));
}

void testAndroidTbiPointerValidation() {
    // Regression test: Android 11+ ARM64 Scudo / MTE heap pointers carry a
    // non-zero top byte (e.g. 0xB4 or 0xF0 in bits [63:56]).
    assert(!isValidPtr(nullptr));
    assert(!isValidPtr(reinterpret_cast<const void*>(0x1000ULL)));
    assert(!isValidPtr(reinterpret_cast<const void*>(0xB400000000000000ULL)));
    assert(isValidPtr(reinterpret_cast<const void*>(0xB400007A12345678ULL)));
    assert(isValidPtr(reinterpret_cast<const void*>(0xFF00007A12345678ULL)));
    assert(isValidPtr(reinterpret_cast<const void*>(0x0000007234567890ULL)));
}

void testSmoothClientUpdateAndStopOnReleaseOrScreenOpen() {
    resetWorld();
    AutoBowModule mod;
    mod.onInit();
    mod.setMasterEnabled(true);
    mod.smoothAim = true;
    mod.smoothAimSpeed = 0.5f;
    mod.gravityCompensation = false;
    mod.predictMovement = false;

    ActorBundle self;
    self.setup(0.0f, 64.0f, 0.0f, true, false);
    WeaponBundle bow;
    bow.setup("bow", "item.bow");
    self.actor.carriedItem = &bow.stack;
    self.actor.useDurationRemaining = 71980;

    ActorBundle mob;
    mob.setup(-20.0f, 64.0f, 20.0f, false, true); // yaw = +45 deg
    g_world.nearby = {{&mob.actor, 28.3f, 0.0f}};

    FakeClientInstance client{};
    client.vtable = g_clientVtable.data();
    client.localPlayer = &self.actor;

    // First draw tick applies an immediate smooth step (zero 1-tick delay).
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.size() == 1);
    assert(self.rot.y > 0.0f && self.rot.y < 45.0f);

    // ClientInstanceUpdate matches livePlayer, claims smooth frame steering, and advances smoothly.
    const float yawAfterTick = self.rot.y;
    mod.onClientUpdate(&client);
    assert(g_world.appliedDeltas.size() == 2);
    assert(self.rot.y > yawAfterTick && self.rot.y < 45.0f);

    // Subsequent tick defers stepping to active ClientInstanceUpdate while smoothAim is on.
    const std::size_t callsBeforeTick2 = g_world.appliedDeltas.size();
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.size() == callsBeforeTick2);

    // Releasing the bow (getItemUseDuration == 0) immediately stops camera turns on the next frame!
    self.actor.useDurationRemaining = 0;
    const std::size_t callsBeforeRelease = g_world.appliedDeltas.size();
    mod.onClientUpdate(&client);
    assert(g_world.appliedDeltas.size() == callsBeforeRelease);

    // Opening a container/chat screen clears active lock immediately.
    self.actor.useDurationRemaining = 71980;
    mod.onPlayerTick(&self.actor);
    mod.onScreenStateChanged(true);
    const std::size_t callsBeforeScreen = g_world.appliedDeltas.size();
    mod.onClientUpdate(&client);
    assert(g_world.appliedDeltas.size() == callsBeforeScreen);
}

void testVerticalAndHorizontalConvergence() {
    resetWorld();
    AutoBowModule mod;
    mod.onInit();
    mod.setMasterEnabled(true);
    mod.smoothAim = true;
    mod.smoothAimSpeed = 0.5f;
    mod.gravityCompensation = false;
    mod.predictMovement = false;

    ActorBundle self;
    self.setup(0.0f, 64.0f, 0.0f, true, false);
    WeaponBundle bow;
    bow.setup("bow", "item.bow");
    self.actor.carriedItem = &bow.stack;
    self.actor.useDurationRemaining = 71980;

    // 1. Target perched ABOVE & to the RIGHT (-X, +Y, +Z -> pitch < 0, yaw > 0).
    ActorBundle highMob;
    highMob.setup(-10.0f, 72.0f, 10.0f, false, true);
    g_world.nearby = {{&highMob.actor, 16.0f, 0.0f}};

    const Vec3 eye = autobow::eyePosition(self.aabb.box);
    const Vec3 highAim = autobow::aimPointOnBox(highMob.aabb.box, autobow::AimBody);
    const Vec2 expectedHigh = autobow::directionToAngles(
        {highAim.x - eye.x, highAim.y - eye.y, highAim.z - eye.z});
    assert(expectedHigh.x < -15.0f && expectedHigh.y > 40.0f);

    self.rot = {0.0f, 0.0f};
    g_world.appliedDeltas.clear();
    for (int tick = 0; tick < 20; ++tick) {
        {
            std::lock_guard lock(g_stateMutex);
            if (g_state.lastApply != Clock::time_point{}) {
                g_state.lastApply -= std::chrono::milliseconds(50);
            }
        }
        mod.onPlayerTick(&self.actor);
        assert(std::fabs(self.rot.x) < 80.0f);
    }
    assert(!g_world.appliedDeltas.empty());
    // Looking UP requires positive turnDelta.x; turning RIGHT requires positive turnDelta.y.
    assert(g_world.appliedDeltas.front().x > 0.0f);
    assert(g_world.appliedDeltas.front().y > 0.0f);
    assert(near(self.rot.x, expectedHigh.x, 0.5f));
    assert(near(self.rot.y, expectedHigh.y, 0.5f));

    // 2. Target BELOW & to the LEFT (+X, -Y, +Z -> pitch > 0, yaw < 0).
    ActorBundle lowMob;
    lowMob.setup(10.0f, 56.0f, 10.0f, false, true);
    g_world.nearby = {{&lowMob.actor, 16.0f, 0.0f}};
    const Vec3 lowAim = autobow::aimPointOnBox(lowMob.aabb.box, autobow::AimBody);
    const Vec2 expectedLow = autobow::directionToAngles(
        {lowAim.x - eye.x, lowAim.y - eye.y, lowAim.z - eye.z});
    assert(expectedLow.x > 15.0f && expectedLow.y < -40.0f);

    self.rot = {0.0f, 0.0f};
    g_world.appliedDeltas.clear();
    mod.clearRuntimeState();
    for (int tick = 0; tick < 20; ++tick) {
        {
            std::lock_guard lock(g_stateMutex);
            if (g_state.lastApply != Clock::time_point{}) {
                g_state.lastApply -= std::chrono::milliseconds(50);
            }
        }
        mod.onPlayerTick(&self.actor);
        assert(std::fabs(self.rot.x) < 80.0f);
    }
    assert(!g_world.appliedDeltas.empty());
    // Looking DOWN requires negative turnDelta.x; turning LEFT requires negative turnDelta.y.
    assert(g_world.appliedDeltas.front().x < 0.0f);
    assert(g_world.appliedDeltas.front().y < 0.0f);
    assert(near(self.rot.x, expectedLow.x, 0.5f));
    assert(near(self.rot.y, expectedLow.y, 0.5f));
}

void testLauncherRadioSelectionChangesTargetAndAimPoint() {
    resetWorld();
    AutoBowModule mod;
    mod.onInit();
    mod.setMasterEnabled(true);
    mod.smoothAim = false;
    mod.gravityCompensation = false;
    mod.predictMovement = false;

    // Helper reproducing ModuleMenu.cpp onModuleConfigChanged for Radio options:
    // the launcher sends the 0-based index string ("0", "1", "2").
    auto applyLauncherRadio = [&](const char* key, const char* indexValue) {
        nlohmann::json j;
        mod.saveConfig(j);
        j[key] = std::string(indexValue);
        mod.loadConfig(j);
    };

    ActorBundle self;
    self.setup(0.0f, 64.0f, 0.0f, true, false);
    WeaponBundle bow;
    bow.setup("bow", "item.bow");
    self.actor.carriedItem = &bow.stack;
    self.actor.useDurationRemaining = 71980;

    // Player to the RIGHT (-X, +Z -> yaw > 0), Mob to the LEFT (+X, +Z -> yaw < 0).
    ActorBundle otherPlayer;
    otherPlayer.setup(-5.0f, 64.0f, 10.0f, true, false);
    ActorBundle mob;
    mob.setup(5.0f, 64.0f, 10.0f, false, true);
    g_world.nearby = {
        {&mob.actor, 11.2f, 0.0f},
        {&otherPlayer.actor, 11.2f, 0.0f},
    };

    // Launcher selects Target Mode = "0" (Players): MUST aim at player (+yaw), ignore mob.
    applyLauncherRadio("targetMode", "0");
    assert(mod.snapshotConfig().targetMode == autobow::TargetPlayers);
    self.rot = {0.0f, 0.0f};
    mod.clearRuntimeState();
    mod.onPlayerTick(&self.actor);
    assert(self.rot.y > 20.0f);

    // Launcher selects Target Mode = "1" (Mobs): MUST aim at mob (-yaw), ignore player.
    applyLauncherRadio("targetMode", "1");
    assert(mod.snapshotConfig().targetMode == autobow::TargetMobs);
    self.rot = {0.0f, 0.0f};
    mod.clearRuntimeState();
    mod.onPlayerTick(&self.actor);
    assert(self.rot.y < -20.0f);

    // Also verify when only a mob exists and Target Mode = "0" (Players): NEVER aims.
    g_world.nearby = {{&mob.actor, 11.2f, 0.0f}};
    applyLauncherRadio("targetMode", "0");
    self.rot = {0.0f, 0.0f};
    g_world.appliedDeltas.clear();
    mod.clearRuntimeState();
    mod.onPlayerTick(&self.actor);
    assert(g_world.appliedDeltas.empty());

    // Aim Point radio test on a target 10 blocks directly ahead:
    // "0" = Head, "1" = Body, "2" = Feet -> pitchHead < pitchBody < pitchFeet.
    ActorBundle dummy;
    dummy.setup(0.0f, 64.0f, 10.0f, false, true);
    g_world.nearby = {{&dummy.actor, 10.0f, 0.0f}};
    applyLauncherRadio("targetMode", "1"); // Mobs

    auto measurePitchForAimPoint = [&](const char* radioIdx) -> float {
        applyLauncherRadio("aimPoint", radioIdx);
        self.rot = {0.0f, 0.0f};
        mod.clearRuntimeState();
        mod.onPlayerTick(&self.actor);
        return self.rot.x;
    };

    const float pitchHead = measurePitchForAimPoint("0");
    const float pitchBody = measurePitchForAimPoint("1");
    const float pitchFeet = measurePitchForAimPoint("2");
    assert(mod.snapshotConfig().aimPoint == autobow::AimFeet);
    // Negative pitch looks up, positive pitch looks down: Head < Body < Feet.
    assert(pitchHead < pitchBody - 2.0f);
    assert(pitchBody < pitchFeet - 2.0f);
}

void testConfigRoundTrip() {
    AutoBowModule mod;
    nlohmann::json saved;
    mod.saveConfig(saved);

    assert(saved["targetMode"].get<std::string>() == "2,Players,Mobs,Both");
    assert(saved["priority"].get<std::string>() == "0,Crosshair,Distance");
    assert(saved["aimPoint"].get<std::string>() == "1,Head,Body,Feet");
    assert(near(saved["maxRange"].get<float>(), autobow::defaultRange));
    assert(near(saved["fovAngle"].get<float>(), autobow::defaultFovAngle));
    assert(saved["smoothAim"].get<bool>() == true);
    assert(near(saved["smoothAimSpeed"].get<float>(), autobow::defaultSmoothSpeed));
    assert(saved["gravityCompensation"].get<bool>() == true);
    assert(saved["predictMovement"].get<bool>() == true);
    assert(saved["requireLineOfSight"].get<bool>() == true);
    assert(saved["ignoreInvisible"].get<bool>() == true);
    assert(saved["includeCrossbow"].get<bool>() == false);

    // Launcher sends plain numeric index strings on menu selection.
    nlohmann::json launcherUpdate;
    launcherUpdate["targetMode"] = std::string("0");
    launcherUpdate["priority"] = std::string("1");
    launcherUpdate["aimPoint"] = std::string("2");
    mod.loadConfig(launcherUpdate);
    {
        const auto cfg = mod.snapshotConfig();
        assert(cfg.targetMode == autobow::TargetPlayers);
        assert(cfg.priority == autobow::PriorityDistance);
        assert(cfg.aimPoint == autobow::AimFeet);
    }

    // Legacy label-prefixed configs also migrate cleanly.
    nlohmann::json custom;
    custom["targetMode"] = std::string("Players,Players,Mobs,Both");
    custom["priority"] = std::string("Distance");
    custom["aimPoint"] = std::string("Head");
    custom["maxRange"] = 250.0f;      // Should clamp to maxRange (96.0)
    custom["fovAngle"] = 180.0f;
    custom["smoothAim"] = false;
    custom["smoothAimSpeed"] = 0.01f; // Should clamp to minSmoothSpeed (0.05)
    custom["gravityCompensation"] = false;
    custom["predictMovement"] = false;
    custom["requireLineOfSight"] = false;
    custom["ignoreInvisible"] = false;
    custom["includeCrossbow"] = true;

    mod.loadConfig(custom);
    const auto cfg = mod.snapshotConfig();
    assert(cfg.targetMode == autobow::TargetPlayers);
    assert(cfg.priority == autobow::PriorityDistance);
    assert(cfg.aimPoint == autobow::AimHead);
    assert(near(cfg.maxRange, autobow::maxRange));
    assert(near(cfg.fovAngle, 180.0f));
    assert(cfg.smoothAim == false);
    assert(near(cfg.smoothAimSpeed, autobow::minSmoothSpeed));
    assert(cfg.gravityCompensation == false);
    assert(cfg.predictMovement == false);
    assert(cfg.requireLineOfSight == false);
    assert(cfg.ignoreInvisible == false);
    assert(cfg.includeCrossbow == true);

    nlohmann::json resaved;
    mod.saveConfig(resaved);
    assert(resaved["targetMode"].get<std::string>() == "0,Players,Mobs,Both");
    assert(resaved["priority"].get<std::string>() == "1,Crosshair,Distance");
    assert(resaved["aimPoint"].get<std::string>() == "0,Head,Body,Feet");
}

} // namespace

// ---------------------------------------------------------------------------
// On-screen keycap
// ---------------------------------------------------------------------------
// The module has no overlay of its own, so without this button the only way
// to switch it off mid-game is to leave the world and open the mod menu.

void testScreenToggleButton() {
    auto& registry = pl::modmenu::fakeButtons();
    registry.reset();

    AutoBowModule mod;
    mod.moduleId = "autobow.AutoBow";

    // Registered as soon as the launcher has the module, showing "off".
    mod.onMenuRegistered();
    const auto* button = registry.find("autobow_toggle");
    assert(button != nullptr);
    assert(mod.screenButtonRegistered());
    assert(button->moduleId == "autobow.AutoBow");
    assert(button->icon.find("#D0D0D0") != std::string::npos);
    assert(button->icon.find("#7CFF7C") == std::string::npos);

    // A tap switches the module on and repaints the keycap green.
    assert(registry.fire("autobow_toggle"));
    assert(mod.masterEnabled);
    assert(mod.enabled);
    button = registry.find("autobow_toggle");
    assert(button != nullptr);
    assert(button->icon.find("#7CFF7C") != std::string::npos);

    // Tapping again switches it back off.
    assert(registry.fire("autobow_toggle"));
    assert(!mod.masterEnabled);
    assert(!mod.enabled);
    assert(registry.find("autobow_toggle")->icon.find("#D0D0D0") != std::string::npos);

    // Toggling from the mod menu instead of the button keeps the keycap
    // honest: a Toggle-behaviour button could not do this, because the
    // launcher owns that state and offers no way to push one into it.
    mod.setMasterEnabled(true);
    assert(registry.find("autobow_toggle")->icon.find("#7CFF7C") != std::string::npos);
    mod.setMasterEnabled(false);
    assert(registry.find("autobow_toggle")->icon.find("#D0D0D0") != std::string::npos);

    // Re-applying an unchanged state does not churn the launcher's registry.
    const int registered = registry.registerCount["autobow_toggle"];
    mod.syncScreenButton();
    mod.syncScreenButton();
    assert(registry.registerCount["autobow_toggle"] == registered);

    // Switching the setting off removes the button; switching it back on
    // restores it, and the stored config survives a round trip.
    assert(mod.onMenuConfigChanged("showScreenButton", "false"));
    assert(!registry.has("autobow_toggle"));
    assert(!mod.screenButtonRegistered());

    nlohmann::json saved;
    mod.saveConfig(saved);
    assert(saved.contains("showScreenButton"));
    assert(saved["showScreenButton"].get<bool>() == false);

    AutoBowModule restored;
    restored.moduleId = "autobow.AutoBow";
    restored.loadConfig(saved);
    assert(!registry.has("autobow_toggle"));

    saved["showScreenButton"] = true;
    restored.loadConfig(saved);
    assert(registry.has("autobow_toggle"));

    registry.reset();
    std::cout << "[PASS] on-screen keycap registers, follows the module and can be hidden\n";
}

int main() {
    initVtables();
    testAndroidTbiPointerValidation();
    testIdleAndNonBowNeverTurnsCamera();
    testTargetModePlayersVsMobsVsBoth();
    testLosInvisibleRemovedAndDescriptionFallback();
    testSmoothClientUpdateAndStopOnReleaseOrScreenOpen();
    testVerticalAndHorizontalConvergence();
    testLauncherRadioSelectionChangesTargetAndAimPoint();
    testConfigRoundTrip();
    testScreenToggleButton();
    std::cout << "autobow_test passed\n";
    return 0;
}
