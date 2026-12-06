// Host test for the Sodium module's render-thread glue
// (src/modules/performance/sodium.cpp).
//
// The culling math itself is covered by tests/sodium_cull_test.cpp. What is
// exercised here is everything around it: reading the actor box and the
// camera out of fake game memory, the rules that must never cull (module
// off, local player, unreadable state, a camera that is not the player's),
// the per-frame counters and the config round trip.
//
// The production .cpp is included so the internal detours can be driven
// directly, the same pattern tests/hitbox_patch_test.cpp uses.
//
// Build: g++ -std=c++20 -Wall -Wextra -O1 -I src -I include -I tests/fakepl
//        -I tests/fakejson -pthread tests/sodium_module_test.cpp -o /tmp/sodium_module_test
// Run:   /tmp/sodium_module_test

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "bedrocktools/events/EventBus.hpp"
#include "bedrocktools/memory/Signatures.hpp"
#include "bedrocktools/sdk/Offsets.hpp"
#include "bedrocktools/sdk/Types.hpp"

// Host stubs. Signatures only resolve while g_resolveHooks is set, so the
// module's normal "nothing resolved" path is the default.
namespace {
bool g_resolveHooks = false;
}

namespace bedrocktools::memory {
std::uintptr_t resolve(SignatureId id) {
    if (!g_resolveHooks) return 0;
    switch (id) {
        case SignatureId::ActorRenderDispatcherRender:
        case SignatureId::RenderLevel:
        case SignatureId::GetFov:
        case SignatureId::GetPerspective:
            return 0x10000u + static_cast<std::uintptr_t>(id);
        default:
            return 0;
    }
}
} // namespace bedrocktools::memory

namespace bedrocktools::events {
EventBus& bus() {
    static EventBus instance;
    return instance;
}
} // namespace bedrocktools::events

#include "modules/performance/sodium.cpp"

namespace {

namespace off = bedrocktools::sdk::offsets;

int g_failures = 0;

void check(bool condition, const char* message) {
    if (condition) {
        std::printf("  ok   %s\n", message);
    } else {
        std::printf("  FAIL %s\n", message);
        ++g_failures;
    }
}

// A zero-filled, 8-byte aligned block standing in for a game object.
class Blob {
public:
    explicit Blob(std::size_t bytes) : mWords(new std::uint64_t[(bytes + 7) / 8]()) {}
    void* data() { return mWords.get(); }

    template <class T>
    void set(std::size_t offset, const T& value) {
        std::memcpy(reinterpret_cast<char*>(mWords.get()) + offset, &value, sizeof(T));
    }

private:
    std::unique_ptr<std::uint64_t[]> mWords;
};

// An Actor with the fields the module reads: the state vector component
// (current/previous position), the AABB shape component, the rotation
// component, the category bits and the dimension pointer.
struct FakeActor {
    Blob actor{0x400};
    Blob stateVector{0x40};
    Blob shape{0x40};
    Blob rotation{0x20};

    FakeActor() {
        actor.set(off::Actor::mStateVectorComponent, stateVector.data());
        actor.set(off::Actor::mStateVectorComponent + off::BuiltInActorComponents::mAABBShapeComponent, shape.data());
        actor.set(off::Actor::mActorRotationComponent, rotation.data());
    }

    void setBox(float x, float y, float z) {
        const bedrocktools::sdk::AABB box{{x - 0.3f, y, z - 0.3f}, {x + 0.3f, y + 1.8f, z + 0.3f}};
        shape.set(off::AABBShapeComponent::mAABB, box);
    }

    void setRawBox(const bedrocktools::sdk::AABB& box) { shape.set(off::AABBShapeComponent::mAABB, box); }

    void setPosition(const bedrocktools::sdk::Vec3& current, const bedrocktools::sdk::Vec3& previous) {
        stateVector.set(off::StateVectorComponent::mPosition, current);
        stateVector.set(off::StateVectorComponent::mPreviousPosition, previous);
    }

    void setRotation(float pitch, float yaw) {
        const bedrocktools::sdk::Vec2 rotationValue{pitch, yaw};
        rotation.set(0, rotationValue);
    }

    void setCategories(std::uint32_t categories) { actor.set(off::Actor::mCategories, categories); }
    void setDimension(void* dimension) { actor.set(off::Actor::mDimension, dimension); }

    void* ptr() { return actor.data(); }
};

// LevelRenderer -> LevelRendererPlayer -> mCamPos, plus a Dimension whose
// BlockSource pointer is handed to the solid-block query.
struct FakeScene {
    Blob renderer{0x500};
    Blob playerRenderer{0x700};
    Blob dimension{0x100};
    Blob blockSource{0x40};

    FakeScene() {
        renderer.set(off::LevelRenderer::mLevelRendererPlayer, playerRenderer.data());
        dimension.set(off::Dimension::mBlockSource, blockSource.data());
        setCamera(0.0f, 64.0f, 0.0f);
    }

    void setCamera(float x, float y, float z) {
        const bedrocktools::sdk::Vec3 position{x, y, z};
        playerRenderer.set(off::LevelRendererPlayer::mCamPos, position);
        // Unless a test says otherwise the camera looks along +Z.
        setLookTarget(x, y, z + 1.0f);
    }

    void setLookTarget(float x, float y, float z) {
        const bedrocktools::sdk::Vec3 target{x, y, z};
        playerRenderer.set(off::LevelRendererPlayer::mCamTarget, target);
    }
};

int g_originalCalls = 0;
void* g_lastActor = nullptr;

void countingOriginal(void*, void*, void* actor, const void*, const void*, const void*, bool) {
    ++g_originalCalls;
    g_lastActor = actor;
}

// The two particle passes. The fakes record what the detour handed them.
int g_legacyCalls = 0;
void* g_legacyEngine = nullptr;
std::size_t g_legacyEntries = 0;
std::uint64_t g_legacyMarker = 0;
std::uint64_t g_legacyFirst = 0;

void fakeLegacyRender(void*, void* engine) {
    ++g_legacyCalls;
    g_legacyEngine = engine;
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    std::memcpy(&begin, engine, sizeof(begin));
    std::memcpy(&end, static_cast<const char*>(engine) + sodium::kLegacyHeaderEnd, sizeof(end));
    std::memcpy(&g_legacyMarker, static_cast<const char*>(engine) + 0x28, sizeof(g_legacyMarker));
    std::memcpy(&g_legacyFirst, reinterpret_cast<const void*>(begin), sizeof(g_legacyFirst));
    g_legacyEntries = static_cast<std::size_t>((end - begin) / sodium::kLegacyEntrySize);
}

int g_systemCalls = 0;
void* g_systemList = nullptr;
void* g_systemPool = nullptr;
std::size_t g_systemIndices = 0;
std::uint64_t g_systemFirst = 0;

void fakeSystemRender(void* list, void*, void*, const void*, void* pool) {
    ++g_systemCalls;
    g_systemList = list;
    g_systemPool = pool;
    std::uint64_t batch = 0;
    std::uint64_t owner = 0;
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    std::memcpy(&batch, static_cast<const char*>(list) + sodium::kSystemListBatch, sizeof(batch));
    if (!batch) return;
    std::memcpy(&owner, reinterpret_cast<const void*>(batch), sizeof(owner));
    if (!owner) return;
    std::memcpy(&begin, reinterpret_cast<const char*>(owner) + sodium::kSystemBatchBegin, sizeof(begin));
    std::memcpy(&end, reinterpret_cast<const char*>(owner) + sodium::kSystemBatchEnd, sizeof(end));
    std::memcpy(&g_systemFirst, reinterpret_cast<const void*>(begin), sizeof(g_systemFirst));
    g_systemIndices = static_cast<std::size_t>((end - begin) / sodium::kSystemIndexSize);
}

// The fake world: every voxel with zMin <= z < zMax is a solid block.
bool g_wallEnabled = true;
int g_wallZMin = 10;
int g_wallZMax = 11;

bool fakeIsSolid(void*, const bedrocktools::sdk::BlockPos& pos) {
    return g_wallEnabled && pos.z >= g_wallZMin && pos.z < g_wallZMax;
}

// Renders one actor through the dispatcher detour and reports whether the
// game would have drawn it.
bool renders(void* actor) {
    g_originalCalls = 0;
    g_lastActor = nullptr;
    dispatcherRenderDetour(nullptr, nullptr, actor, nullptr, nullptr, nullptr, false);
    return g_originalCalls == 1 && g_lastActor == actor;
}

nlohmann::json configWith(bool culling, bool frustum, int distance, bool players, bool occlusion) {
    nlohmann::json j;
    j["entityCulling"] = culling;
    j["entityCullingFrustum"] = frustum;
    j["entityCullingDistance"] = distance;
    j["entityCullingPlayers"] = players;
    j["occlusionCulling"] = occlusion;
    return j;
}

} // namespace

int main() {
    SodiumModule module;
    module.onInit();

    FakeScene scene;
    FakeActor player;
    player.setBox(0.0f, 64.0f, 0.0f);
    player.setPosition({0.0f, 64.0f, 0.0f}, {0.0f, 64.0f, 0.0f});
    player.setRotation(0.0f, 0.0f); // looking along +Z
    player.setCategories(off::ActorCategories::IsPlayer);
    player.setDimension(scene.dimension.data());

    {
        bedrocktools::events::LocalPlayerTickEvent event{
            reinterpret_cast<bedrocktools::sdk::Player*>(player.ptr())};
        bedrocktools::events::bus().publish(event);
    }
    renderLevelDetour(scene.renderer.data(), nullptr, nullptr);
    g_renderOriginal = &countingOriginal;

    auto makeActor = [](float x, float y, float z) {
        auto actor = std::make_unique<FakeActor>();
        actor->setBox(x, y, z);
        actor->setPosition({x, y, z}, {x, y, z});
        actor->setCategories(off::ActorCategories::IsMob);
        return actor;
    };
    auto ahead = makeActor(0.0f, 64.0f, 20.0f);
    auto behind = makeActor(0.0f, 64.0f, -30.0f);
    auto distant = makeActor(0.0f, 64.0f, 300.0f);
    auto otherPlayer = makeActor(0.0f, 64.0f, 300.0f);
    otherPlayer->setCategories(off::ActorCategories::IsPlayer);

    std::printf("module off\n");
    check(!module.enabled, "the module starts disabled");
    check(renders(behind->ptr()), "nothing is culled while the module is off");
    check(module.culledLastFrame() == 0, "no culled actors are reported while off");

    std::printf("frustum and distance\n");
    module.setMasterEnabled(true);
    check(module.enabled, "the module enables");
    check(!renders(behind->ptr()), "the camera's look target makes the frustum reliable from the first frame");
    check(getPerspectiveDetour(nullptr) == 0, "the perspective detour reports first person by default");
    check(renders(ahead->ptr()), "an actor straight ahead is drawn");
    check(!renders(behind->ptr()), "an actor behind the camera is skipped");
    check(renders(player.ptr()), "the local player is always drawn");
    check(!renders(distant->ptr()), "an actor beyond the distance limit is skipped");
    check(renders(otherPlayer->ptr()), "another player beyond the limit is drawn by default");

    renderLevelDetour(scene.renderer.data(), nullptr, nullptr);
    check(module.culledLastFrame() == 3, "the per-frame culled counter rolls over on the next frame");
    check(module.drawnLastFrame() == 4, "the per-frame drawn counter rolls over on the next frame");

    std::printf("fail-open rules\n");
    auto broken = makeActor(0.0f, 64.0f, -30.0f);
    broken->setRawBox({{NAN, 64.0f, -30.3f}, {0.3f, 65.8f, -29.7f}});
    check(renders(broken->ptr()), "an unreadable box is drawn");
    check(renders(nullptr), "a null actor is passed through");

    scene.setCamera(0.0f, 64.0f, 500.0f);
    check(renders(behind->ptr()), "a camera far from the player disables culling");
    scene.setCamera(0.0f, 64.0f, 0.0f);

    g_localPlayer.store(nullptr, std::memory_order_relaxed);
    check(renders(behind->ptr()), "without a local player nothing is culled");
    {
        bedrocktools::events::LocalPlayerTickEvent event{
            reinterpret_cast<bedrocktools::sdk::Player*>(player.ptr())};
        bedrocktools::events::bus().publish(event);
    }

    std::printf("actor render event bridge\n");
    {
        auto& bus = bedrocktools::events::bus();
        std::vector<bedrocktools::events::ActorRenderPhase> phases;
        void* observedActor = nullptr;
        void* observedContext = nullptr;
        auto subscription = bus.subscribe<bedrocktools::events::ActorRenderEvent>(
            [&](auto& event) {
                phases.push_back(event.phase);
                observedActor = event.actor;
                observedContext = event.renderContext;
            });
        int contextMarker = 0;
        // This actor was selected for culling earlier; move it into view so
        // the bridge test measures an actual draw.
        behind->setBox(0.0f, 64.0f, 0.0f);
        g_originalCalls = 0;
        g_lastActor = nullptr;
        g_renderOriginal = [](void*, void*, void* actor, const void*, const void*, const void*, bool) {
            ++g_originalCalls;
            g_lastActor = actor;
        };
        dispatcherRenderDetour(nullptr, &contextMarker, behind->ptr(), nullptr, nullptr, nullptr, false);
        check(phases.size() == 2 &&
                  phases[0] == bedrocktools::events::ActorRenderPhase::Before &&
                  phases[1] == bedrocktools::events::ActorRenderPhase::After,
              "the dispatcher publishes one balanced Before/After pair per drawn actor");
        check(g_originalCalls == 1 && g_lastActor == behind->ptr(),
              "the original renderer still runs exactly once between the events");
        check(observedActor == behind->ptr() && observedContext == &contextMarker,
              "the render event carries the dispatcher's actor and context");
        bus.unsubscribe(subscription);
        phases.clear();
        dispatcherRenderDetour(nullptr, &contextMarker, behind->ptr(), nullptr, nullptr, nullptr, false);
        check(phases.empty(), "unsubscribing removes the render callback");
        g_renderOriginal = &countingOriginal;
    }

    std::printf("toggles\n");
    module.loadConfig(configWith(true, false, 128, false, false));
    check(renders(behind->ptr()), "frustum culling can be switched off");
    module.loadConfig(configWith(true, true, 512, false, false));
    check(renders(distant->ptr()), "a large distance limit draws a distant actor");
    module.loadConfig(configWith(true, true, 128, true, false));
    check(!renders(otherPlayer->ptr()), "other players can be distance culled too");
    module.loadConfig(configWith(false, true, 128, false, false));
    check(renders(behind->ptr()), "the entity-culling master switch turns everything off");
    module.loadConfig(configWith(true, true, 128, false, false));

    std::printf("camera look target, perspective and field of view\n");
    // With a look target the camera's own direction wins, whatever the
    // player's rotation and the perspective say.
    scene.setLookTarget(0.0f, 64.0f, -1.0f); // the camera looks back along -Z
    check(!renders(ahead->ptr()), "the camera's look target decides the view direction");
    check(renders(behind->ptr()), "what the camera looks at is drawn");
    // A look target on the camera itself has no direction: the module falls
    // back to the player's rotation, and waits for the perspective.
    scene.setLookTarget(0.0f, 64.0f, 0.0f);
    g_perspectiveKnown.store(false, std::memory_order_relaxed);
    check(renders(behind->ptr()), "without a look direction the frustum waits for the perspective");
    g_getPerspectiveOriginal = [](void*) { return 2; }; // third person front
    check(getPerspectiveDetour(nullptr) == 2, "the perspective detour reports the game's value");
    check(!renders(ahead->ptr()), "the third-person-front view looks the other way");
    check(renders(behind->ptr()), "the actor behind the player is in view from the front");
    g_getPerspectiveOriginal = [](void*) { return 0; };
    check(getPerspectiveDetour(nullptr) == 0, "the perspective detour returns the game's value");
    scene.setLookTarget(0.0f, 64.0f, 1.0f);
    check(getFovDetour(nullptr, 0.0f, true) == 70.0f, "the FOV detour falls back to 70 without an original");
    g_getFovOriginal = [](void*, float, bool) { return 110.0f; };
    check(getFovDetour(nullptr, 0.0f, true) == 110.0f, "the FOV detour returns the game's value");
    check(renders(ahead->ptr()), "an actor ahead is still drawn with the widest FOV");
    g_getFovOriginal = [](void*, float, bool applyEffects) { return applyEffects ? 90.0f : 60.0f; };
    check(getFovDetour(nullptr, 0.0f, false) == 60.0f && g_fovDegrees.load(std::memory_order_relaxed) == 60.0f &&
              g_fovKnown.load(std::memory_order_relaxed),
          "the per-frame call without effects also teaches the module the field of view");
    g_getFovOriginal = [](void*, float, bool) { return NAN; };
    check(getFovDetour(nullptr, 0.0f, false) != getFovDetour(nullptr, 0.0f, false) &&
              g_fovDegrees.load(std::memory_order_relaxed) == 60.0f,
          "a field of view that is not a number is ignored");
    g_getFovOriginal = [](void*, float, bool) { return 110.0f; };

    std::printf("occlusion\n");
    g_wallEnabled = true;
    check(renders(ahead->ptr()), "occlusion is off by default");
    g_isSolidBlockingBlock = &fakeIsSolid;
    module.loadConfig(configWith(true, true, 128, false, true));
    check(!renders(ahead->ptr()), "an actor behind a solid wall is skipped");
    g_wallEnabled = false;
    check(renders(ahead->ptr()), "the same actor is drawn when the wall is not solid");
    g_wallEnabled = true;
    module.loadConfig(configWith(true, true, 128, false, false));

    std::printf("entity budget\n");
    auto mid = makeActor(0.0f, 64.0f, 100.0f);
    auto close = makeActor(0.0f, 64.0f, 10.0f);
    nlohmann::json budgetConfig = configWith(true, true, 512, false, false);
    budgetConfig["entityCullingBudget"] = 2;
    module.loadConfig(budgetConfig);
    renderLevelDetour(scene.renderer.data(), nullptr, nullptr);
    check(renders(ahead->ptr()), "the first actor of a frame is drawn");
    check(renders(close->ptr()), "the second actor of a frame is drawn");
    check(!renders(mid->ptr()), "an actor beyond 24 blocks is skipped once the frame spent its budget");
    check(renders(close->ptr()), "an actor within 24 blocks is still drawn over budget");
    check(renders(player.ptr()), "the local player is still drawn over budget");
    renderLevelDetour(scene.renderer.data(), nullptr, nullptr);
    check(renders(mid->ptr()), "the budget starts over on the next frame");
    budgetConfig["entityCullingBudget"] = 0;
    module.loadConfig(budgetConfig);
    check(renders(mid->ptr()), "a budget of 0 means no limit");

    std::printf("frame bookkeeping\n");
    budgetConfig["entityCullingBudget"] = 1;
    module.loadConfig(budgetConfig);
    renderLevelDetour(scene.renderer.data(), nullptr, nullptr);
    check(renders(mid->ptr()), "a new frame lets the first actor through");
    check(!renders(distant->ptr()), "the budget culls the next distant actor of the frame");
    g_lastRollMillis.store(0, std::memory_order_relaxed); // as if the render hook never ran
    module.onFrame();
    check(renders(distant->ptr()), "the frame event starts a new frame when the render hook did not");
    budgetConfig["entityCullingBudget"] = 0;
    module.loadConfig(budgetConfig);

    std::printf("adaptive quality\n");
    module.loadConfig(configWith(true, true, 512, false, false));
    check(renders(mid->ptr()), "without a limit an actor 100 blocks away is drawn");
    g_autoDistanceCap.store(40.0f, std::memory_order_relaxed);
    check(!renders(mid->ptr()), "the adaptive distance cap culls it");
    check(renders(close->ptr()), "the adaptive distance cap keeps a close actor");
    g_autoDistanceCap.store(0.0f, std::memory_order_relaxed);
    g_autoBudget.store(1, std::memory_order_relaxed);
    renderLevelDetour(scene.renderer.data(), nullptr, nullptr);
    check(renders(close->ptr()), "the adaptive budget lets the first actor through");
    check(!renders(mid->ptr()), "the adaptive budget culls the next distant actor");
    g_autoBudget.store(0, std::memory_order_relaxed);
    nlohmann::json autoConfig = configWith(true, true, 512, false, false);
    autoConfig["autoPerformance"] = true;
    module.loadConfig(autoConfig);
    check(g_autoActive.load(std::memory_order_relaxed), "auto performance arms itself when switched on");
    g_autoDistanceCap.store(40.0f, std::memory_order_relaxed);
    autoConfig["autoPerformance"] = false;
    module.loadConfig(autoConfig);
    check(!g_autoActive.load(std::memory_order_relaxed) && g_autoDistanceCap.load(std::memory_order_relaxed) == 0.0f &&
              g_autoBudget.load(std::memory_order_relaxed) == 0,
          "switching auto performance off clears the limits");

    std::printf("frame cap\n");
    module.loadConfig(configWith(true, true, 128, false, false));
    module.onFrame();
    nlohmann::json capConfig = configWith(true, true, 128, false, false);
    capConfig["fpsCap"] = 60;
    module.loadConfig(capConfig);
    check(g_fpsCap.load(std::memory_order_relaxed) == 60, "the cap is published to the frame event");
    const auto capStart = std::chrono::steady_clock::now();
    module.onFrame();
    const double capWaited = std::chrono::duration<double>(std::chrono::steady_clock::now() - capStart).count();
    check(capWaited >= 0.008, "a frame that arrives early waits for the cap");
    check(capWaited < 0.5, "the wait is bounded by one frame");
    const auto onTimeStart = std::chrono::steady_clock::now();
    module.onFrame();
    const double onTimeWaited = std::chrono::duration<double>(std::chrono::steady_clock::now() - onTimeStart).count();
    check(onTimeWaited < 0.012, "a frame that arrives on time is not delayed");
    capConfig["fpsCap"] = 0;
    module.loadConfig(capConfig);
    check(g_fpsCap.load(std::memory_order_relaxed) == 0, "a cap of 0 is published as no cap");

    std::printf("particles\n");
    {
        // The legacy engine: a header whose begin/end span 0x38-byte entries,
        // each starting with the particle pointer.
        constexpr std::size_t kEntries = 64;
        Blob engine{0x40};
        Blob entries{kEntries * sodium::kLegacyEntrySize};
        for (std::size_t i = 0; i < kEntries; ++i) {
            const std::uint64_t particle = 0x200000 + i * 0x40;
            entries.set(i * sodium::kLegacyEntrySize, particle);
        }
        const std::uint64_t begin = reinterpret_cast<std::uint64_t>(entries.data());
        const std::uint64_t end = begin + kEntries * sodium::kLegacyEntrySize;
        engine.set(sodium::kLegacyHeaderBegin, begin);
        engine.set(sodium::kLegacyHeaderEnd, end);
        engine.set(0x28, std::uint64_t{0xABCD});

        g_legacyCalls = 0;
        g_legacyEngine = nullptr;
        g_legacyEntries = 0;
        g_legacyMarker = 0;
        g_particleEngineRenderOriginal = &fakeLegacyRender;
        g_particleDensity.store(100, std::memory_order_relaxed);
        particleEngineRenderDetour(nullptr, engine.data());
        check(g_legacyCalls == 1 && g_legacyEngine == engine.data() && g_legacyEntries == kEntries,
              "at full density the engine draws its own list");

        g_legacyCalls = 0;
        g_particleDensity.store(50, std::memory_order_relaxed);
        particleEngineRenderDetour(nullptr, engine.data());
        check(g_legacyCalls == 1 && g_legacyEngine != engine.data() && g_legacyEntries > 10 && g_legacyEntries < 54,
              "at half density the engine draws a copy holding about half of the entries");
        check(g_legacyMarker == 0xABCD, "the rest of the engine header is passed on unchanged");
        const std::size_t firstRun = g_legacyEntries;
        const std::uint64_t firstParticle = g_legacyFirst;
        particleEngineRenderDetour(nullptr, engine.data());
        check(g_legacyEntries == firstRun && g_legacyFirst == firstParticle,
              "the same particles are drawn on the next frame");

        g_legacyCalls = 0;
        g_particleDensity.store(0, std::memory_order_relaxed);
        particleEngineRenderDetour(nullptr, engine.data());
        check(g_legacyCalls == 0, "at zero density nothing is drawn");

        // A list that does not have the expected shape is drawn in full.
        engine.set(sodium::kLegacyHeaderEnd, end - 8);
        g_legacyCalls = 0;
        g_particleDensity.store(50, std::memory_order_relaxed);
        particleEngineRenderDetour(nullptr, engine.data());
        check(g_legacyCalls == 1 && g_legacyEngine == engine.data(), "a list of the wrong shape is drawn in full");
        engine.set(sodium::kLegacyHeaderEnd, begin);
        g_legacyCalls = 0;
        particleEngineRenderDetour(nullptr, engine.data());
        check(g_legacyCalls == 1 && g_legacyEngine == engine.data(), "an empty list is drawn in full");
        g_particleDensity.store(100, std::memory_order_relaxed);
    }
    {
        // The particle system: list+0x10 -> batch, batch+0x00 -> owner,
        // owner+0x18/+0x20 = begin/end of the pool indices.
        constexpr std::size_t kIndices = 64;
        Blob list{0x30};
        Blob batch{0x30};
        Blob owner{0x30};
        Blob indices{kIndices * sizeof(std::uint64_t)};
        for (std::size_t i = 0; i < kIndices; ++i) {
            indices.set(i * sizeof(std::uint64_t), std::uint64_t{1000 + i});
        }
        const std::uint64_t begin = reinterpret_cast<std::uint64_t>(indices.data());
        const std::uint64_t end = begin + kIndices * sizeof(std::uint64_t);
        owner.set(sodium::kSystemBatchBegin, begin);
        owner.set(sodium::kSystemBatchEnd, end);
        batch.set(sodium::kSystemBatchOwner, reinterpret_cast<std::uint64_t>(owner.data()));
        list.set(sodium::kSystemListBatch, reinterpret_cast<std::uint64_t>(batch.data()));

        g_systemCalls = 0;
        g_systemList = nullptr;
        g_systemIndices = 0;
        g_systemFirst = 0;
        g_systemPool = nullptr;
        g_particleSystemRenderOriginal = &fakeSystemRender;
        g_particleDensity.store(100, std::memory_order_relaxed);
        particleSystemRenderDetour(list.data(), nullptr, nullptr, nullptr, reinterpret_cast<void*>(0x5000));
        check(g_systemCalls == 1 && g_systemList == list.data() && g_systemIndices == kIndices &&
                  g_systemPool == reinterpret_cast<void*>(0x5000),
              "at full density the particle system draws its own list");

        g_systemCalls = 0;
        g_particleDensity.store(25, std::memory_order_relaxed);
        particleSystemRenderDetour(list.data(), nullptr, nullptr, nullptr, reinterpret_cast<void*>(0x5000));
        check(g_systemCalls == 1 && g_systemList != list.data() && g_systemIndices > 5 && g_systemIndices < 40,
              "at quarter density the particle system draws a copy holding about a quarter of the indices");
        check(g_systemFirst == 1000, "the index the pass reads first is still there");

        g_systemCalls = 0;
        g_particleDensity.store(0, std::memory_order_relaxed);
        particleSystemRenderDetour(list.data(), nullptr, nullptr, nullptr, reinterpret_cast<void*>(0x5000));
        check(g_systemCalls == 0, "at zero density nothing is drawn");

        list.set(sodium::kSystemListBatch, std::uint64_t{0});
        g_systemCalls = 0;
        g_particleDensity.store(25, std::memory_order_relaxed);
        particleSystemRenderDetour(list.data(), nullptr, nullptr, nullptr, reinterpret_cast<void*>(0x5000));
        check(g_systemCalls == 1 && g_systemList == list.data(), "a list without a batch is drawn in full");
        list.set(sodium::kSystemListBatch, reinterpret_cast<std::uint64_t>(batch.data()));
        g_particleDensity.store(100, std::memory_order_relaxed);
    }
    {
        nlohmann::json density = configWith(true, true, 128, false, false);
        density["particleDensity"] = 40;
        module.loadConfig(density);
        check(g_particleDensity.load(std::memory_order_relaxed) == 40, "the density is published");
        module.setMasterEnabled(false);
        check(g_particleDensity.load(std::memory_order_relaxed) == 100, "a disabled module draws every particle");
        module.setMasterEnabled(true);
    }

    std::printf("config\n");
    nlohmann::json full = configWith(true, false, 64, true, true);
    full["entityCullingBudget"] = 80;
    full["autoPerformance"] = true;
    full["autoFpsThreshold"] = 50;
    full["fpsCap"] = 45;
    full["particleDensity"] = 40;
    module.loadConfig(full);
    nlohmann::json saved;
    module.saveConfig(saved);
    check(saved.contains("entityCulling") && saved.contains("entityCullingFrustum") &&
              saved.contains("entityCullingDistance") && saved.contains("entityCullingPlayers") &&
              saved.contains("occlusionCulling") && saved.contains("disableVSync") &&
              saved.contains("entityCullingBudget") && saved.contains("autoPerformance") &&
              saved.contains("autoFpsThreshold") && saved.contains("fpsCap") &&
              saved.contains("particleDensity"),
          "every menu setting is saved");
    SodiumModule restored;
    restored.loadConfig(saved);
    check(restored.entityCulling && !restored.entityCullingFrustum && restored.entityCullingDistance == 64 &&
              restored.entityCullingPlayers && restored.occlusionCulling && !restored.disableVSync &&
              restored.entityCullingBudget == 80 && restored.autoPerformance &&
              restored.autoFpsThreshold == 50 && restored.fpsCap == 45 && restored.particleDensity == 40,
          "a saved config restores the same settings");
    nlohmann::json nonsense;
    nonsense["entityCullingDistance"] = 100000;
    nonsense["entityCullingBudget"] = 100000;
    nonsense["autoFpsThreshold"] = 1;
    nonsense["fpsCap"] = 100000;
    nonsense["particleDensity"] = 100000;
    restored.loadConfig(nonsense);
    check(restored.entityCullingDistance == 512, "an out-of-range distance is clamped");
    check(restored.entityCullingBudget == 512 && restored.autoFpsThreshold == 10 && restored.fpsCap == 240 &&
              restored.particleDensity == 100,
          "an out-of-range budget, threshold, cap and density are clamped");

    std::printf("lifecycle\n");
    module.onFrame();
    module.disableVSync = true;
    module.onFrame();
    module.setMasterEnabled(false);
    check(!module.enabled, "the module disables");
    check(renders(behind->ptr()), "nothing is culled again after disabling");

    g_resolveHooks = true;
    SodiumModule hooked;
    hooked.onInit();
    g_resolveHooks = false;
    check(g_renderOriginal == nullptr && g_renderLevelOriginal == nullptr,
          "installing hooks hands the module a null trampoline on the host fake");
    g_renderOriginal = &countingOriginal;

    std::printf("\n%s\n", g_failures == 0 ? "all sodium module checks passed" : "sodium module checks FAILED");
    return g_failures == 0 ? 0 : 1;
}
