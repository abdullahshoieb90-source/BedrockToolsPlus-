// Integration-style host test for Trajectory Preview (PTP).
// Drives the real tick sampler, NBT inspector, projectile simulator, and
// RenderLevel hook with in-memory Minecraft stand-ins, then verifies all line
// styles, block/entity highlights, multishot/firework/riptide NBT rules,
// offhand fallback, material selection, ScopedShaderColor restoration, and
// config roundtrip.
//
// Build: g++ -std=c++20 -Wall -Wextra -I include -I src -I tests/fakepl -I tests/fakejson
//        tests/trajectory_test.cpp src/core/events/Events.cpp -o /tmp/trajectory_test
// Run:   /tmp/trajectory_test

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "bedrocktools/events/EventBus.hpp"
#include "bedrocktools/events/LocalPlayerTickEvent.hpp"
#include "bedrocktools/events/ScreenStateEvent.hpp"
#include "bedrocktools/memory/Signatures.hpp"
#include "bedrocktools/sdk/Offsets.hpp"
#include "bedrocktools/sdk/Types.hpp"
#include "fake_shader_color.hpp"

namespace {

namespace off = bedrocktools::sdk::offsets;
using bedrocktools::sdk::AABB;
using bedrocktools::sdk::Vec2;
using bedrocktools::sdk::Vec3;

struct Batch {
    int mode = -1;
    int reservedVertices = 0;
    int emittedVertices = 0;
    void* material = nullptr;
    fake_render::Color vertexColor{};
    fake_render::Color outputColor{};
};

std::vector<Batch> g_batches;
Batch g_currentBatch;
fake_render::GpuColor g_gpu;

void fakeRenderLevel(void*, void*, void*) {}
void fakeServerPlayerNormalTick(void*) {}
void* fakeServerPlayerDtor(void* p) { return p; }
void* fakeLevelDtor(void* p) { return p; }
int g_fakeServerPlayerToken = 1;
void fakeTessBegin(void*, void*, int mode, int vertexCount, int) {
    g_currentBatch = {};
    g_currentBatch.mode = mode;
    g_currentBatch.reservedVertices = vertexCount;
}
void fakeTessColor(void*, float r, float g, float b, float a) {
    g_currentBatch.vertexColor = {r, g, b, a};
}
void fakeTessVertex(void*, float, float, float) {
    ++g_currentBatch.emittedVertices;
}
void fakeRenderMesh(void* screenContext, void*, void* material, char*) {
    g_currentBatch.material = material;
    auto* holder = fake_render::colorHolder(screenContext);
    if (holder) g_currentBatch.outputColor = g_gpu.draw(*holder, g_currentBatch.vertexColor);
    g_batches.push_back(g_currentBatch);
}

// Forward declarations for native hooks bound by resolve().
struct TestDistanceSortedActor {
    void* mActor;
    float mDistance;
    float _pad;
};
struct TestActorVec {
    TestDistanceSortedActor* begin;
    TestDistanceSortedActor* end;
    TestDistanceSortedActor* cap;
};
struct TestBlockPosI {
    int x;
    int y;
    int z;
};
struct TestNbtKey {
    const char* data;
    std::size_t len;
};

std::vector<TestDistanceSortedActor> g_nearbyActors;
std::unordered_map<void*, std::string> g_stackRawNames;
std::unordered_map<void*, bool> g_actorIsPlayerMap;
std::unordered_map<void*, bool> g_actorIsInvisibleMap;
void* g_offhandStack = nullptr;
bool (*g_solidBlockPredicate)(int x, int y, int z) = nullptr;

// Fake NBT map: keyed by (treeRootPtr, keyName) -> fake node pointer.
std::unordered_map<void*, std::unordered_map<std::string, void*>> g_nbtTrees;

TestActorVec fakeFetchNearby(void*, Vec3*, int) {
    return {g_nearbyActors.data(),
            g_nearbyActors.data() + g_nearbyActors.size(),
            g_nearbyActors.data() + g_nearbyActors.size()};
}
bool fakeActorIsPlayer(void* actor) {
    auto it = g_actorIsPlayerMap.find(actor);
    return it != g_actorIsPlayerMap.end() && it->second;
}
bool fakeActorIsInvisible(void* actor) {
    auto it = g_actorIsInvisibleMap.find(actor);
    return it != g_actorIsInvisibleMap.end() && it->second;
}
const void* fakeActorGetOffhandSlot(const void*) {
    return g_offhandStack;
}
bool fakeIsSolidBlockingBlock(void*, const TestBlockPosI& pos) {
    return g_solidBlockPredicate && g_solidBlockPredicate(pos.x, pos.y, pos.z);
}
std::string fakeGetRawNameId(void* stack) {
    auto it = g_stackRawNames.find(stack);
    return it == g_stackRawNames.end() ? std::string{} : it->second;
}
void* fakeNbtTreeFind(void* treeRoot, const TestNbtKey* key) {
    if (!treeRoot || !key || !key->data) return nullptr;
    auto treeIt = g_nbtTrees.find(treeRoot);
    if (treeIt == g_nbtTrees.end()) return nullptr;
    const std::string k(key->data, key->len);
    auto nodeIt = treeIt->second.find(k);
    if (nodeIt == treeIt->second.end()) return nullptr;
    return nodeIt->second;
}

template <typename T, std::size_t N>
void writeAt(std::array<std::byte, N>& storage, std::size_t offset, const T& value) {
    std::memcpy(storage.data() + offset, &value, sizeof(T));
}

} // namespace

namespace bedrocktools::memory {
std::uintptr_t resolve(SignatureId id) {
    switch (id) {
        case SignatureId::RenderLevel:
            return reinterpret_cast<std::uintptr_t>(&fakeRenderLevel);
        case SignatureId::TessellatorBegin:
            return reinterpret_cast<std::uintptr_t>(&fakeTessBegin);
        case SignatureId::TessellatorColor:
            return reinterpret_cast<std::uintptr_t>(&fakeTessColor);
        case SignatureId::TessellatorVertex:
            return reinterpret_cast<std::uintptr_t>(&fakeTessVertex);
        case SignatureId::MeshHelpersRenderMeshImmediately2:
            return reinterpret_cast<std::uintptr_t>(&fakeRenderMesh);
        case SignatureId::ActorFetchNearbyActorsSorted:
            return reinterpret_cast<std::uintptr_t>(&fakeFetchNearby);
        case SignatureId::ActorIsPlayer:
            return reinterpret_cast<std::uintptr_t>(&fakeActorIsPlayer);
        case SignatureId::ActorIsInvisible:
            return reinterpret_cast<std::uintptr_t>(&fakeActorIsInvisible);
        case SignatureId::ActorGetOffhandSlot:
            return reinterpret_cast<std::uintptr_t>(&fakeActorGetOffhandSlot);
        case SignatureId::BlockSourceIsSolidBlockingBlock:
            return reinterpret_cast<std::uintptr_t>(&fakeIsSolidBlockingBlock);
        case SignatureId::ItemStackBaseGetRawNameId:
            return reinterpret_cast<std::uintptr_t>(&fakeGetRawNameId);
        case SignatureId::NbtTreeFind:
            return reinterpret_cast<std::uintptr_t>(&fakeNbtTreeFind);
        case SignatureId::ServerPlayerNormalTick:
            return reinterpret_cast<std::uintptr_t>(&fakeServerPlayerNormalTick);
        case SignatureId::ServerPlayerDtor:
            return reinterpret_cast<std::uintptr_t>(&fakeServerPlayerDtor);
        case SignatureId::LevelDtor:
            return reinterpret_cast<std::uintptr_t>(&fakeLevelDtor);
        default:
            return 0;
    }
}
} // namespace bedrocktools::memory

// Include the production implementation so this integration test exercises the
// exact runtime tick sampler, NBT inspector, and RenderLevel draw passes.
#include "modules/visual/trajectory.cpp"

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

struct FakeItem {
    std::array<void*, 130> vtable{};
    alignas(std::max_align_t) std::array<std::byte, 0x40> body{};
    std::string descId;
    int maxUseDuration = 72000;

    static const std::string& getDesc(const void* self) {
        const auto* item = reinterpret_cast<const FakeItem*>(
            reinterpret_cast<const std::byte*>(self) - offsetof(FakeItem, body));
        return item->descId;
    }
    static int getMaxUse(const void* self, const void*) {
        const auto* item = reinterpret_cast<const FakeItem*>(
            reinterpret_cast<const std::byte*>(self) - offsetof(FakeItem, body));
        return item->maxUseDuration;
    }

    FakeItem(std::string desc = "", int maxUse = 72000)
        : descId(std::move(desc)), maxUseDuration(maxUse) {
        vtable[off::Inventory::ItemGetDescriptionIdVtableIndex] =
            reinterpret_cast<void*>(&FakeItem::getDesc);
        vtable[off::VTable::ItemGetMaxUseDuration] =
            reinterpret_cast<void*>(&FakeItem::getMaxUse);
        void* vt = vtable.data();
        writeAt(body, 0, vt);
    }

    void* ptr() { return body.data(); }
};

struct FakeStack {
    alignas(std::max_align_t) std::array<std::byte, 0x90> data{};
    void* itemCounter[2]{nullptr, nullptr};

    void setup(FakeItem* item, std::uint8_t count, const std::string& rawName, void* userData = nullptr) {
        std::memset(data.data(), 0, data.size());
        itemCounter[0] = item ? item->ptr() : nullptr;
        void* counterPtr = itemCounter;
        writeAt(data, off::Inventory::ItemStackItemCounter, counterPtr);
        writeAt(data, off::ShulkerPreview::ItemStackBaseUserData, userData);
        writeAt(data, off::Inventory::ItemStackCount, count);
        writeAt(data, off::Inventory::ItemStackValid, static_cast<std::uint8_t>(count > 0 ? 1 : 0));
        g_stackRawNames[data.data()] = rawName;
    }

    void* ptr() { return data.data(); }
};

struct FakeNbtNode {
    alignas(std::max_align_t) std::array<std::byte, 0x80> data{};
    std::string* placedString = nullptr;

    ~FakeNbtNode() {
        if (placedString) placedString->~basic_string();
    }

    void setType(std::uint32_t t) {
        writeAt(data, off::ShulkerPreview::NbtNodeType, t);
    }

    void setString(const std::string& s) {
        if (placedString) {
            placedString->~basic_string();
            placedString = nullptr;
        }
        setType(8u);
        placedString = new (data.data() + off::ShulkerPreview::NbtNodeNumericValue) std::string(s);
    }

    void setShort(std::int16_t v) {
        setType(2u);
        writeAt(data, off::ShulkerPreview::NbtNodeNumericValue, v);
    }

    void setList(std::vector<void*>& entries) {
        setType(9u);
        const std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(entries.data());
        const std::uintptr_t end = reinterpret_cast<std::uintptr_t>(entries.data() + entries.size());
        writeAt(data, off::ShulkerPreview::NbtNodeNumericValue, begin);
        writeAt(data, off::ShulkerPreview::NbtNodeNumericValue + sizeof(void*), end);
    }

    void* compoundPayload() { return data.data() + off::ShulkerPreview::NbtNodePayload; }
    void* ptr() { return data.data(); }
};

struct FakeActor {
    std::array<void*, 160> vtable{};
    alignas(std::max_align_t) std::array<std::byte, 0x400> body{};
    alignas(std::max_align_t) std::array<std::byte, 0x80> aabbComp{};
    alignas(std::max_align_t) std::array<std::byte, 0x40> rotComp{};
    alignas(std::max_align_t) std::array<std::byte, 0x100> dimension{};
    alignas(std::max_align_t) std::array<std::byte, 0x40> blockSource{};
    alignas(std::max_align_t) std::array<std::byte, 0x40> clientLevel{};
    void* carriedStack = nullptr;
    int itemUseDuration = 0;

    static void* getCarried(void* self) {
        auto* actor = reinterpret_cast<FakeActor*>(
            reinterpret_cast<std::byte*>(self) - offsetof(FakeActor, body));
        return actor->carriedStack;
    }
    static int getUseDur(void* self) {
        auto* actor = reinterpret_cast<FakeActor*>(
            reinterpret_cast<std::byte*>(self) - offsetof(FakeActor, body));
        return actor->itemUseDuration;
    }

    void init(const AABB& box, const Vec2& rot, std::uint32_t categories) {
        std::memset(body.data(), 0, body.size());
        vtable.fill(nullptr);
        vtable[off::VTable::PlayerGetCarriedItem] = reinterpret_cast<void*>(&FakeActor::getCarried);
        vtable[off::VTable::PlayerGetItemUseDuration] = reinterpret_cast<void*>(&FakeActor::getUseDur);
        void* vt = vtable.data();
        writeAt(body, 0, vt);
        writeAt(body, off::Actor::mCategories, categories);
        writeAt(body, off::Actor::mRemoved, static_cast<std::uint8_t>(0));

        void* aabbPtr = aabbComp.data();
        writeAt(body, off::Actor::mStateVectorComponent + off::BuiltInActorComponents::mAABBShapeComponent, aabbPtr);
        writeAt(aabbComp, off::AABBShapeComponent::mAABB, box);

        void* rotPtr = rotComp.data();
        writeAt(body, off::Actor::mActorRotationComponent, rotPtr);
        writeAt(rotComp, 0, rot);

        void* dimPtr = dimension.data();
        void* bsPtr = blockSource.data();
        void* levelPtr = clientLevel.data();
        writeAt(body, off::Actor::mDimension, dimPtr);
        writeAt(body, off::Actor::mLevel, levelPtr);
        writeAt(dimension, off::Dimension::mBlockSource, bsPtr);
    }

    void setLevel(void* levelPtr) {
        writeAt(body, off::Actor::mLevel, levelPtr);
    }

    void* ptr() { return body.data(); }
};

struct FakeRenderEnv {
    alignas(std::max_align_t) std::array<std::byte, 0x800> levelRenderer{};
    alignas(std::max_align_t) std::array<std::byte, 0x800> levelRendererPlayer{};
    alignas(std::max_align_t) std::array<std::byte, 0x200> screenContext{};
    alignas(std::max_align_t) std::array<std::byte, 0x40> tessellator{};
    fake_render::ShaderColor shaderColor{};
    int fakeSelectionToken = 1;
    int fakeTranslucentToken = 2;
    int fakeThroughWallsToken = 3;

    void init(const Vec3& camPos) {
        void* lrp = levelRendererPlayer.data();
        writeAt(levelRenderer, off::LevelRenderer::mLevelRendererPlayer, lrp);
        writeAt(levelRendererPlayer, off::LevelRendererPlayer::mCamPos, camPos);

        void* tess = tessellator.data();
        writeAt(screenContext, off::ScreenContext::mTessellator, tess);
        fake_render::ShaderColor* colorPtr = &shaderColor;
        writeAt(screenContext, fake_render::kColorHolderOffset, colorPtr);
        shaderColor.rgba = {0.25f, 0.5f, 0.75f, 0.5f};

        s_selectionMaterial.data[0] = &fakeSelectionToken;
        s_translucentMaterial.data[0] = &fakeTranslucentToken;
        s_throughWallsMaterial.data[0] = &fakeThroughWallsToken;
    }
};

void resetTestEnv(bool localWorld = true) {
    g_batches.clear();
    g_nearbyActors.clear();
    g_stackRawNames.clear();
    g_actorIsPlayerMap.clear();
    g_actorIsInvisibleMap.clear();
    g_nbtTrees.clear();
    g_offhandStack = nullptr;
    g_solidBlockPredicate = nullptr;
    clearSnapshot();
    s_localWorldGate.reset();
    if (localWorld) {
        serverPlayerNormalTickHook(&g_fakeServerPlayerToken);
    }
}

void testBowBlockHitAndStyles(ProjectileTrajectoryModule& mod, FakeRenderEnv& env) {
    resetTestEnv();
    g_solidBlockPredicate = [](int, int y, int) { return y < 64; };

    FakeItem bowItem("item.bow");
    FakeStack bowStack;
    bowStack.setup(&bowItem, 1, "bow");

    FakeActor player;
    player.init({{0.2f, 64.0f, 0.2f}, {0.8f, 65.8f, 0.8f}}, {0.0f, 0.0f}, off::ActorCategories::IsPlayer);
    player.carriedStack = bowStack.ptr();

    mod.lineStyle = trajectory::StyleSolid;
    mod.lineOpacity = 0.85f;
    mod.impactMarker = true;
    mod.blockHighlight = true;
    mod.throughWalls = false;

    bedrocktools::events::LocalPlayerTickEvent tick{
        reinterpret_cast<bedrocktools::sdk::Player*>(player.ptr())};
    bedrocktools::events::bus().publish(tick);

    g_batches.clear();
    env.shaderColor.rgba = {0.2f, 0.4f, 0.6f, 0.8f};
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());

    // Expect: 1) trajectory solid line, 2) impact ring marker, 3) block face fill, 4) block outline.
    check(g_batches.size() == 4, "solid bow block hit emits 4 batches (line + marker + fill + outline)");
    check(g_batches[0].material == &s_translucentMaterial,
          "opacity < 1 selects depth-tested translucent material");
    check(env.shaderColor.rgba == fake_render::Color{0.2f, 0.4f, 0.6f, 0.8f},
          "ScopedShaderColor restores prior shader color after draw");

    // Through-walls switches to no-depth material.
    mod.throughWalls = true;
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(!g_batches.empty() && g_batches[0].material == &s_throughWallsMaterial,
          "throughWalls selects no-depth material");
    mod.throughWalls = false;

    // Dashed & Dotted line styles emit valid quad batches.
    mod.lineStyle = trajectory::StyleDashed;
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.size() == 4 && g_batches[0].emittedVertices > 0,
          "dashed style renders trajectory + markers");

    mod.lineStyle = trajectory::StyleDotted;
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.size() == 4 && g_batches[0].mode == 1 && g_batches[0].emittedVertices >= 8,
          "dotted style emits camera-facing dot quads");
    mod.lineStyle = trajectory::StyleSolid;

    // onlyWhenAiming hides idle bow, shows drawn bow.
    mod.onlyWhenAiming = true;
    player.itemUseDuration = 0;
    bedrocktools::events::bus().publish(tick);
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.empty(), "onlyWhenAiming suppresses idle bow");

    player.itemUseDuration = 71985; // 15 ticks drawn
    bedrocktools::events::bus().publish(tick);
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.size() == 4, "onlyWhenAiming renders actively drawn bow");
    mod.onlyWhenAiming = false;
}

void testEntityHitAndOnlyOnEntityHit(ProjectileTrajectoryModule& mod, FakeRenderEnv& env) {
    resetTestEnv();
    g_solidBlockPredicate = [](int, int y, int) { return y < 64; };

    FakeItem pearlItem("item.ender_pearl");
    FakeStack pearlStack;
    pearlStack.setup(&pearlItem, 4, "ender_pearl");

    FakeActor player;
    player.init({{0.2f, 64.0f, 0.2f}, {0.8f, 65.8f, 0.8f}}, {0.0f, 0.0f}, off::ActorCategories::IsPlayer);
    player.carriedStack = pearlStack.ptr();

    FakeActor enemy;
    enemy.init({{0.2f, 64.0f, 5.0f}, {0.8f, 65.8f, 5.6f}}, {0.0f, 180.0f}, off::ActorCategories::IsPlayer);
    g_actorIsPlayerMap[enemy.ptr()] = true;
    g_nearbyActors.push_back({enemy.ptr(), 5.0f, 0.0f});

    mod.entityHitColor = 0xFFFF3B30u;
    mod.entityHighlight = true;
    mod.onlyOnEntityHit = true;

    bedrocktools::events::LocalPlayerTickEvent tick{
        reinterpret_cast<bedrocktools::sdk::Player*>(player.ptr())};
    bedrocktools::events::bus().publish(tick);

    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.size() == 4,
          "entity hit renders arc + entity marker + 6-face box fill + box outline");
    check(g_batches[0].vertexColor[0] > 0.95f && g_batches[0].vertexColor[1] < 0.3f,
          "trajectory shifts to entityHitColor on entity impact");

    // Look away -> hits floor block only -> onlyOnEntityHit suppresses rendering.
    Vec2 awayRot{0.0f, 180.0f};
    writeAt(player.rotComp, 0, awayRot);
    bedrocktools::events::bus().publish(tick);
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.empty(), "onlyOnEntityHit hides trajectory when missing entities");
    mod.onlyOnEntityHit = false;
}

void testCrossbowMultishotFireworkAndRiptideNbt(ProjectileTrajectoryModule& mod, FakeRenderEnv& env) {
    resetTestEnv();
    g_solidBlockPredicate = [](int, int y, int) { return y < 64; };

    // Build fake root compound + chargedItem (firework_rocket) + ench (Multishot = 33).
    alignas(std::max_align_t) std::array<std::byte, 0x40> rootCompound{};
    FakeNbtNode chargedNode;
    chargedNode.setType(10u); // CompoundTag
    FakeNbtNode chargedNameNode;
    chargedNameNode.setString("minecraft:firework_rocket");

    alignas(std::max_align_t) std::array<std::byte, 0x40> enchEntryCompound{};
    FakeNbtNode enchIdNode;
    enchIdNode.setShort(trajectory::kEnchantMultishot);
    std::vector<void*> enchEntries{enchEntryCompound.data()};
    FakeNbtNode enchListNode;
    enchListNode.setList(enchEntries);

    g_nbtTrees[rootCompound.data() + off::ShulkerPreview::CompoundTagTreeRoot]["chargedItem"] = chargedNode.ptr();
    g_nbtTrees[rootCompound.data() + off::ShulkerPreview::CompoundTagTreeRoot]["ench"] = enchListNode.ptr();
    g_nbtTrees[static_cast<std::byte*>(chargedNode.compoundPayload()) + off::ShulkerPreview::CompoundTagTreeRoot]["Name"] =
        chargedNameNode.ptr();
    g_nbtTrees[enchEntryCompound.data() + off::ShulkerPreview::CompoundTagTreeRoot]["id"] = enchIdNode.ptr();

    FakeItem xbowItem("item.crossbow", 25);
    FakeStack xbowStack;
    xbowStack.setup(&xbowItem, 1, "crossbow", rootCompound.data());

    FakeActor player;
    player.init({{0.2f, 64.0f, 0.2f}, {0.8f, 65.8f, 0.8f}}, {0.0f, 0.0f}, off::ActorCategories::IsPlayer);
    player.carriedStack = xbowStack.ptr();

    mod.impactMarker = false;
    mod.blockHighlight = false;
    mod.entityHighlight = false;

    bedrocktools::events::LocalPlayerTickEvent tick{
        reinterpret_cast<bedrocktools::sdk::Player*>(player.ptr())};
    bedrocktools::events::bus().publish(tick);

    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.size() == 3,
          "multishot firework crossbow renders 3 straight trajectories");

    // Riptide trident suppresses preview.
    enchIdNode.setShort(trajectory::kEnchantRiptide);
    FakeItem tridentItem("item.trident");
    FakeStack tridentStack;
    tridentStack.setup(&tridentItem, 1, "trident", rootCompound.data());
    player.carriedStack = tridentStack.ptr();

    bedrocktools::events::bus().publish(tick);
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.empty(), "riptide trident is suppressed via NBT enchant id 30");

    // Offhand fallback when mainhand is a non-projectile sword.
    FakeItem swordItem("item.diamond_sword");
    FakeStack swordStack;
    swordStack.setup(&swordItem, 1, "diamond_sword");
    FakeItem windItem("item.wind_charge");
    FakeStack windStack;
    windStack.setup(&windItem, 8, "wind_charge");
    player.carriedStack = swordStack.ptr();
    g_offhandStack = windStack.ptr();
    mod.checkOffhand = true;

    bedrocktools::events::bus().publish(tick);
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.size() == 1, "offhand wind_charge renders when mainhand holds sword");

    // Screen opened clears runtime state immediately.
    bedrocktools::events::ScreenStateEvent pauseEv{
        bedrocktools::events::ScreenKind::Container,
        bedrocktools::events::ScreenPhase::Opened,
        nullptr};
    bedrocktools::events::bus().publish(pauseEv);
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.empty(), "ScreenPhase::Opened clears active trajectory snapshot");

    mod.impactMarker = true;
    mod.blockHighlight = true;
    mod.entityHighlight = true;
}

void testConfigRoundtrip(ProjectileTrajectoryModule& mod) {
    nlohmann::json cfg;
    cfg["lineStyle"] = "2"; // Launcher radio index for Dotted
    cfg["lineColor"] = "#00FF88";
    cfg["entityHitColor"] = "#FF00AA";
    cfg["lineOpacity"] = 0.75f;
    cfg["lineThickness"] = 6.5f;
    cfg["rainbow"] = true;
    cfg["rainbowSpeed"] = 0.5f;
    cfg["onlyWhenAiming"] = true;
    cfg["onlyOnEntityHit"] = true;
    cfg["showFishingRod"] = true;
    cfg["throughWalls"] = true;
    mod.loadConfig(cfg);

    nlohmann::json saved;
    mod.saveConfig(saved);
    check(saved["lineStyle"].get<std::string>() == "2,Solid,Dashed,Dotted",
          "saveConfig emits launcher-format numeric radio index");
    check(saved["lineColor"].get<std::string>() == "#00FF88",
          "saveConfig preserves #RRGGBB lineColor");
    check(saved["entityHitColor"].get<std::string>() == "#FF00AA",
          "saveConfig preserves #RRGGBB entityHitColor");
    check(std::fabs(saved["lineThickness"].get<float>() - 6.5f) < 1e-4f,
          "saveConfig preserves lineThickness");
    check(saved["onlyOnEntityHit"].get<bool>() == true &&
              saved["showFishingRod"].get<bool>() == true &&
              saved["throughWalls"].get<bool>() == true,
          "saveConfig preserves boolean toggles");
}

void testServerBlocking(ProjectileTrajectoryModule& mod, FakeRenderEnv& env) {
    // Reset module flags to defaults for clean draw assertions.
    mod.lineStyle = trajectory::StyleSolid;
    mod.lineOpacity = 0.85f;
    mod.impactMarker = true;
    mod.blockHighlight = true;
    mod.entityHighlight = true;
    mod.onlyWhenAiming = false;
    mod.onlyOnEntityHit = false;
    mod.throughWalls = false;
    mod.enabled = true;

    FakeItem bowItem("item.bow");
    FakeStack bowStack;
    bowStack.setup(&bowItem, 1, "bow");

    FakeActor player;
    player.init({{0.2f, 64.0f, 0.2f}, {0.8f, 65.8f, 0.8f}}, {0.0f, 0.0f}, off::ActorCategories::IsPlayer);
    player.carriedStack = bowStack.ptr();

    int remoteServerLevel = 1;
    int singleplayerLevel1 = 2;
    int singleplayerLevel2 = 3;
    int serverPlayer1 = 101;
    int serverPlayer2 = 102;

    bedrocktools::events::LocalPlayerTickEvent tick{
        reinterpret_cast<bedrocktools::sdk::Player*>(player.ptr())};

    // 1. Fresh remote server join (no ServerPlayer ticks) -> completely suppressed.
    resetTestEnv(/*localWorld=*/false);
    g_solidBlockPredicate = [](int, int y, int) { return y < 64; };
    player.setLevel(&remoteServerLevel);
    player.itemUseDuration = 71980; // fully drawn bow
    bedrocktools::events::bus().publish(tick);
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.empty(), "remote server join blocks trajectory rendering completely");

    // 2. Singleplayer works -> leave (dtors) -> join remote server -> blocked immediately.
    levelDtorHook(&remoteServerLevel);
    serverPlayerNormalTickHook(&serverPlayer1);
    player.setLevel(&singleplayerLevel1);
    bedrocktools::events::bus().publish(tick);
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.size() == 4, "singleplayer world renders trajectory normally");

    serverPlayerDtorHook(&serverPlayer1);
    levelDtorHook(&singleplayerLevel1);
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.empty(), "leaving singleplayer clears snapshot before next tick");

    player.setLevel(&remoteServerLevel);
    bedrocktools::events::bus().publish(tick);
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.empty(), "joining server after singleplayer stays completely blocked");

    // 3. Direct ClientLevel* change from singleplayer to server even without dtors.
    levelDtorHook(&remoteServerLevel);
    serverPlayerNormalTickHook(&serverPlayer1);
    player.setLevel(&singleplayerLevel1);
    bedrocktools::events::bus().publish(tick);
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.size() == 4, "singleplayer re-established before direct switch test");

    player.setLevel(&remoteServerLevel);
    bedrocktools::events::bus().publish(tick);
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.empty(), "direct switch to server ClientLevel* without dtors blocks immediately");

    // 4. Module toggled off -> on while already in singleplayer vs on a server.
    mod.enabled = false;
    mod.onDisable();
    bedrocktools::events::bus().publish(tick); // still on remoteServerLevel
    mod.enabled = true;
    mod.onEnable();
    bedrocktools::events::bus().publish(tick);
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.empty(), "enabling module mid-session on server remains blocked");

    mod.enabled = false;
    mod.onDisable();
    levelDtorHook(&remoteServerLevel);
    serverPlayerNormalTickHook(&serverPlayer2);
    player.setLevel(&singleplayerLevel2);
    bedrocktools::events::bus().publish(tick); // tracked while disabled
    mod.enabled = true;
    mod.onEnable();
    bedrocktools::events::bus().publish(tick);
    g_batches.clear();
    renderTrajectory(env.levelRenderer.data(), env.screenContext.data());
    check(g_batches.size() == 4, "enabling module mid-session in singleplayer works immediately");
}

} // namespace

int main() {
    std::printf("trajectory_test:\n");
    ProjectileTrajectoryModule mod;
    mod.onInit();
    mod.enabled = true;
    mod.onEnable();

    FakeRenderEnv env;
    env.init({0.5f, 65.62f, 0.5f});

    testBowBlockHitAndStyles(mod, env);
    testEntityHitAndOnlyOnEntityHit(mod, env);
    testCrossbowMultishotFireworkAndRiptideNbt(mod, env);
    testConfigRoundtrip(mod);
    testServerBlocking(mod, env);

    mod.onDisable();

    if (g_failures > 0) {
        std::printf("FAILED (%d failures)\n", g_failures);
        return 1;
    }
    std::printf("ALL PASSED\n");
    return 0;
}
