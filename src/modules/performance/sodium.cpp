#include "sodium.hpp"
#include "sodium_cull.hpp"
#include "sodium_particles.hpp"

#include "core/memory/Hooks.hpp"
#include <bedrocktools/events/ActorRenderEvent.hpp>
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/Types.hpp>
#include <bedrocktools/sdk/client/ClientInstance.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <thread>
#include <vector>

// Diagnostics for logcat. They are compiled out on the host, where the
// module's tests run.
#if defined(__ANDROID__)
#include <android/log.h>
#define SODIUM_LOG(...) __android_log_print(ANDROID_LOG_INFO, "Sodium", __VA_ARGS__)
#else
// Host builds (the module's unit tests) only need the arguments to count as
// used, so they are named in an unevaluated expression.
#define SODIUM_LOG(...) ((void)sizeof((__VA_ARGS__, 0)))
#endif

// The culling itself lives in sodium_cull.hpp, the frame pacing and adaptive
// quality in sodium_adaptive.hpp and the particle thinning in
// sodium_particles.hpp (all pure, host-tested). This file only reads the game
// state the hook needs, installs the hooks and feeds the frame event into the
// controller.

namespace {

namespace off = bedrocktools::sdk::offsets;
using bedrocktools::sdk::AABB;
using bedrocktools::sdk::BlockPos;
using bedrocktools::sdk::Vec2;
using bedrocktools::sdk::Vec3;
namespace mem = bedrocktools::memory;

// ActorRenderDispatcher::render(dispatcher, renderContext, actor, origin,
// renderOffset, extra, flag). The resolved address is the function body every
// overload of render() ends up in: the world's entity pass calls the
// four-argument overload, which calls this function directly, while the
// player, skull and book renderers go through a five-argument thunk that
// branches into it. It returns void, so skipping an actor is an early return.
using DispatcherRenderFn = void (*)(void*, void*, void*, const void*, const void*, const void*, bool);
using RenderLevelFn = void (*)(void*, void*, void*);
using GetFovFn = float (*)(void*, float, bool);
using GetPerspectiveFn = int (*)(void*);
using ActorIsPlayerFn = bool (*)(void*);
using IsSolidBlockingBlockFn = bool (*)(void*, const BlockPos&);
// ParticleEngine::render(renderContext, engine): draws every entry of the
// engine's particle list. Returns void and only reads the list.
using ParticleEngineRenderFn = void (*)(void*, void*);
// The particle system's inner render pass(list, levelRenderer, context,
// cameraPosition, particlePool): draws every index of the batch's index list.
using ParticleSystemRenderFn = void (*)(void*, void*, void*, const void*, void*);

DispatcherRenderFn g_renderOriginal = nullptr;
RenderLevelFn g_renderLevelOriginal = nullptr;
GetFovFn g_getFovOriginal = nullptr;
GetPerspectiveFn g_getPerspectiveOriginal = nullptr;
ActorIsPlayerFn g_actorIsPlayer = nullptr;
IsSolidBlockingBlockFn g_isSolidBlockingBlock = nullptr;
ParticleEngineRenderFn g_particleEngineRenderOriginal = nullptr;
ParticleSystemRenderFn g_particleSystemRenderOriginal = nullptr;

// Voxel lookups the occlusion test may spend per rendered frame.
constexpr int kRayBudgetPerFrame = 4096;
// A camera farther than this from the local player's box is not the player's
// view (spectator target, portal transition, cinematic); culling is skipped.
constexpr float kCameraPlayerSlack = 32.0f;

// --- Settings snapshot read by the render-thread hook ----------------------
std::atomic<bool> g_cullingActive{false};
std::atomic<bool> g_frustum{true};
std::atomic<bool> g_distance{true};
std::atomic<bool> g_occlusion{false};
std::atomic<bool> g_cullPlayers{false};
std::atomic<float> g_maxDistance{128.0f};
std::atomic<int> g_entityBudget{0};
// Adaptive quality, written once a second by the frame-rate window. A
// distance cap of 0 means "the player's own limit".
std::atomic<bool> g_autoActive{false};
std::atomic<float> g_autoDistanceCap{0.0f};
std::atomic<int> g_autoBudget{0};
std::atomic<int> g_fpsCap{0};
std::atomic<int> g_particleDensity{100};

// --- Game state observed through passive hooks -----------------------------
std::atomic<void*> g_localPlayer{nullptr};
std::atomic<void*> g_levelRenderer{nullptr};
std::atomic<int> g_perspective{0};
std::atomic<bool> g_perspectiveKnown{false};
std::atomic<float> g_fovDegrees{0.0f};
std::atomic<bool> g_fovKnown{false};

// --- Frame bookkeeping -----------------------------------------------------
std::atomic<std::uint64_t> g_frameId{0};
std::atomic<std::uint32_t> g_culledThisFrame{0};
std::atomic<std::uint32_t> g_drawnThisFrame{0};
std::atomic<std::uint32_t> g_culledLastFrame{0};
std::atomic<std::uint32_t> g_drawnLastFrame{0};
// When the counters last rolled over, and when logcat was last told how the
// module is doing (steady clock milliseconds).
std::atomic<std::uint64_t> g_lastRollMillis{0};
std::atomic<std::uint64_t> g_lastLogMillis{0};

bool isValidPtr(const void* pointer) {
    return reinterpret_cast<std::uintptr_t>(pointer) >= 0x1000;
}

template <class T>
bool readField(const void* object, std::size_t offset, T& out) {
    if (!isValidPtr(object)) return false;
    std::memcpy(&out, reinterpret_cast<const void*>(reinterpret_cast<std::uintptr_t>(object) + offset), sizeof(T));
    return true;
}

sodium::Settings currentSettings() {
    sodium::Settings settings;
    settings.frustum = g_frustum.load(std::memory_order_relaxed);
    settings.distance = g_distance.load(std::memory_order_relaxed);
    settings.occlusion = g_occlusion.load(std::memory_order_relaxed);
    settings.cullPlayers = g_cullPlayers.load(std::memory_order_relaxed);
    settings.maxDistance = g_maxDistance.load(std::memory_order_relaxed);
    const float autoCap = g_autoDistanceCap.load(std::memory_order_relaxed);
    if (autoCap > 0.0f) settings.maxDistance = std::min(settings.maxDistance, autoCap);
    return settings;
}

// --- Actor box -------------------------------------------------------------
struct ActorBox {
    sodium::Box box;
    float motion = 0.0f; // per-tick displacement in blocks
    bool valid = false;
};

// Reads the collision box and the distance the actor moved during the last
// tick. The mesh is drawn somewhere between the previous and the current
// position, so the culling box grows by that displacement.
ActorBox readActorBox(const void* actor) {
    ActorBox result;
    if (!isValidPtr(actor)) return result;

    void* stateVector = nullptr;
    if (!readField(actor, off::Actor::mStateVectorComponent, stateVector) || !isValidPtr(stateVector)) return result;
    void* shape = nullptr;
    if (!readField(actor, off::Actor::mStateVectorComponent + off::BuiltInActorComponents::mAABBShapeComponent, shape) ||
        !isValidPtr(shape)) {
        return result;
    }

    AABB aabb{};
    if (!readField(shape, off::AABBShapeComponent::mAABB, aabb)) return result;
    result.box.min = sodium::Vec3{aabb.min.x, aabb.min.y, aabb.min.z};
    result.box.max = sodium::Vec3{aabb.max.x, aabb.max.y, aabb.max.z};
    if (!sodium::validBox(result.box)) return result;

    Vec3 current{};
    Vec3 previous{};
    if (!readField(stateVector, off::StateVectorComponent::mPosition, current) ||
        !readField(stateVector, off::StateVectorComponent::mPreviousPosition, previous)) {
        return result;
    }
    const float motion = std::sqrt((current.x - previous.x) * (current.x - previous.x) +
                                   (current.y - previous.y) * (current.y - previous.y) +
                                   (current.z - previous.z) * (current.z - previous.z));
    if (!std::isfinite(motion)) return result;

    result.motion = motion;
    result.valid = true;
    return result;
}

bool isPlayerActor(const void* actor) {
    if (g_actorIsPlayer) return g_actorIsPlayer(const_cast<void*>(actor));
    std::uint32_t categories = 0;
    if (!readField(actor, off::Actor::mCategories, categories)) return false;
    return (categories & off::ActorCategories::IsPlayer) != 0;
}

// --- Camera ----------------------------------------------------------------
struct CameraState {
    sodium::Camera camera;
    bool valid = false;
    // False while the view direction is only a guess: the camera's look
    // target could not be read and the camera perspective has never been
    // observed (a third-person-front camera looks the opposite way), so the
    // frustum test is skipped rather than trusted.
    bool frustumReliable = false;
};

// Camera position and view direction: LevelRenderer::mLevelRendererPlayer ->
// mCamPos and mCamTarget, the two fields LevelRenderer::renderLevel itself
// turns into the view vector. That direction is right in every perspective.
// Without a usable look target the local player's rotation is used instead
// (reversed in the third-person-front view). Field of view: whatever
// Options/GetFov last reported, widened by safety margins in
// sodium::frustumHalfAngles.
bool resolveCamera(CameraState& out, void* localPlayer) {
    if (!isValidPtr(localPlayer)) return false;

    void* renderer = g_levelRenderer.load(std::memory_order_relaxed);
    if (!isValidPtr(renderer)) {
        // The render hook has not run (or could not be installed): ask the
        // runtime for the ClientInstance once and keep it.
        static std::atomic<bedrocktools::sdk::ClientInstance*> cachedClient{nullptr};
        auto* client = cachedClient.load(std::memory_order_relaxed);
        if (!isValidPtr(client)) {
            client = bedrocktools::sdk::ClientInstance::current();
            cachedClient.store(client, std::memory_order_relaxed);
        }
        if (!isValidPtr(client)) return false;
        renderer = client->levelRenderer();
    }
    if (!isValidPtr(renderer)) return false;

    void* playerRenderer = nullptr;
    if (!readField(renderer, off::LevelRenderer::mLevelRendererPlayer, playerRenderer) || !isValidPtr(playerRenderer)) {
        return false;
    }
    Vec3 cameraPosition{};
    if (!readField(playerRenderer, off::LevelRendererPlayer::mCamPos, cameraPosition)) return false;
    const sodium::Vec3 eye{cameraPosition.x, cameraPosition.y, cameraPosition.z};
    if (!sodium::isFinite(eye)) return false;

    sodium::Vec3 forward{};
    bool haveForward = false;
    Vec3 cameraTarget{};
    if (readField(playerRenderer, off::LevelRendererPlayer::mCamTarget, cameraTarget)) {
        const sodium::Vec3 target{cameraTarget.x, cameraTarget.y, cameraTarget.z};
        haveForward = sodium::viewDirection(eye, target, forward);
    }
    if (haveForward) {
        out.frustumReliable = true;
    } else {
        void* rotation = nullptr;
        if (!readField(localPlayer, off::Actor::mActorRotationComponent, rotation) || !isValidPtr(rotation)) return false;
        Vec2 rotationValue{};
        if (!readField(rotation, 0, rotationValue)) return false;
        if (!std::isfinite(rotationValue.x) || !std::isfinite(rotationValue.y)) return false;

        const bool perspectiveKnown = g_perspectiveKnown.load(std::memory_order_relaxed);
        const int perspective = perspectiveKnown ? g_perspective.load(std::memory_order_relaxed) : 0;
        const sodium::Vec3 look = sodium::lookDirection(rotationValue.y, rotationValue.x);
        forward = sodium::perspectiveForward(look, perspective);
        out.frustumReliable = perspectiveKnown;
    }

    out.camera.position = eye;
    out.camera.forward = forward;
    const float fov = g_fovKnown.load(std::memory_order_relaxed) ? g_fovDegrees.load(std::memory_order_relaxed)
                                                                 : sodium::kUnknownFovDegrees;
    sodium::frustumHalfAngles(fov, out.camera.verticalHalfFov, out.camera.horizontalHalfFov);

    // The view vector is only the camera's when the camera sits on the
    // player. Anything else (a spectated actor, a transition) is left alone.
    const ActorBox local = readActorBox(localPlayer);
    if (local.valid &&
        sodium::pointBoxDistance(eye, sodium::expandBox(local.box, 8.0f)) > kCameraPlayerSlack) {
        return false;
    }

    out.valid = true;
    return true;
}

// --- World -----------------------------------------------------------------
bool isSolidBlocking(const void* context, int x, int y, int z) {
    const BlockPos pos{x, y, z};
    return g_isSolidBlockingBlock(const_cast<void*>(context), pos);
}

sodium::World worldFor(const void* localPlayer) {
    sodium::World world;
    if (!g_isSolidBlockingBlock || !isValidPtr(localPlayer)) return world;
    void* dimension = nullptr;
    if (!readField(localPlayer, off::Actor::mDimension, dimension) || !isValidPtr(dimension)) return world;
    void* source = nullptr;
    if (!readField(dimension, off::Dimension::mBlockSource, source) || !isValidPtr(source)) return world;
    world.context = source;
    world.isSolid = &isSolidBlocking;
    return world;
}

// --- Occlusion budget ------------------------------------------------------
// Per-thread so two render threads can never corrupt each other. It is
// refilled once per frame (the LevelRenderer hook bumps the frame id) and
// also on a timer, so a missing render hook cannot starve it for good.
sodium::RayBudget& frameBudget() {
    static thread_local sodium::RayBudget budget{};
    static thread_local std::uint64_t budgetFrame = 0;
    static thread_local std::chrono::steady_clock::time_point budgetTime{};
    const auto now = std::chrono::steady_clock::now();
    const std::uint64_t frame = g_frameId.load(std::memory_order_relaxed);
    if (frame != budgetFrame || now - budgetTime > std::chrono::milliseconds(50)) {
        budgetFrame = frame;
        budgetTime = now;
        budget.remaining = kRayBudgetPerFrame;
    }
    return budget;
}

bool shouldSkipActor(void* actor) {
    if (!isValidPtr(actor)) return false;
    void* localPlayer = g_localPlayer.load(std::memory_order_relaxed);
    if (actor == localPlayer) return false;

    const ActorBox box = readActorBox(actor);
    if (!box.valid) return false;

    CameraState camera;
    if (!resolveCamera(camera, localPlayer)) return false;

    sodium::Settings settings = currentSettings();
    if (!camera.frustumReliable) settings.frustum = false;

    // Entity budget: once this frame spent its allowance, only what is close
    // to the camera is still drawn.
    const int budget = std::max(g_entityBudget.load(std::memory_order_relaxed),
                                g_autoBudget.load(std::memory_order_relaxed));
    if (budget > 0 && g_drawnThisFrame.load(std::memory_order_relaxed) >= static_cast<std::uint32_t>(budget)) {
        settings.distance = true;
        settings.maxDistance = std::min(settings.maxDistance, sodium::kBudgetDistance);
    }
    const sodium::World world = settings.occlusion ? worldFor(localPlayer) : sodium::World{};

    const sodium::Decision decision =
        sodium::decide(camera.camera, settings, world, box.box, box.motion,
                       /*isLocalPlayer=*/false, isPlayerActor(actor), frameBudget());
    return decision != sodium::Decision::Draw;
}

// --- Particles -------------------------------------------------------------
// Both particle passes are handed a list of what to draw and only read it, so
// the module draws a share of the particles by calling the original with a
// copy of the list header that points at a copy of the entries it keeps (see
// sodium_particles.hpp). Game memory is never written and a list that does not
// have the expected shape is drawn in full.
void particleEngineRenderDetour(void* renderContext, void* engine) {
    if (!g_particleEngineRenderOriginal) return;
    const int density = g_particleDensity.load(std::memory_order_relaxed);
    if (density >= 100) {
        g_particleEngineRenderOriginal(renderContext, engine);
        return;
    }
    if (density <= 0) return; // nothing to draw

    std::uintptr_t begin = 0;
    std::uintptr_t end = 0;
    if (!readField(engine, sodium::kLegacyHeaderBegin, begin) || !readField(engine, sodium::kLegacyHeaderEnd, end) ||
        end < begin || (end - begin) / sodium::kLegacyEntrySize > sodium::kMaxParticles) {
        g_particleEngineRenderOriginal(renderContext, engine);
        return;
    }
    const std::size_t count = (end - begin) / sodium::kLegacyEntrySize;
    static thread_local std::vector<std::uint8_t> entries;
    entries.resize(count * sodium::kLegacyEntrySize);
    const sodium::Selection selection =
        sodium::selectLegacyParticles(reinterpret_cast<const void*>(begin), reinterpret_cast<const void*>(end),
                                      density, entries.data());
    if (!selection.usable) {
        g_particleEngineRenderOriginal(renderContext, engine);
        return;
    }

    std::uint64_t header[sodium::kLegacyHeaderSize / sizeof(std::uint64_t)];
    std::memcpy(header, engine, sizeof(header));
    header[sodium::kLegacyHeaderBegin / sizeof(std::uint64_t)] = reinterpret_cast<std::uint64_t>(entries.data());
    header[sodium::kLegacyHeaderEnd / sizeof(std::uint64_t)] =
        reinterpret_cast<std::uint64_t>(entries.data() + selection.kept * sodium::kLegacyEntrySize);
    g_particleEngineRenderOriginal(renderContext, header);
}

void particleSystemRenderDetour(void* list, void* levelRenderer, void* context, const void* camera, void* pool) {
    if (!g_particleSystemRenderOriginal) return;
    const int density = g_particleDensity.load(std::memory_order_relaxed);
    if (density >= 100) {
        g_particleSystemRenderOriginal(list, levelRenderer, context, camera, pool);
        return;
    }
    if (density <= 0) return; // nothing to draw

    // list+0x10 -> batch, batch+0x00 -> owner, owner+0x18/+0x20 = begin/end.
    constexpr std::size_t kWords = sodium::kSystemHeaderSize / sizeof(std::uint64_t);
    std::uint64_t listCopy[kWords];
    std::uint64_t batchCopy[kWords];
    std::uint64_t ownerCopy[kWords];
    if (!isValidPtr(list)) {
        g_particleSystemRenderOriginal(list, levelRenderer, context, camera, pool);
        return;
    }
    std::memcpy(listCopy, list, sizeof(listCopy));
    const auto batch = static_cast<std::uintptr_t>(listCopy[sodium::kSystemListBatch / sizeof(std::uint64_t)]);
    if (!isValidPtr(reinterpret_cast<const void*>(batch))) {
        g_particleSystemRenderOriginal(list, levelRenderer, context, camera, pool);
        return;
    }
    std::memcpy(batchCopy, reinterpret_cast<const void*>(batch), sizeof(batchCopy));
    const auto owner = static_cast<std::uintptr_t>(batchCopy[sodium::kSystemBatchOwner / sizeof(std::uint64_t)]);
    if (!isValidPtr(reinterpret_cast<const void*>(owner))) {
        g_particleSystemRenderOriginal(list, levelRenderer, context, camera, pool);
        return;
    }
    std::memcpy(ownerCopy, reinterpret_cast<const void*>(owner), sizeof(ownerCopy));
    const auto begin = static_cast<std::uintptr_t>(ownerCopy[sodium::kSystemBatchBegin / sizeof(std::uint64_t)]);
    const auto end = static_cast<std::uintptr_t>(ownerCopy[sodium::kSystemBatchEnd / sizeof(std::uint64_t)]);
    if (end < begin || (end - begin) / sodium::kSystemIndexSize > sodium::kMaxParticles) {
        g_particleSystemRenderOriginal(list, levelRenderer, context, camera, pool);
        return;
    }
    const std::size_t count = (end - begin) / sodium::kSystemIndexSize;
    static thread_local std::vector<std::uint64_t> indices;
    indices.resize(count);
    const sodium::Selection selection = sodium::selectSystemParticles(
        reinterpret_cast<const std::uint64_t*>(begin), reinterpret_cast<const std::uint64_t*>(end), density,
        indices.data());
    if (!selection.usable) {
        g_particleSystemRenderOriginal(list, levelRenderer, context, camera, pool);
        return;
    }

    ownerCopy[sodium::kSystemBatchBegin / sizeof(std::uint64_t)] = reinterpret_cast<std::uint64_t>(indices.data());
    ownerCopy[sodium::kSystemBatchEnd / sizeof(std::uint64_t)] =
        reinterpret_cast<std::uint64_t>(indices.data() + selection.kept);
    batchCopy[sodium::kSystemBatchOwner / sizeof(std::uint64_t)] = reinterpret_cast<std::uint64_t>(ownerCopy);
    listCopy[sodium::kSystemListBatch / sizeof(std::uint64_t)] = reinterpret_cast<std::uint64_t>(batchCopy);
    g_particleSystemRenderOriginal(listCopy, levelRenderer, context, camera, pool);
}

// --- Hooks -----------------------------------------------------------------
void dispatcherRenderDetour(void* dispatcher, void* renderContext, void* actor, const void* origin,
                            const void* renderOffset, const void* extra, bool flag) {
    if (g_cullingActive.load(std::memory_order_relaxed) && shouldSkipActor(actor)) {
        g_culledThisFrame.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    g_drawnThisFrame.fetch_add(1, std::memory_order_relaxed);

    // The local player is never culled, so this pair is balanced for the only
    // actor the Dance module transforms. Keeping the bridge here avoids a
    // second inline hook on ActorRenderDispatcher::render.
    bedrocktools::events::ActorRenderEvent before{
        bedrocktools::events::ActorRenderPhase::Before, renderContext, actor};
    bedrocktools::events::bus().publishLive(before);
    if (g_renderOriginal) g_renderOriginal(dispatcher, renderContext, actor, origin, renderOffset, extra, flag);
    bedrocktools::events::ActorRenderEvent after{
        bedrocktools::events::ActorRenderPhase::After, renderContext, actor};
    bedrocktools::events::bus().publishLive(after);
}

// Milliseconds on the steady clock, for the frame bookkeeping only.
std::uint64_t steadyMillis() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// Starts a new frame for the counters: what the last frame culled and drew
// becomes visible to the menu and the budget starts over.
void rollFrameCounters() {
    g_frameId.fetch_add(1, std::memory_order_relaxed);
    g_culledLastFrame.store(g_culledThisFrame.exchange(0, std::memory_order_relaxed), std::memory_order_relaxed);
    g_drawnLastFrame.store(g_drawnThisFrame.exchange(0, std::memory_order_relaxed), std::memory_order_relaxed);
    g_lastRollMillis.store(steadyMillis(), std::memory_order_relaxed);
}

// LevelRenderer::renderLevel: remembers the renderer for the frame and rolls
// the per-frame counters over before the entity pass starts.
void renderLevelDetour(void* levelRenderer, void* screenContext, void* a3) {
    g_levelRenderer.store(levelRenderer, std::memory_order_relaxed);
    rollFrameCounters();
    if (g_renderLevelOriginal) g_renderLevelOriginal(levelRenderer, screenContext, a3);
}

// Passive observers: the values are only recorded, the game's result is
// returned unchanged.
float getFovDetour(void* self, float partialTicks, bool applyEffects) {
    const float fov = g_getFovOriginal ? g_getFovOriginal(self, partialTicks, applyEffects) : 70.0f;
    // The callers that run every frame ask for the field of view without the
    // speed and sprint effects. Those only ever widen it, and the frustum is
    // built wider than the reported value anyway, so every call counts.
    if (std::isfinite(fov) && fov >= 10.0f && fov <= 175.0f) {
        g_fovDegrees.store(fov, std::memory_order_relaxed);
        g_fovKnown.store(true, std::memory_order_relaxed);
    }
    return fov;
}

int getPerspectiveDetour(void* self) {
    const int perspective = g_getPerspectiveOriginal ? g_getPerspectiveOriginal(self) : 0;
    if (perspective >= 0 && perspective <= 2) {
        g_perspective.store(perspective, std::memory_order_relaxed);
        g_perspectiveKnown.store(true, std::memory_order_relaxed);
    }
    return perspective;
}

template <class Fn>
bool installHook(mem::SignatureId id, void* detour, Fn& original) {
    const std::uintptr_t address = mem::resolve(id);
    if (!address) return false;
    return bedrocktools::hooks::install(reinterpret_cast<void*>(address), detour,
                                        reinterpret_cast<void**>(&original)) != nullptr;
}

// --- V-Sync ----------------------------------------------------------------
// eglSwapInterval is resolved by name so the module needs no EGL headers and
// does nothing at all when the symbols are missing.
struct EglApi {
    void* (*getCurrentDisplay)() = nullptr;
    int (*swapInterval)(void*, int) = nullptr;
    bool resolved = false;
};

EglApi& eglApi() {
    static EglApi api;
    return api;
}

void resolveEgl() {
    EglApi& api = eglApi();
    if (api.resolved) return;
    api.resolved = true;
    void* handle = dlopen("libEGL.so", RTLD_NOW | RTLD_NOLOAD);
    if (!handle) handle = dlopen("libEGL.so", RTLD_NOW);
    if (!handle) return;
    api.getCurrentDisplay = reinterpret_cast<void* (*)()>(dlsym(handle, "eglGetCurrentDisplay"));
    api.swapInterval = reinterpret_cast<int (*)(void*, int)>(dlsym(handle, "eglSwapInterval"));
}

// 0 = interval removed, 1 = restored, -1 = never touched.
std::atomic<int> g_vsyncInterval{-1};

void applyVSync(bool disable) {
    const int wanted = disable ? 0 : 1;
    const int applied = g_vsyncInterval.load(std::memory_order_relaxed);
    if (applied == wanted) return;
    // Never lower the cap in the first place: only restore what the module
    // changed, so enabling Sodium without the toggle leaves EGL alone.
    if (!disable && applied != 0) {
        g_vsyncInterval.store(1, std::memory_order_relaxed);
        return;
    }

    resolveEgl();
    const EglApi& api = eglApi();
    if (!api.getCurrentDisplay || !api.swapInterval) return;
    void* display = api.getCurrentDisplay();
    if (!display) return; // no context on this thread yet; retried next frame
    if (api.swapInterval(display, wanted)) g_vsyncInterval.store(wanted, std::memory_order_relaxed);
}

} // namespace

SodiumModule::SodiumModule()
    : Module("Sodium",
             "Performance: skips drawing entities and block-entity models that are outside the view, too far "
             "away, or hidden behind solid blocks, can cap how many one frame draws, can lower the detail by "
             "itself while the frame rate is low, can cap or uncap the frame rate, and can draw only a share of "
             "the particles. Every option fails safe - anything the module cannot read is still drawn.") {
    // Nothing to drag around in the HUD editor.
    hideInHudEditor = true;
}

SodiumModule::~SodiumModule() = default;

std::uint32_t SodiumModule::culledLastFrame() const {
    return g_culledLastFrame.load(std::memory_order_relaxed);
}

std::uint32_t SodiumModule::drawnLastFrame() const {
    return g_drawnLastFrame.load(std::memory_order_relaxed);
}

void SodiumModule::publishSettings() {
    g_frustum.store(entityCullingFrustum, std::memory_order_relaxed);
    g_distance.store(entityCullingDistance > 0, std::memory_order_relaxed);
    g_occlusion.store(occlusionCulling, std::memory_order_relaxed);
    g_cullPlayers.store(entityCullingPlayers, std::memory_order_relaxed);
    g_maxDistance.store(static_cast<float>(std::clamp(entityCullingDistance, 0, 512)), std::memory_order_relaxed);
    g_cullingActive.store(enabled && entityCulling, std::memory_order_relaxed);
    g_entityBudget.store(std::clamp(entityCullingBudget, 0, 512), std::memory_order_relaxed);
    g_fpsCap.store(enabled ? std::clamp(fpsCap, 0, 240) : 0, std::memory_order_relaxed);
    g_particleDensity.store(enabled ? std::clamp(particleDensity, 0, 100) : 100, std::memory_order_relaxed);

    // The adaptive controller only runs while the module, the master switch
    // and Auto Performance are all on; any other combination starts over
    // from the player's own settings.
    const bool autoActive = enabled && autoPerformance && entityCulling;
    g_autoActive.store(autoActive, std::memory_order_relaxed);
    if (!autoActive) {
        m_auto.reset();
        g_autoDistanceCap.store(0.0f, std::memory_order_relaxed);
        g_autoBudget.store(0, std::memory_order_relaxed);
    }
}

void SodiumModule::onInit() {
    if (m_hooksInstalled) return;

    // Installed for the whole session; the detours pass straight through
    // while the module or the entity-culling toggle is off.
    const bool renderHooked = installHook(mem::SignatureId::ActorRenderDispatcherRender,
                                          reinterpret_cast<void*>(&dispatcherRenderDetour), g_renderOriginal);
    const bool levelHooked = installHook(mem::SignatureId::RenderLevel,
                                         reinterpret_cast<void*>(&renderLevelDetour), g_renderLevelOriginal);
    // Optional: without them the module simply draws every particle.
    const bool engineHooked = installHook(mem::SignatureId::ParticleEngineRender,
                                           reinterpret_cast<void*>(&particleEngineRenderDetour),
                                           g_particleEngineRenderOriginal);
    const bool systemHooked = installHook(mem::SignatureId::ParticleSystemRender,
                                           reinterpret_cast<void*>(&particleSystemRenderDetour),
                                           g_particleSystemRenderOriginal);
    const bool fovHooked = installHook(mem::SignatureId::GetFov, reinterpret_cast<void*>(&getFovDetour),
                                       g_getFovOriginal);
    const bool perspectiveHooked = installHook(mem::SignatureId::GetPerspective,
                                               reinterpret_cast<void*>(&getPerspectiveDetour),
                                               g_getPerspectiveOriginal);

    if (const auto address = mem::resolve(mem::SignatureId::ActorIsPlayer)) {
        g_actorIsPlayer = reinterpret_cast<ActorIsPlayerFn>(address);
    }
    if (const auto address = mem::resolve(mem::SignatureId::BlockSourceIsSolidBlockingBlock)) {
        g_isSolidBlockingBlock = reinterpret_cast<IsSolidBlockingBlockFn>(address);
    }

    SODIUM_LOG("hooks: render=%d level=%d fov=%d perspective=%d particles=%d/%d isPlayer=%d solid=%d",
               renderHooked ? 1 : 0, levelHooked ? 1 : 0, fovHooked ? 1 : 0, perspectiveHooked ? 1 : 0,
               engineHooked ? 1 : 0, systemHooked ? 1 : 0, g_actorIsPlayer ? 1 : 0, g_isSolidBlockingBlock ? 1 : 0);

    bedrocktools::events::bus().subscribe<bedrocktools::events::LocalPlayerTickEvent>(
        [](auto& event) { g_localPlayer.store(event.player, std::memory_order_relaxed); });

    // Without the dispatcher hook there is nothing to cull; without the level
    // renderer the camera falls back to the ClientInstance.
    m_hooksInstalled = renderHooked || levelHooked;
}

void SodiumModule::onEnable() {
    publishSettings();
    m_hasLastFrame = false;
    m_hasWindow = false;
}

void SodiumModule::onDisable() {
    publishSettings();
    applyVSync(false);
    m_hasLastFrame = false;
    m_hasWindow = false;
}

// Frame cap: waits before the frame is presented so the frame rate does not
// exceed the cap. It only ever waits; a frame that already took longer than
// the budget is never delayed.
void SodiumModule::paceFrame(std::chrono::steady_clock::time_point now) {
    const int cap = g_fpsCap.load(std::memory_order_relaxed);
    if (cap > 0 && m_hasLastFrame) {
        const double elapsed = std::chrono::duration<double>(now - m_lastFrame).count();
        const double wait = sodium::frameWaitSeconds(cap, elapsed);
        if (wait > 0.0) {
            std::this_thread::sleep_for(std::chrono::duration<double>(wait));
            m_windowSlept += wait;
        }
    }
    // The next frame is measured from this frame's start, before any wait.
    m_lastFrame = now;
    m_hasLastFrame = true;
}

// One-second frame-rate window. Once a second it hands the measured rate to
// the adaptive controller, which shortens the entity distance (and applies an
// entity budget at the lowest levels) while the rate stays low.
double SodiumModule::updateFrameRate(std::chrono::steady_clock::time_point now) {
    if (!m_hasWindow) {
        m_windowStart = now;
        m_windowFrames = 0;
        m_windowSlept = 0.0;
        m_hasWindow = true;
        return 0.0;
    }

    ++m_windowFrames;
    const double windowSeconds = std::chrono::duration<double>(now - m_windowStart).count();
    if (windowSeconds < 1.0) return 0.0;

    // A capped frame rate is not lag: the time the module itself waited is
    // taken out before the rate is judged.
    const double effective = windowSeconds - m_windowSlept;
    const double fps = effective > 0.0 ? static_cast<double>(m_windowFrames) / effective : 0.0;
    m_windowStart = now;
    m_windowFrames = 0;
    m_windowSlept = 0.0;

    if (!g_autoActive.load(std::memory_order_relaxed)) return fps;
    m_auto.update(fps, autoFpsThreshold);
    g_autoDistanceCap.store(sodium::autoDistanceCap(m_auto.level, g_maxDistance.load(std::memory_order_relaxed)),
                            std::memory_order_relaxed);
    g_autoBudget.store(sodium::autoEntityBudget(m_auto.level), std::memory_order_relaxed);
    return fps;
}

void SodiumModule::onFrame() {
    // Called from the frame event with the game's EGL context current. It
    // retries every frame until the driver accepts the interval, then stops.
    applyVSync(disableVSync);

    const auto now = std::chrono::steady_clock::now();
    paceFrame(now);
    updateFrameRate(now);

    // Normally LevelRenderer::renderLevel starts each frame. If that hook is
    // missing the entity budget would never start over, so the frame event
    // does it - but only when the render hook clearly has not.
    const std::uint64_t nowMillis = steadyMillis();
    if (nowMillis - g_lastRollMillis.load(std::memory_order_relaxed) > 250) rollFrameCounters();

    // A line in logcat every few seconds while culling is on: the only way
    // to tell "the hook never fires" from "nothing needed culling".
    if (g_cullingActive.load(std::memory_order_relaxed) &&
        nowMillis - g_lastLogMillis.load(std::memory_order_relaxed) > 2000) {
        g_lastLogMillis.store(nowMillis, std::memory_order_relaxed);
        SODIUM_LOG("culling: culled=%u drawn=%u budget=%d fov=%d/%d perspective=%d/%d renderer=%d",
                   g_culledLastFrame.load(std::memory_order_relaxed), g_drawnLastFrame.load(std::memory_order_relaxed),
                   g_entityBudget.load(std::memory_order_relaxed),
                   static_cast<int>(g_fovDegrees.load(std::memory_order_relaxed)),
                   g_fovKnown.load(std::memory_order_relaxed) ? 1 : 0, g_perspective.load(std::memory_order_relaxed),
                   g_perspectiveKnown.load(std::memory_order_relaxed) ? 1 : 0,
                   isValidPtr(g_levelRenderer.load(std::memory_order_relaxed)) ? 1 : 0);
    }
}

void SodiumModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);

    if (j.contains("entityCulling")) {
        try { entityCulling = j["entityCulling"].get<bool>(); } catch (...) {}
    }
    if (j.contains("entityCullingFrustum")) {
        try { entityCullingFrustum = j["entityCullingFrustum"].get<bool>(); } catch (...) {}
    }
    if (j.contains("entityCullingDistance")) {
        try { entityCullingDistance = std::clamp(j["entityCullingDistance"].get<int>(), 16, 512); } catch (...) {}
    }
    if (j.contains("entityCullingPlayers")) {
        try { entityCullingPlayers = j["entityCullingPlayers"].get<bool>(); } catch (...) {}
    }
    if (j.contains("occlusionCulling")) {
        try { occlusionCulling = j["occlusionCulling"].get<bool>(); } catch (...) {}
    }
    if (j.contains("disableVSync")) {
        try { disableVSync = j["disableVSync"].get<bool>(); } catch (...) {}
    }
    if (j.contains("entityCullingBudget")) {
        try { entityCullingBudget = std::clamp(j["entityCullingBudget"].get<int>(), 0, 512); } catch (...) {}
    }
    if (j.contains("autoPerformance")) {
        try { autoPerformance = j["autoPerformance"].get<bool>(); } catch (...) {}
    }
    if (j.contains("autoFpsThreshold")) {
        try { autoFpsThreshold = std::clamp(j["autoFpsThreshold"].get<int>(), 10, 120); } catch (...) {}
    }
    if (j.contains("fpsCap")) {
        try { fpsCap = std::clamp(j["fpsCap"].get<int>(), 0, 240); } catch (...) {}
    }
    if (j.contains("particleDensity")) {
        try { particleDensity = std::clamp(j["particleDensity"].get<int>(), 0, 100); } catch (...) {}
    }

    publishSettings();
}

void SodiumModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);

    j["entityCulling"] = entityCulling;
    j["entityCullingFrustum"] = entityCullingFrustum;
    j["entityCullingDistance"] = entityCullingDistance;
    j["entityCullingPlayers"] = entityCullingPlayers;
    j["occlusionCulling"] = occlusionCulling;
    j["disableVSync"] = disableVSync;
    j["entityCullingBudget"] = entityCullingBudget;
    j["autoPerformance"] = autoPerformance;
    j["autoFpsThreshold"] = autoFpsThreshold;
    j["fpsCap"] = fpsCap;
    j["particleDensity"] = particleDensity;
}
