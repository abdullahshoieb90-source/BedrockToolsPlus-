#include "betterf3.hpp"

#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/events/LocalPlayerTickEvent.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Functions.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/Types.hpp>
#include <bedrocktools/sdk/client/ClientInstance.hpp>
#include <bedrocktools/sdk/world/Actor.hpp>
#include <bedrocktools/sdk/world/BlockSource.hpp>
#include <bedrocktools/sdk/world/Dimension.hpp>
#include <bedrocktools/sdk/world/HitResult.hpp>
#include <bedrocktools/sdk/world/Level.hpp>
#include <bedrocktools/sdk/world/Weather.hpp>

#include "core/GameHooks.hpp"
#include "core/Runtime.hpp"
#include "core/memory/Hooks.hpp"
#include "../misc/overlay_button_style.hpp"

#include <pl/memory/Vtable.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifdef __ANDROID__
#include <GLES2/gl2.h>
#include <sys/utsname.h>
#elif defined(__linux__)
#include <sys/utsname.h>
#endif

BetterF3Module* g_betterF3Mod = nullptr;

namespace {

namespace b3 = bedrocktools::betterf3;
namespace off = bedrocktools::sdk::offsets;
using bedrocktools::memory::SignatureId;
using Clock = std::chrono::steady_clock;

constexpr std::uintptr_t kTbiAddressMask = 0x00FFFFFFFFFFFFFFULL;
constexpr std::uintptr_t kMinValidPtr = 0x10000ULL;
constexpr std::uintptr_t kMaxValidPtr = 0x0001000000000000ULL;

constexpr float kEntityScanRadius = 64.0f;
constexpr std::size_t kMaxScannedActors = 512;
constexpr float kServerFreshSeconds = 1.5f;
constexpr const char* kMinecraftLibrary = "libminecraftpe.so";
constexpr std::int64_t kLivePosFreshMs = 3000;
constexpr std::int64_t kStickyRectFreshMs = 2000;
constexpr std::int64_t kBgRectFreshMs = 750;
constexpr std::int64_t kDiscoveryResetCooldownMs = 250;

// Crisp 54x54 Minecraft keycap SVG for the optional floating F3 toggle button.
constexpr const char* kF3ButtonSvg =
    "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 54 54\">"
    "<rect x=\"1\" y=\"1\" width=\"52\" height=\"52\" rx=\"4\" fill=\"#262626\" fill-opacity=\"0.82\" stroke=\"#8A8A8A\" stroke-width=\"2\"/>"
    "<rect x=\"4\" y=\"4\" width=\"46\" height=\"46\" rx=\"2\" fill=\"none\" stroke=\"#4A4A4A\" stroke-width=\"1.5\"/>"
    "</svg>";

constexpr const char* kF3ButtonActiveSvg =
    "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 54 54\">"
    "<rect x=\"1\" y=\"1\" width=\"52\" height=\"52\" rx=\"4\" fill=\"#1B3B24\" fill-opacity=\"0.88\" stroke=\"#55FF55\" stroke-width=\"2\"/>"
    "<rect x=\"4\" y=\"4\" width=\"46\" height=\"46\" rx=\"2\" fill=\"none\" stroke=\"#2D7A3E\" stroke-width=\"1.5\"/>"
    "</svg>";

struct BlockPosI {
    int x = 0;
    int y = 0;
    int z = 0;
};

struct DistanceSortedActor {
    void* mActor = nullptr;
    float mDistanceSquared = 0.0f;
};

struct ActorVec {
    DistanceSortedActor* begin = nullptr;
    DistanceSortedActor* end = nullptr;
    DistanceSortedActor* cap = nullptr;
};

struct UiVec2 {
    float x;
    float y;
};

struct UiImageInfo {
    UiVec2 position;
    UiVec2 size;
    UiVec2 uv;
    UiVec2 uvSize;
};
static_assert(sizeof(UiImageInfo) == 32);

// Prefix of Bedrock's NinesliceInfo (pure POD floats at +0x00..+0x7F):
// mTopLeft (+0x00), mTopRight (+0x20), mBottomLeft (+0x40), mBottomRight (+0x60).
struct UiNinesliceHead {
    UiImageInfo topLeft;
    UiImageInfo topRight;
    UiImageInfo bottomLeft;
    UiImageInfo bottomRight;
};
static_assert(sizeof(UiNinesliceHead) == 128);

// Matches Bedrock's RectangleArea layout (verified in huditems.cpp & itemhighlighter.cpp).
struct UiRectArea {
    float x0;
    float x1;
    float y0;
    float y1;
};

using BlockSourceGetBiomeFn = const void* (*)(void* blockSource, const BlockPosI& pos);
using BlockSourceGetBlockFn = const void* (*)(void* blockSource, const BlockPosI& pos);
using BlockSourceGetBrightnessFn = float (*)(void* blockSource, const BlockPosI& pos);
using BlockSourceIsSolidFn = bool (*)(void* blockSource, const BlockPosI& pos);
using LevelGetTimeFn = std::int32_t (*)(void* level);
using LevelGetHitResultFn = bedrocktools::sdk::HitResult* (*)(void* level);
using HitResultGetEntityFn = void* (*)(const void* hitResult);
using FetchNearbyActorsFn = ActorVec (*)(void* actor, void* extent, int actorType);
using ActorIsPlayerFn = bool (*)(const void* actor);

using GetFovFn = float (*)(void* levelRendererPlayer, float partialTicks, bool applyEffects);
using GetPerspectiveFn = int (*)(void* self);
using RaknetUpdateFn = void (*)(void* raknetConnector);
using SendToServerFn = void (*)(void* loopbackSender, void* packet);
using ServerPlayerTickFn = void (*)(void* serverPlayer);

// Universal ARM64 AAPCS64 signature covering both MinecraftUIRenderContext::drawText
// overloads (slot 6: std::string&& [8 GP + s0] and slot 7: std::string_view [9 GP + s0]).
// On ARM64, float alpha always occupies s0 independently of GP arguments x0..x7 / [sp+0].
using UiDrawTextRawFn = void (*)(
    void* context,
    void* font,
    const UiRectArea* rect,
    std::uintptr_t a3,
    std::uintptr_t a4,
    std::uintptr_t a5,
    std::uintptr_t a6,
    std::uintptr_t a7,
    std::uintptr_t stackArg0,
    float alpha);
using UiDrawImageFn = void (*)(
    void* context,
    const void* clientTexture,
    const UiVec2* position,
    const UiVec2* size,
    const UiVec2* uv,
    const UiVec2* uvSize,
    bool colorCorrected);
using UiDrawNinesliceFn = void (*)(
    void* context,
    const void* clientTexture,
    const UiNinesliceHead* info);
using ScreenViewRenderFn = void (*)(void* screenView, void* uiRenderContext);

// Resolved non-hooked game helpers.
BlockSourceGetBiomeFn s_getBiome = nullptr;
BlockSourceGetBlockFn s_getBlock = nullptr;
BlockSourceGetBrightnessFn s_getBrightness = nullptr;
BlockSourceIsSolidFn s_isSolidBlock = nullptr;
LevelGetTimeFn s_levelGetTime = nullptr;
LevelGetHitResultFn s_levelGetHitResult = nullptr;
HitResultGetEntityFn s_hitResultGetEntity = nullptr;
FetchNearbyActorsFn s_fetchNearby = nullptr;
ActorIsPlayerFn s_actorIsPlayer = nullptr;

// Passive hook originals.
GetFovFn s_getFovOriginal = nullptr;
GetPerspectiveFn s_getPerspectiveOriginal = nullptr;
RaknetUpdateFn s_raknetUpdateOriginal = nullptr;
SendToServerFn s_sendToServerOriginal = nullptr;
ServerPlayerTickFn s_serverPlayerTickOriginal = nullptr;

// Native Bedrock coordinates suppression hooks.
UiDrawTextRawFn s_drawText6Original = nullptr;
UiDrawTextRawFn s_drawText7Original = nullptr;
UiDrawImageFn s_drawImageOriginal = nullptr;
UiDrawNinesliceFn s_drawNinesliceOriginal = nullptr;
ScreenViewRenderFn s_screenViewRenderOriginal = nullptr;

// Live player feet block coordinates (updated every tick even when F3 is closed
// so native coordinate suppression works in any language / custom resource pack).
std::atomic<bool> s_hasLiveBlockPos{false};
std::atomic<int> s_liveBx{0};
std::atomic<int> s_liveBy{0};
std::atomic<int> s_liveBz{0};
std::atomic<std::int64_t> s_lastLivePosMs{0};

// Native coordinate text/background tracking and persistent-mesh invalidation.
struct InvalidatedUiContextEntry {
    void* context = nullptr;
    std::uint64_t gen = 0;
};

std::mutex s_nativeCoordMutex;
std::atomic<bool> s_hasCoordRect{false};
b3::UiRect s_coordRect{};
std::int64_t s_coordRectSeenMs = 0;
std::int64_t s_lastBgSuppressedMs = 0;
std::int64_t s_lastDiscoveryResetMs = 0;
bool s_discoveryResetDoneForRect = false;
std::atomic<bool> s_lastRenderSuppressState{false};
std::atomic<std::uint64_t> s_meshInvalidateGen{0};
std::array<InvalidatedUiContextEntry, 4> s_invalidatedContexts{};
std::size_t s_invalidatedCursor = 0;

// Shared passive telemetry (updated from hooks / GL thread, read in snapshot).
std::atomic<bool> s_hasFov{false};
std::atomic<float> s_fov{70.0f};
std::atomic<bool> s_hasRenderDist{false};
std::atomic<int> s_renderDistChunks{0};

std::atomic<bool> s_hasPerspective{false};
std::atomic<int> s_perspective{0};

std::atomic<bool> s_hasPing{false};
std::atomic<int> s_pingMs{0};

std::atomic<std::uint64_t> s_packetsCounter{0};
std::atomic<int> s_packetsPerSec{0};
std::mutex s_packetRateMutex;
Clock::time_point s_lastPacketSample{};
std::uint64_t s_lastPacketTotal = 0;

std::atomic<std::int64_t> s_lastServerTickNs{0};
std::atomic<float> s_serverTickMs{0.0f};

std::mutex s_glInfoMutex;
#ifdef __ANDROID__
bool s_glInfoCaptured = false;
#endif
std::string s_gpuRenderer;
std::string s_glVersion;
int s_viewportW = 0;
int s_viewportH = 0;

// Cached expensive tick-thread queries.
Clock::time_point s_lastClientTick{};
const void* s_prevFeetPlayer = nullptr;
bool s_hasPrevFeetY = false;
float s_prevFeetY = 0.0f;
Clock::time_point s_lastEntityScan{};
Clock::time_point s_lastHighestScan{};
int s_cachedHighestBx = 0x7FFFFFFF;
int s_cachedHighestBz = 0x7FFFFFFF;
int s_cachedHighestDim = -999;
bool s_cachedHasHighest = false;
int s_cachedHighestY = 0;
bool s_cachedHasEntities = false;
int s_cachedEntityTotal = 0;
int s_cachedEntityPlayers = 0;
int s_cachedEntityMonsters = 0;
int s_cachedEntityCreatures = 0;
int s_cachedEntityItems = 0;
int s_cachedEntityProjectiles = 0;

bool s_eventsRegistered = false;

std::uintptr_t untagAddress(const void* ptr) noexcept {
    return reinterpret_cast<std::uintptr_t>(ptr) & kTbiAddressMask;
}

bool isValidPtr(const void* ptr) noexcept {
    const std::uintptr_t addr = untagAddress(ptr);
    return addr >= kMinValidPtr && addr < kMaxValidPtr;
}

template <typename T>
bool readField(const void* base, std::uintptr_t offset, T& out) noexcept {
    if (!isValidPtr(base)) return false;
    std::memcpy(&out, reinterpret_cast<const std::byte*>(base) + offset, sizeof(T));
    return true;
}

// Reads the actor's exact feet position from AABBShapeComponent::mAABB.
// On Bedrock, LocalPlayer's StateVectorComponent::mPosition.y is the eye/head
// position (~feetY + 1.62 when standing, +1.27 sneaking, +0.4 swimming), whereas
// AABB.min.y is always the exact feet Y matching vanilla Coordinates & Java F3.
bool readActorFeetPosition(const void* actor, bedrocktools::sdk::Vec3& outFeet) noexcept {
    constexpr std::size_t kAabbCompOffset =
        off::Actor::mStateVectorComponent + off::BuiltInActorComponents::mAABBShapeComponent;
    void* aabbComp = nullptr;
    if (!readField(actor, kAabbCompOffset, aabbComp) || !isValidPtr(aabbComp)) return false;
    bedrocktools::sdk::AABB box{};
    if (!readField(aabbComp, off::AABBShapeComponent::mAABB, box)) return false;
    if (!std::isfinite(box.min.x) || !std::isfinite(box.min.y) || !std::isfinite(box.min.z) ||
        !std::isfinite(box.max.x) || !std::isfinite(box.max.y) || !std::isfinite(box.max.z)) {
        return false;
    }
    if (!(box.max.x > box.min.x) || !(box.max.y > box.min.y) || !(box.max.z > box.min.z)) {
        return false;
    }
    outFeet = bedrocktools::sdk::Vec3{
        (box.min.x + box.max.x) * 0.5f,
        box.min.y,
        (box.min.z + box.max.z) * 0.5f
    };
    return true;
}

// Safely reads a libc++ std::string in-place without calling across allocators.
// libc++ (Android NDK / little-endian ARM64):
//   Short (SSO): byte[0] & 1 == 0 -> len = byte[0] >> 1 (<= 22), data at base + 1.
//   Long:        byte[0] & 1 == 1 -> size at +8, data ptr at +16.
std::string readLibcxxStringSafe(const void* strAddr, std::size_t maxLen = 96) {
    if (!isValidPtr(strAddr)) return {};
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(strAddr);
    const std::uint8_t tag = bytes[0];
    const char* dataPtr = nullptr;
    std::size_t len = 0;

    if ((tag & 1u) == 0u) {
        len = static_cast<std::size_t>(tag >> 1);
        if (len == 0 || len > 22) return {};
        dataPtr = reinterpret_cast<const char*>(bytes + 1);
    } else {
        std::size_t sz = 0;
        const char* ptr = nullptr;
        std::memcpy(&sz, bytes + 8, sizeof(sz));
        std::memcpy(&ptr, bytes + 16, sizeof(ptr));
        if (sz == 0 || sz > maxLen || !isValidPtr(ptr)) return {};
        len = sz;
        dataPtr = ptr;
    }

    std::string out;
    out.reserve(len);
    for (std::size_t i = 0; i < len; ++i) {
        const unsigned char ch = static_cast<unsigned char>(dataPtr[i]);
        if (ch == 0) break;
        // Skip Minecraft UTF-8 formatting sequence (§ = 0xC2 0xA7 + format code).
        if (ch == 0xC2u && i + 1 < len &&
            static_cast<unsigned char>(dataPtr[i + 1]) == 0xA7u) {
            i += 2;
            continue;
        }
        if (ch >= 32u && ch <= 126u) {
            out.push_back(static_cast<char>(ch));
        }
    }
    return out;
}

// Safely reads raw UTF-8 bytes from a libc++ std::string without stripping
// non-ASCII scripts (Arabic, Chinese, Japanese, Russian, etc.).
std::string readLibcxxUtf8Safe(const void* strAddr, std::size_t maxLen = 192) {
    if (!isValidPtr(strAddr)) return {};
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(strAddr);
    const std::uint8_t tag = bytes[0];
    const char* dataPtr = nullptr;
    std::size_t len = 0;

    if ((tag & 1u) == 0u) {
        len = static_cast<std::size_t>(tag >> 1);
        if (len == 0 || len > 22) return {};
        dataPtr = reinterpret_cast<const char*>(bytes + 1);
    } else {
        std::size_t sz = 0;
        const char* ptr = nullptr;
        std::memcpy(&sz, bytes + 8, sizeof(sz));
        std::memcpy(&ptr, bytes + 16, sizeof(ptr));
        if (sz == 0 || sz > maxLen || !isValidPtr(ptr)) return {};
        len = sz;
        dataPtr = ptr;
    }

    const std::size_t clamped = std::min(len, maxLen);
    std::string out;
    out.reserve(clamped);
    for (std::size_t i = 0; i < clamped; ++i) {
        if (dataPtr[i] == '\0') break;
        out.push_back(dataPtr[i]);
    }
    return out;
}

// Auto-detects whether drawText received std::string_view (data, len in x3/x4)
// or std::string&& (std::string* in x3, Color* in x4) and extracts raw UTF-8.
std::string extractDrawTextUtf8(std::uintptr_t a3, std::uintptr_t a4, std::size_t maxLen = 192) {
    if (a4 > 0 && a4 <= maxLen && isValidPtr(reinterpret_cast<const void*>(a3))) {
        const auto* ptr = reinterpret_cast<const char*>(a3);
        std::string out;
        out.reserve(a4);
        for (std::size_t i = 0; i < a4; ++i) {
            if (ptr[i] == '\0') break;
            out.push_back(ptr[i]);
        }
        return out;
    }
    if (a3 > 0 && a3 <= maxLen && isValidPtr(reinterpret_cast<const void*>(a4))) {
        const auto* ptr = reinterpret_cast<const char*>(a4);
        std::string out;
        out.reserve(a3);
        for (std::size_t i = 0; i < a3; ++i) {
            if (ptr[i] == '\0') break;
            out.push_back(ptr[i]);
        }
        return out;
    }
    if (isValidPtr(reinterpret_cast<const void*>(a3)) && isValidPtr(reinterpret_cast<const void*>(a4))) {
        return readLibcxxUtf8Safe(reinterpret_cast<const void*>(a3), maxLen);
    }
    return {};
}

std::int64_t steadyNowMs() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now().time_since_epoch()).count();
}

void bumpNativeCoordsMeshGeneration() noexcept {
    s_meshInvalidateGen.fetch_add(1, std::memory_order_acq_rel);
}

bool shouldSuppressNativeCoordsNow() noexcept {
    return g_betterF3Mod && g_betterF3Mod->shouldSuppressNativeCoords();
}

void invokeRemovePersistentMeshes(void* uiRenderContext) {
    if (!isValidPtr(uiRenderContext)) return;
    void** vtable = nullptr;
    if (!readField(uiRenderContext, 0, vtable) || !isValidPtr(vtable)) return;
    // Bounds-guard: verify surrounding known MinecraftUIRenderContext slots (9, 10, 31, 32, 33).
    if (!isValidPtr(vtable[off::VTable::MinecraftUIRenderContextDrawImage]) ||
        !isValidPtr(vtable[off::VTable::MinecraftUIRenderContextDrawNineslice]) ||
        !isValidPtr(vtable[off::VTable::MinecraftUIRenderContextFinish]) ||
        !isValidPtr(vtable[off::VTable::MinecraftUIRenderContextRemovePersistentMeshes]) ||
        !isValidPtr(vtable[off::VTable::MinecraftUIRenderContextGetTexture])) {
        return;
    }
    using RemovePersistentMeshesFn = void (*)(void*);
    reinterpret_cast<RemovePersistentMeshesFn>(
        vtable[off::VTable::MinecraftUIRenderContextRemovePersistentMeshes])(uiRenderContext);
}

bool extractNinesliceBounds(const UiNinesliceHead& ns, b3::UiRect& outRect) noexcept {
    const UiImageInfo corners[4] = {ns.topLeft, ns.topRight, ns.bottomLeft, ns.bottomRight};
    float minX = 1e9f;
    float minY = 1e9f;
    float maxX = -1e9f;
    float maxY = -1e9f;
    for (const auto& c : corners) {
        if (!std::isfinite(c.position.x) || !std::isfinite(c.position.y) ||
            !std::isfinite(c.size.x) || !std::isfinite(c.size.y)) {
            return false;
        }
        if (c.size.x < 0.0f || c.size.y < 0.0f) return false;
        minX = std::min(minX, c.position.x);
        minY = std::min(minY, c.position.y);
        maxX = std::max(maxX, c.position.x + c.size.x);
        maxY = std::max(maxY, c.position.y + c.size.y);
    }
    outRect = b3::UiRect{minX, minY, maxX, maxY};
    return outRect.valid();
}

bool shouldSuppressCoordBackdropRect(const b3::UiRect& imgRect) {
    if (!shouldSuppressNativeCoordsNow() ||
        !s_hasCoordRect.load(std::memory_order_acquire) ||
        !imgRect.valid()) {
        return false;
    }

    const float w = imgRect.width();
    const float h = imgRect.height();
    if (w < 14.0f || w > 320.0f || h < 6.0f || h > 44.0f) return false;

    const std::int64_t nowMs = steadyNowMs();
    const std::int64_t liveMs = s_lastLivePosMs.load(std::memory_order_relaxed);
    const bool livePosFresh = s_hasLiveBlockPos.load(std::memory_order_relaxed) &&
                              liveMs > 0 && (nowMs - liveMs) <= kLivePosFreshMs;

    std::lock_guard lock(s_nativeCoordMutex);
    const bool rectFresh = s_coordRectSeenMs > 0 && (nowMs - s_coordRectSeenMs) <= kBgRectFreshMs;
    if (!livePosFresh && !rectFresh) {
        // Player left the world (no tick updates and rect expired) — clear cached
        // HUD coord rect so main menu / title UI is never touched.
        s_hasCoordRect.store(false, std::memory_order_release);
        s_coordRectSeenMs = 0;
        s_discoveryResetDoneForRect = false;
        return false;
    }

    if (b3::matchesNativeCoordBackground(imgRect, s_coordRect)) {
        s_lastBgSuppressedMs = nowMs;
        return true;
    }
    return false;
}

void drawTextCommonDetour(
    UiDrawTextRawFn original,
    void* context,
    void* font,
    const UiRectArea* rect,
    std::uintptr_t a3,
    std::uintptr_t a4,
    std::uintptr_t a5,
    std::uintptr_t a6,
    std::uintptr_t a7,
    std::uintptr_t stackArg0,
    float alpha) {
    if (shouldSuppressNativeCoordsNow() && isValidPtr(rect)) {
        UiRectArea area{};
        std::memcpy(&area, rect, sizeof(area));
        const b3::UiRect uiRect{area.x0, area.y0, area.x1, area.y1};
        if (uiRect.valid() &&
            uiRect.width() >= 6.0f && uiRect.width() <= 300.0f &&
            uiRect.height() >= 4.0f && uiRect.height() <= 40.0f) {
            const std::string utf8 = extractDrawTextUtf8(a3, a4);
            if (utf8.size() >= 5 && utf8.size() <= 192) {
                const std::int64_t nowMs = steadyNowMs();
                b3::NativeCoordMatchContext matchCtx{};
                const std::int64_t liveMs = s_lastLivePosMs.load(std::memory_order_relaxed);
                if (s_hasLiveBlockPos.load(std::memory_order_relaxed) &&
                    liveMs > 0 && (nowMs - liveMs) <= kLivePosFreshMs) {
                    matchCtx.hasPlayerPos = true;
                    matchCtx.playerBx = s_liveBx.load(std::memory_order_relaxed);
                    matchCtx.playerBy = s_liveBy.load(std::memory_order_relaxed);
                    matchCtx.playerBz = s_liveBz.load(std::memory_order_relaxed);
                }
                {
                    std::lock_guard lock(s_nativeCoordMutex);
                    if (s_hasCoordRect.load(std::memory_order_relaxed) &&
                        s_coordRectSeenMs > 0 && (nowMs - s_coordRectSeenMs) <= kStickyRectFreshMs) {
                        matchCtx.hasStickyRect = true;
                        matchCtx.stickyRect = s_coordRect;
                    }
                }

                if (b3::matchesNativeCoordsText(utf8, uiRect, matchCtx)) {
                    bool needDiscoveryReset = false;
                    {
                        std::lock_guard lock(s_nativeCoordMutex);
                        const bool hadRect = s_hasCoordRect.load(std::memory_order_relaxed);
                        const bool moved = !hadRect ||
                            std::fabs(uiRect.x0 - s_coordRect.x0) > 4.0f ||
                            std::fabs(uiRect.y0 - s_coordRect.y0) > 4.0f;
                        if (moved) {
                            s_discoveryResetDoneForRect = false;
                        }
                        s_coordRect = uiRect;
                        s_coordRectSeenMs = nowMs;
                        s_hasCoordRect.store(true, std::memory_order_release);

                        // If the background image was cached in a persistent sprite batch
                        // before we discovered the coordinate rect, request a single mesh
                        // reset so drawImage runs and suppresses the black backdrop too.
                        const bool bgActive = (s_lastBgSuppressedMs > 0) &&
                            ((nowMs - s_lastBgSuppressedMs) <= 150);
                        if (!bgActive && !s_discoveryResetDoneForRect &&
                            (nowMs - s_lastDiscoveryResetMs) >= kDiscoveryResetCooldownMs) {
                            s_discoveryResetDoneForRect = true;
                            s_lastDiscoveryResetMs = nowMs;
                            needDiscoveryReset = true;
                        }
                    }
                    if (needDiscoveryReset) {
                        bumpNativeCoordsMeshGeneration();
                    }
                    return; // Suppress native coordinate label.
                }
            }
        }
    }

    if (original) {
        original(context, font, rect, a3, a4, a5, a6, a7, stackArg0, alpha);
    }
}

void drawTextSlot6Detour(
    void* context, void* font, const UiRectArea* rect,
    std::uintptr_t a3, std::uintptr_t a4, std::uintptr_t a5,
    std::uintptr_t a6, std::uintptr_t a7, std::uintptr_t stackArg0, float alpha) {
    drawTextCommonDetour(s_drawText6Original, context, font, rect, a3, a4, a5, a6, a7, stackArg0, alpha);
}

void drawTextSlot7Detour(
    void* context, void* font, const UiRectArea* rect,
    std::uintptr_t a3, std::uintptr_t a4, std::uintptr_t a5,
    std::uintptr_t a6, std::uintptr_t a7, std::uintptr_t stackArg0, float alpha) {
    drawTextCommonDetour(s_drawText7Original, context, font, rect, a3, a4, a5, a6, a7, stackArg0, alpha);
}

void drawImageDetour(
    void* context,
    const void* clientTexture,
    const UiVec2* position,
    const UiVec2* size,
    const UiVec2* uv,
    const UiVec2* uvSize,
    bool colorCorrected) {
    if (shouldSuppressNativeCoordsNow() &&
        s_hasCoordRect.load(std::memory_order_acquire) &&
        isValidPtr(position) && isValidPtr(size)) {
        UiVec2 pos{};
        UiVec2 sz{};
        std::memcpy(&pos, position, sizeof(pos));
        std::memcpy(&sz, size, sizeof(sz));
        if (std::isfinite(pos.x) && std::isfinite(pos.y) &&
            std::isfinite(sz.x) && std::isfinite(sz.y)) {
            const b3::UiRect imgRect{pos.x, pos.y, pos.x + sz.x, pos.y + sz.y};
            if (shouldSuppressCoordBackdropRect(imgRect)) {
                return; // Suppress native coordinate dark backdrop image (non-nineslice packs).
            }
        }
    }

    if (s_drawImageOriginal) {
        s_drawImageOriginal(context, clientTexture, position, size, uv, uvSize, colorCorrected);
    }
}

void drawNinesliceDetour(
    void* context,
    const void* clientTexture,
    const UiNinesliceHead* info) {
    if (shouldSuppressNativeCoordsNow() &&
        s_hasCoordRect.load(std::memory_order_acquire) &&
        isValidPtr(info)) {
        UiNinesliceHead head{};
        std::memcpy(&head, info, sizeof(head));
        b3::UiRect bounds{};
        if (extractNinesliceBounds(head, bounds) && shouldSuppressCoordBackdropRect(bounds)) {
            return; // Suppress vanilla textures/ui/Black nineslice backdrop.
        }
    }

    if (s_drawNinesliceOriginal) {
        s_drawNinesliceOriginal(context, clientTexture, info);
    }
}

void screenViewRenderDetour(void* screenView, void* uiRenderContext) {
    const bool suppressNow = shouldSuppressNativeCoordsNow();
    const bool prevSuppress = s_lastRenderSuppressState.exchange(suppressNow, std::memory_order_acq_rel);
    if (suppressNow != prevSuppress) {
        if (suppressNow) {
            std::lock_guard lock(s_nativeCoordMutex);
            s_discoveryResetDoneForRect = false;
            s_lastDiscoveryResetMs = 0;
        }
        bumpNativeCoordsMeshGeneration();
    }

    const std::uint64_t gen = s_meshInvalidateGen.load(std::memory_order_acquire);
    if (gen > 0 && isValidPtr(uiRenderContext)) {
        bool alreadyHandled = false;
        {
            std::lock_guard lock(s_nativeCoordMutex);
            for (auto& entry : s_invalidatedContexts) {
                if (entry.context == uiRenderContext) {
                    if (entry.gen == gen) {
                        alreadyHandled = true;
                    } else {
                        entry.gen = gen;
                    }
                    break;
                }
            }
            if (!alreadyHandled) {
                bool found = false;
                for (const auto& entry : s_invalidatedContexts) {
                    if (entry.context == uiRenderContext && entry.gen == gen) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    s_invalidatedContexts[s_invalidatedCursor % s_invalidatedContexts.size()] =
                        InvalidatedUiContextEntry{uiRenderContext, gen};
                    ++s_invalidatedCursor;
                }
            }
        }
        if (!alreadyHandled) {
            invokeRemovePersistentMeshes(uiRenderContext);
        }
    }

    if (s_screenViewRenderOriginal) {
        s_screenViewRenderOriginal(screenView, uiRenderContext);
    }
}

// Strip Minecraft section color formatting (§x) for clean display in BetterF3.
std::string stripSectionCodes(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(input[i]);
        if (ch == 0xC2u && i + 1 < input.size() &&
            static_cast<unsigned char>(input[i + 1]) == 0xA7u) {
            i += 2; // skip UTF-8 '§' + following format char
            continue;
        }
        if (ch >= 32u && ch <= 126u) out.push_back(static_cast<char>(ch));
    }
    return out;
}

std::string categoryLabel(std::uint32_t categories, bool isPlayer) {
    if (isPlayer) return "Player";
    if ((categories & off::ActorCategories::IsMonster) != 0) return "Monster";
    if ((categories & off::ActorCategories::IsWaterCreature) != 0) return "Water Creature";
    if ((categories & off::ActorCategories::IsWaterMob) != 0) return "Water Mob";
    if ((categories & off::ActorCategories::IsCreature) != 0) return "Creature";
    if ((categories & off::ActorCategories::IsAmbient) != 0) return "Ambient";
    if ((categories & off::ActorCategories::IsItem) != 0) return "Item";
    if ((categories & off::ActorCategories::IsProjectile) != 0) return "Projectile";
    if ((categories & off::ActorCategories::IsMinecart) != 0) return "Minecart";
    if ((categories & off::ActorCategories::IsVehicle) != 0) return "Vehicle";
    if ((categories & off::ActorCategories::IsTNT) != 0) return "TNT";
    if ((categories & off::ActorCategories::IsMob) != 0) return "Mob";
    return "Entity";
}

// ---------------------------------------------------------------------------
// Passive hook detours (minimal overhead, always forward immediately).
// ---------------------------------------------------------------------------
float getFovDetour(void* self, float partialTicks, bool applyEffects) {
    const float fov = s_getFovOriginal ? s_getFovOriginal(self, partialTicks, applyEffects) : 70.0f;
    if (applyEffects && std::isfinite(fov) && fov >= 10.0f && fov <= 175.0f) {
        s_fov.store(fov, std::memory_order_relaxed);
        s_hasFov.store(true, std::memory_order_relaxed);
    }
    if (isValidPtr(self)) {
        float fogEnd = 0.0f;
        if (readField(self, off::LevelRendererPlayer::mBaseFogEnd, fogEnd) &&
            std::isfinite(fogEnd) && fogEnd >= 16.0f && fogEnd <= 1536.0f) {
            const int chunks = std::clamp(static_cast<int>(std::lround(fogEnd / 16.0f)), 2, 96);
            s_renderDistChunks.store(chunks, std::memory_order_relaxed);
            s_hasRenderDist.store(true, std::memory_order_relaxed);
        }
    }
    return fov;
}

int getPerspectiveDetour(void* self) {
    const int p = s_getPerspectiveOriginal ? s_getPerspectiveOriginal(self) : 0;
    if (p >= 0 && p <= 2) {
        s_perspective.store(p, std::memory_order_relaxed);
        s_hasPerspective.store(true, std::memory_order_relaxed);
    }
    return p;
}

void raknetUpdateDetour(void* self) {
    if (s_raknetUpdateOriginal) s_raknetUpdateOriginal(self);
    if (isValidPtr(self)) {
        int ping = -1;
        if (readField(self, off::RakNetConnector::mAvgPing, ping) && ping >= 0 && ping < 10000) {
            s_pingMs.store(ping, std::memory_order_relaxed);
            s_hasPing.store(true, std::memory_order_relaxed);
        }
    }
}

void sendToServerDetour(void* self, void* packet) {
    s_packetsCounter.fetch_add(1, std::memory_order_relaxed);
    if (s_sendToServerOriginal) s_sendToServerOriginal(self, packet);
}

void serverPlayerTickDetour(void* self) {
    const auto t0 = Clock::now();
    if (s_serverPlayerTickOriginal) s_serverPlayerTickOriginal(self);
    const auto t1 = Clock::now();
    const float ms = std::chrono::duration<float, std::milli>(t1 - t0).count();
    if (std::isfinite(ms) && ms >= 0.0f && ms < 5000.0f) {
        const float prev = s_serverTickMs.load(std::memory_order_relaxed);
        const float smoothed = (prev > 0.0f) ? (prev * 0.85f + ms * 0.15f) : ms;
        s_serverTickMs.store(smoothed, std::memory_order_relaxed);
    }
    s_lastServerTickNs.store(
        std::chrono::duration_cast<std::chrono::nanoseconds>(t1.time_since_epoch()).count(),
        std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// Linux / Android /proc & clock system readers (throttled to 2 Hz).
// ---------------------------------------------------------------------------
void readLinuxMemory(std::uint64_t& usedMb, std::uint64_t& totalMb, std::uint64_t& rssMb) {
    std::uint64_t memTotalKb = 0;
    std::uint64_t memAvailKb = 0;
    std::uint64_t memFreeKb = 0;
    if (std::ifstream f("/proc/meminfo"); f.is_open()) {
        std::string line;
        while (std::getline(f, line)) {
            unsigned long long val = 0;
            if (line.rfind("MemTotal:", 0) == 0 && std::sscanf(line.c_str(), "MemTotal: %llu", &val) == 1) {
                memTotalKb = val;
            } else if (line.rfind("MemAvailable:", 0) == 0 && std::sscanf(line.c_str(), "MemAvailable: %llu", &val) == 1) {
                memAvailKb = val;
            } else if (line.rfind("MemFree:", 0) == 0 && std::sscanf(line.c_str(), "MemFree: %llu", &val) == 1) {
                memFreeKb = val;
            }
            if (memTotalKb > 0 && memAvailKb > 0) break;
        }
    }
    if (memTotalKb > 0) {
        const std::uint64_t avail = memAvailKb > 0 ? memAvailKb : memFreeKb;
        totalMb = memTotalKb / 1024ULL;
        usedMb = (memTotalKb > avail) ? ((memTotalKb - avail) / 1024ULL) : 0ULL;
    }

    if (std::ifstream f("/proc/self/status"); f.is_open()) {
        std::string line;
        while (std::getline(f, line)) {
            unsigned long long val = 0;
            if (line.rfind("VmRSS:", 0) == 0 && std::sscanf(line.c_str(), "VmRSS: %llu", &val) == 1) {
                rssMb = val / 1024ULL;
                break;
            }
        }
    }
}

void readCpuInfoOnce(int& cores, std::string& model, std::string& osLabel) {
    static bool initialized = false;
    static int cachedCores = 0;
    static std::string cachedModel;
    static std::string cachedOs;

    if (!initialized) {
        initialized = true;
        int procCount = 0;
        std::string hardware;
        std::string modelName;
        if (std::ifstream f("/proc/cpuinfo"); f.is_open()) {
            std::string line;
            while (std::getline(f, line)) {
                if (line.rfind("processor", 0) == 0) {
                    ++procCount;
                } else if (hardware.empty() && line.rfind("Hardware", 0) == 0) {
                    const auto colon = line.find(':');
                    if (colon != std::string::npos) {
                        hardware = line.substr(colon + 1);
                    }
                } else if (modelName.empty() && line.rfind("model name", 0) == 0) {
                    const auto colon = line.find(':');
                    if (colon != std::string::npos) {
                        modelName = line.substr(colon + 1);
                    }
                }
            }
        }
        auto trim = [](std::string s) {
            const auto first = s.find_first_not_of(" \t\r\n");
            if (first == std::string::npos) return std::string{};
            const auto last = s.find_last_not_of(" \t\r\n");
            return s.substr(first, last - first + 1);
        };
        cachedCores = procCount > 0 ? procCount : 0;
        cachedModel = trim(!hardware.empty() ? hardware : modelName);
        if (cachedModel.size() > 36) cachedModel.resize(36);

#if defined(__ANDROID__) || defined(__linux__)
        struct utsname uts{};
        if (uname(&uts) == 0) {
#ifdef __ANDROID__
            cachedOs = std::string("Android (") + uts.machine + ")";
#else
            cachedOs = std::string(uts.sysname) + " (" + uts.machine + ")";
#endif
        } else {
            cachedOs = "Android ARM64";
        }
#else
        cachedOs = "Android ARM64";
#endif
    }

    cores = cachedCores;
    model = cachedModel;
    osLabel = cachedOs;
}

std::string currentLocalClock() {
    const std::time_t now = std::time(nullptr);
    std::tm localTm{};
#if defined(_WIN32)
    localtime_s(&localTm, &now);
#else
    localtime_r(&now, &localTm);
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", localTm.tm_hour, localTm.tm_min, localTm.tm_sec);
    return std::string(buf);
}

bool parseBoolString(std::string_view v) {
    return v == "true" || v == "1" || v == "True" || v == "TRUE";
}

float parseFloatOr(std::string_view v, float fallback) {
    try {
        const float parsed = std::stof(std::string(v));
        return std::isfinite(parsed) ? parsed : fallback;
    } catch (...) {
        return fallback;
    }
}

template <typename Fn>
Fn resolveFn(SignatureId id) noexcept {
    const auto addr = bedrocktools::memory::resolve(id);
    return addr ? reinterpret_cast<Fn>(addr) : nullptr;
}

void resolveGameFunctions() {
    if (!s_getBiome) s_getBiome = resolveFn<BlockSourceGetBiomeFn>(SignatureId::BlockSourceGetBiome);
    if (!s_getBlock) s_getBlock = resolveFn<BlockSourceGetBlockFn>(SignatureId::BlockSourceGetBlock);
    if (!s_getBrightness) s_getBrightness = resolveFn<BlockSourceGetBrightnessFn>(SignatureId::BlockSourceGetBrightness);
    if (!s_isSolidBlock) s_isSolidBlock = resolveFn<BlockSourceIsSolidFn>(SignatureId::BlockSourceIsSolidBlockingBlock);
    if (!s_levelGetTime) s_levelGetTime = resolveFn<LevelGetTimeFn>(SignatureId::Time);
    if (!s_levelGetHitResult) s_levelGetHitResult = resolveFn<LevelGetHitResultFn>(SignatureId::LevelGetHitResult);
    if (!s_hitResultGetEntity) s_hitResultGetEntity = resolveFn<HitResultGetEntityFn>(SignatureId::HitResultGetEntity);
    if (!s_fetchNearby) s_fetchNearby = resolveFn<FetchNearbyActorsFn>(SignatureId::ActorFetchNearbyActorsSorted);
    if (!s_actorIsPlayer) s_actorIsPlayer = resolveFn<ActorIsPlayerFn>(SignatureId::ActorIsPlayer);
}

void handleLocalPlayerTick(const bedrocktools::events::LocalPlayerTickEvent& ev) {
    if (!g_betterF3Mod || !g_betterF3Mod->enabled) return;
    auto* player = ev.player;
    if (!isValidPtr(player)) return;

    // Lightweight feet-coordinate capture runs even when F3 is closed so
    // native Bedrock coordinate suppression matches live (X, Y, Z) in any language.
    bedrocktools::sdk::Vec3 aabbFeet{};
    const bool hasAabbFeet = readActorFeetPosition(player, aabbFeet);
    void* stateVec = nullptr;
    bedrocktools::sdk::Vec3 statePos{};
    bool hasStatePos = false;
    if (readField(player, off::Actor::mStateVectorComponent, stateVec) && isValidPtr(stateVec)) {
        if (readField(stateVec, off::StateVectorComponent::mPosition, statePos) &&
            std::isfinite(statePos.x) && std::isfinite(statePos.y) && std::isfinite(statePos.z)) {
            hasStatePos = true;
        }
    }
    if (hasStatePos || hasAabbFeet) {
        const float px = hasStatePos ? statePos.x : aabbFeet.x;
        const float py = hasAabbFeet ? aabbFeet.y : statePos.y;
        const float pz = hasStatePos ? statePos.z : aabbFeet.z;
        s_liveBx.store(static_cast<int>(std::floor(px)), std::memory_order_relaxed);
        s_liveBy.store(static_cast<int>(std::floor(py)), std::memory_order_relaxed);
        s_liveBz.store(static_cast<int>(std::floor(pz)), std::memory_order_relaxed);
        s_lastLivePosMs.store(steadyNowMs(), std::memory_order_relaxed);
        s_hasLiveBlockPos.store(true, std::memory_order_release);
    }

    if (!g_betterF3Mod->isOverlayOpen()) return;

    resolveGameFunctions();

    const auto now = Clock::now();
    float clientTickMs = 0.0f;
    bool hasClientTickMs = false;
    if (s_lastClientTick.time_since_epoch().count() != 0) {
        const float dtMs = std::chrono::duration<float, std::milli>(now - s_lastClientTick).count();
        if (dtMs > 1.0f && dtMs < 1000.0f) {
            clientTickMs = dtMs;
            hasClientTickMs = true;
        }
    }
    s_lastClientTick = now;

    // Update packets/sec every second.
    {
        std::lock_guard lock(s_packetRateMutex);
        const std::uint64_t total = s_packetsCounter.load(std::memory_order_relaxed);
        if (s_lastPacketSample.time_since_epoch().count() == 0) {
            s_lastPacketSample = now;
            s_lastPacketTotal = total;
        } else {
            const float elapsed = std::chrono::duration<float>(now - s_lastPacketSample).count();
            if (elapsed >= 1.0f) {
                const std::uint64_t delta = (total >= s_lastPacketTotal) ? (total - s_lastPacketTotal) : 0ULL;
                s_packetsPerSec.store(static_cast<int>(std::lround(static_cast<double>(delta) / elapsed)),
                                      std::memory_order_relaxed);
                s_lastPacketSample = now;
                s_lastPacketTotal = total;
            }
        }
    }

    b3::DebugSnapshot snap{};
    snap.minecraftVersion = bedrocktools::core::gamehooks::gameVersion();
    if (snap.minecraftVersion.empty()) snap.minecraftVersion = "1.26.60";

    // Position & velocity:
    //   X/Z come directly from StateVectorComponent::mPosition (fallback AABB center).
    //   Y comes from AABBShapeComponent::mAABB.min.y (exact feet Y, matching vanilla
    //   Show Coordinates and Java/BetterF3 instead of Bedrock's eye-height mPosition.y).
    if (hasStatePos) {
        snap.hasPlayer = true;
        snap.posX = statePos.x;
        snap.posY = hasAabbFeet ? aabbFeet.y : statePos.y;
        snap.posZ = statePos.z;
        bedrocktools::sdk::Vec3 prev{};
        if (readField(stateVec, off::StateVectorComponent::mPreviousPosition, prev) &&
            std::isfinite(prev.x) && std::isfinite(prev.y) && std::isfinite(prev.z)) {
            snap.velX = (statePos.x - prev.x) * 20.0f;
            snap.velY = (statePos.y - prev.y) * 20.0f;
            snap.velZ = (statePos.z - prev.z) * 20.0f;
        }
    }
    if (!snap.hasPlayer && hasAabbFeet) {
        snap.hasPlayer = true;
        snap.posX = aabbFeet.x;
        snap.posY = aabbFeet.y;
        snap.posZ = aabbFeet.z;
    }
    if (hasAabbFeet) {
        if (s_hasPrevFeetY && s_prevFeetPlayer == player) {
            const float dy = aabbFeet.y - s_prevFeetY;
            if (std::isfinite(dy) && std::fabs(dy) < 50.0f) {
                snap.velY = dy * 20.0f;
            }
        }
        s_prevFeetPlayer = player;
        s_prevFeetY = aabbFeet.y;
        s_hasPrevFeetY = true;
    }

    // Rotation (x = pitch, y = yaw).
    void* rotComp = nullptr;
    if (readField(player, off::Actor::mActorRotationComponent, rotComp) && isValidPtr(rotComp)) {
        bedrocktools::sdk::Vec2 rot{};
        if (readField(rotComp, 0, rot) && std::isfinite(rot.x) && std::isfinite(rot.y)) {
            snap.pitch = rot.x;
            snap.yaw = rot.y;
        }
    }

    // Dimension, BlockSource, Weather.
    void* dimension = nullptr;
    void* blockSource = nullptr;
    bool hasDimId = false;
    if (readField(player, off::Actor::mDimension, dimension) && isValidPtr(dimension)) {
        // Direct binary-verified Dimension::mId (+0x170, proven by
        // OverworldDimension/NetherDimension/TheEndDimension::getDimensionId).
        int dimId = -1;
        if (readField(dimension, off::Dimension::mId, dimId) && dimId >= 0 && dimId <= 16) {
            snap.dimensionId = dimId;
            hasDimId = true;
        }

        readField(dimension, off::Dimension::mBlockSource, blockSource);

        void* weather = nullptr;
        if (readField(dimension, off::Dimension::mWeather, weather) && isValidPtr(weather)) {
            float rain = 0.0f, lightning = 0.0f;
            if (readField(weather, off::Weather::mRainLevel, rain) &&
                readField(weather, off::Weather::mLightningLevel, lightning) &&
                std::isfinite(rain) && std::isfinite(lightning)) {
                snap.hasWeather = true;
                snap.rainLevel = rain;
                snap.lightningLevel = lightning;
            }
        }
    }

    // Fallback to ClientInstance::getRegion() if Dimension::mBlockSource was null.
    void* ciPtr = bedrocktools::core::gamehooks::clientInstance();
    if (isValidPtr(ciPtr)) {
        auto* ci = reinterpret_cast<bedrocktools::sdk::ClientInstance*>(ciPtr);
        void* ciVtable = nullptr;
        if (readField(ciPtr, 0, ciVtable) && isValidPtr(ciVtable)) {
            if (!isValidPtr(blockSource)) {
                blockSource = ci->region();
            }
            const float gs = bedrocktools::sdk::virtualCall<float>(
                ci, off::VTable::ClientInstanceGetGuiScale);
            if (std::isfinite(gs) && gs > 0.1f && gs < 16.0f) {
                snap.guiScale = gs;
            }
        }
    }

    if (!hasDimId && isValidPtr(blockSource)) {
        auto* bs = reinterpret_cast<bedrocktools::sdk::BlockSource*>(blockSource);
        const int dimId = bs->dimensionId();
        if (dimId >= 0 && dimId <= 16) snap.dimensionId = dimId;
    }

    const int bx = static_cast<int>(std::floor(snap.posX));
    const int by = static_cast<int>(std::floor(snap.posY));
    const int bz = static_cast<int>(std::floor(snap.posZ));
    const BlockPosI playerBlockPos{bx, std::clamp(by, -64, 319), bz};

    // Biome + temperature + brightness + cached highest solid block.
    if (snap.hasPlayer && isValidPtr(blockSource) && g_betterF3Mod->showLocation) {
        if (s_getBiome) {
            const void* biome = s_getBiome(blockSource, playerBlockPos);
            if (isValidPtr(biome)) {
                // Biome::mHash is HashedString (+400); libc++ std::string mStr is at +8.
                snap.biomeId = readLibcxxStringSafe(
                    reinterpret_cast<const std::byte*>(biome) + off::Biome::mHash + off::HashedString::mString);
                float temp = 0.0f;
                if (readField(biome, 0x8, temp) && std::isfinite(temp) && temp >= -5.0f && temp <= 10.0f) {
                    snap.hasBiomeTemp = true;
                    snap.biomeTemp = temp;
                }
            }
        }

        if (s_getBrightness) {
            const float bright = s_getBrightness(blockSource, playerBlockPos);
            if (std::isfinite(bright) && bright >= 0.0f && bright <= 1.25f) {
                snap.hasLight = true;
                snap.brightness = std::clamp(bright, 0.0f, 1.0f);
                snap.lightLevel = b3::brightnessToLightLevel(snap.brightness, snap.dimensionId);
            }
        }

        if (s_isSolidBlock) {
            const bool posChanged = (bx != s_cachedHighestBx) || (bz != s_cachedHighestBz) ||
                                    (snap.dimensionId != s_cachedHighestDim);
            const float highestAge = (s_lastHighestScan.time_since_epoch().count() != 0)
                ? std::chrono::duration<float>(now - s_lastHighestScan).count()
                : 99.0f;
            if (posChanged || highestAge >= 2.0f) {
                s_cachedHighestBx = bx;
                s_cachedHighestBz = bz;
                s_cachedHighestDim = snap.dimensionId;
                s_lastHighestScan = now;
                s_cachedHasHighest = false;
                const int maxScanY = (snap.dimensionId == 1) ? 127 : 319;
                const int minScanY = (snap.dimensionId == 0) ? -64 : 0;
                for (int y = maxScanY; y >= minScanY; --y) {
                    const BlockPosI probe{bx, y, bz};
                    if (s_isSolidBlock(blockSource, probe)) {
                        s_cachedHasHighest = true;
                        s_cachedHighestY = y;
                        break;
                    }
                }
            }
            snap.hasHighestBlock = s_cachedHasHighest;
            snap.highestBlockY = s_cachedHighestY;
        }
    }

    // Level: World Time + Targeted Block / Entity.
    void* level = nullptr;
    if (readField(player, off::Actor::mLevel, level) && isValidPtr(level)) {
        if (s_levelGetTime && g_betterF3Mod->showLocation) {
            const std::int32_t ticks = s_levelGetTime(level);
            if (ticks >= 0) {
                snap.hasWorldTime = true;
                snap.worldTicks = static_cast<std::int64_t>(ticks);
            }
        }

        if (g_betterF3Mod->showTarget) {
            bedrocktools::sdk::HitResult* hr = nullptr;
            if (s_levelGetHitResult) {
                hr = s_levelGetHitResult(level);
            } else {
                auto* lvlObj = reinterpret_cast<bedrocktools::sdk::Level*>(level);
                hr = lvlObj->storedHitResult();
            }

            if (isValidPtr(hr)) {
                const int hitType = hr->type();
                if (hitType == off::HitResult::TypeBlock) {
                    const auto bpos = hr->blockPosition();
                    snap.hasTargetedBlock = true;
                    snap.targetBlockX = bpos.x;
                    snap.targetBlockY = bpos.y;
                    snap.targetBlockZ = bpos.z;
                    std::uint8_t facing = 0;
                    readField(hr, off::HitResult::mFacing, facing);
                    snap.targetBlockFace = static_cast<int>(facing);

                    if (isValidPtr(blockSource) && s_getBlock) {
                        const BlockPosI tpos{bpos.x, bpos.y, bpos.z};
                        const void* block = s_getBlock(blockSource, tpos);
                        if (isValidPtr(block)) {
                            void* blockType = nullptr;
                            if (readField(block, off::Block::mBlockType, blockType) && isValidPtr(blockType)) {
                                const std::uintptr_t nameStrOffset =
                                    off::BlockType::mNameInfo + off::NameInfo::mFullName + off::HashedString::mString;
                                snap.targetBlockId = readLibcxxStringSafe(
                                    reinterpret_cast<const std::byte*>(blockType) + nameStrOffset);
                            }
                            std::uint8_t lightEmit = 0;
                            if (readField(block, off::Block::mLightEmission, lightEmit) && lightEmit <= 15) {
                                snap.targetBlockLight = static_cast<int>(lightEmit);
                            }
                        }
                    }
                } else if (hitType == off::HitResult::TypeEntity && s_hitResultGetEntity) {
                    void* target = s_hitResultGetEntity(hr);
                    if (isValidPtr(target) && target != player) {
                        snap.hasTargetedEntity = true;
                        std::uint32_t cats = 0;
                        readField(target, off::Actor::mCategories, cats);
                        const bool isPlayer = ((cats & off::ActorCategories::IsPlayer) != 0) ||
                                              (s_actorIsPlayer && s_actorIsPlayer(target));
                        snap.targetEntityType = categoryLabel(cats, isPlayer);

                        // Safe in-place libc++ string reads (mFilteredNameTag +0x2E0, Player::mName +0xB28).
                        std::string nameTag = stripSectionCodes(readLibcxxStringSafe(
                            reinterpret_cast<const std::byte*>(target) + off::Actor::mFilteredNameTag));
                        if (nameTag.empty() && isPlayer) {
                            nameTag = stripSectionCodes(readLibcxxStringSafe(
                                reinterpret_cast<const std::byte*>(target) + off::Player::mName));
                        }
                        snap.targetEntityName = std::move(nameTag);

                        // Distance from player.
                        void* targetState = nullptr;
                        if (readField(target, off::Actor::mStateVectorComponent, targetState) && isValidPtr(targetState)) {
                            bedrocktools::sdk::Vec3 tpos{};
                            if (readField(targetState, off::StateVectorComponent::mPosition, tpos) &&
                                std::isfinite(tpos.x) && std::isfinite(tpos.y) && std::isfinite(tpos.z)) {
                                const float dx = tpos.x - snap.posX;
                                const float dy = tpos.y - snap.posY;
                                const float dz = tpos.z - snap.posZ;
                                snap.targetEntityDistance = std::sqrt(dx * dx + dy * dy + dz * dz);
                            }
                        }

                        // Health attribute for mobs/players (Mob::mHealthAttribute +0x1A0).
                        if (isPlayer || (cats & off::ActorCategories::IsMob) != 0) {
                            void* healthAttr = nullptr;
                            if (readField(target, off::Mob::mHealthAttribute, healthAttr) && isValidPtr(healthAttr)) {
                                float hp = 0.0f;
                                if (readField(healthAttr, off::AttributeInstance::mCurrentValue, hp) &&
                                    std::isfinite(hp) && hp > 0.0f && hp <= 10000.0f) {
                                    snap.hasTargetEntityHealth = true;
                                    snap.targetEntityHealth = hp;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // Nearby entity breakdown (throttled to 4 Hz / 250ms, matching BetterF3).
    if (snap.hasPlayer && g_betterF3Mod->showEntities && s_fetchNearby) {
        const float entityAge = (s_lastEntityScan.time_since_epoch().count() != 0)
            ? std::chrono::duration<float>(now - s_lastEntityScan).count()
            : 99.0f;
        if (entityAge >= 0.25f) {
            s_lastEntityScan = now;
            bedrocktools::sdk::Vec3 extent{kEntityScanRadius, kEntityScanRadius, kEntityScanRadius};
            const ActorVec actors = s_fetchNearby(player, &extent, 1);
            int total = 0, players = 0, monsters = 0, creatures = 0, items = 0, proj = 0;
            if (isValidPtr(actors.begin) && actors.end >= actors.begin) {
                const std::size_t count = std::min(
                    static_cast<std::size_t>(actors.end - actors.begin), kMaxScannedActors);
                for (std::size_t i = 0; i < count; ++i) {
                    void* a = actors.begin[i].mActor;
                    if (!isValidPtr(a)) continue;
                    ++total;
                    std::uint32_t cats = 0;
                    readField(a, off::Actor::mCategories, cats);
                    const bool isPl = ((cats & off::ActorCategories::IsPlayer) != 0) ||
                                      (s_actorIsPlayer && s_actorIsPlayer(a));
                    if (isPl) ++players;
                    else if ((cats & off::ActorCategories::IsMonster) != 0) ++monsters;
                    else if ((cats & (off::ActorCategories::IsCreature |
                                      off::ActorCategories::IsWaterCreature |
                                      off::ActorCategories::IsWaterMob |
                                      off::ActorCategories::IsAmbient)) != 0) ++creatures;
                    else if ((cats & off::ActorCategories::IsItem) != 0) ++items;
                    else if ((cats & off::ActorCategories::IsProjectile) != 0) ++proj;
                }
            }
            s_cachedHasEntities = true;
            s_cachedEntityTotal = total;
            s_cachedEntityPlayers = players;
            s_cachedEntityMonsters = monsters;
            s_cachedEntityCreatures = creatures;
            s_cachedEntityItems = items;
            s_cachedEntityProjectiles = proj;
        }
        snap.hasEntities = s_cachedHasEntities;
        snap.entityTotal = s_cachedEntityTotal;
        snap.entityPlayers = s_cachedEntityPlayers;
        snap.entityMonsters = s_cachedEntityMonsters;
        snap.entityCreatures = s_cachedEntityCreatures;
        snap.entityItems = s_cachedEntityItems;
        snap.entityProjectiles = s_cachedEntityProjectiles;
    }

    // Server / Network / Graphics telemetry from passive hooks.
    const std::int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
    const std::int64_t lastSrvNs = s_lastServerTickNs.load(std::memory_order_relaxed);
    if (lastSrvNs > 0 && (nowNs - lastSrvNs) < static_cast<std::int64_t>(kServerFreshSeconds * 1e9f)) {
        snap.isIntegratedServer = true;
        const float sms = s_serverTickMs.load(std::memory_order_relaxed);
        if (sms > 0.0f) {
            snap.hasServerTickMs = true;
            snap.serverTickMs = sms;
        }
    }
    snap.hasClientTickMs = hasClientTickMs;
    snap.clientTickMs = clientTickMs;
    snap.hasPing = s_hasPing.load(std::memory_order_relaxed);
    snap.pingMs = s_pingMs.load(std::memory_order_relaxed);
    snap.packetsSentPerSec = s_packetsPerSec.load(std::memory_order_relaxed);

    snap.hasFov = s_hasFov.load(std::memory_order_relaxed);
    snap.fov = s_fov.load(std::memory_order_relaxed);
    snap.hasPerspective = s_hasPerspective.load(std::memory_order_relaxed);
    snap.perspective = s_perspective.load(std::memory_order_relaxed);
    snap.hasRenderDistance = s_hasRenderDist.load(std::memory_order_relaxed);
    snap.renderDistanceChunks = s_renderDistChunks.load(std::memory_order_relaxed);

    g_betterF3Mod->updateWorldSnapshot(snap);
}

void captureGlInfoOnce() {
#ifdef __ANDROID__
    std::lock_guard lock(s_glInfoMutex);
    GLint vp[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_VIEWPORT, vp);
    if (vp[2] > 0 && vp[3] > 0) {
        s_viewportW = vp[2];
        s_viewportH = vp[3];
    }
    if (!s_glInfoCaptured) {
        const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        const auto* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        if (renderer && renderer[0] != '\0') {
            s_gpuRenderer = renderer;
            s_glInfoCaptured = true;
        }
        if (version && version[0] != '\0') {
            s_glVersion = version;
        }
    }
#endif
}

} // namespace

BetterF3Module::BetterF3Module()
    : Module("Better F3", "Modular, color-coded BetterF3 debug HUD overlay.") {
    g_betterF3Mod = this;
    hideInHudEditor = true;
    showInMenu = true;
}

BetterF3Module::~BetterF3Module() {
    if (g_betterF3Mod == this) g_betterF3Mod = nullptr;
}

void BetterF3Module::onInit() {
    installNativeHooks();
    registerMinecraftFont();
    registerOverlayButton();

    if (!s_eventsRegistered) {
        s_eventsRegistered = true;
        auto& bus = bedrocktools::events::bus();
        bus.subscribe<bedrocktools::events::LocalPlayerTickEvent>(
            [](const bedrocktools::events::LocalPlayerTickEvent& ev) {
                handleLocalPlayerTick(ev);
            });
        bus.subscribe<bedrocktools::events::ScreenStateEvent>(
            [](const bedrocktools::events::ScreenStateEvent& ev) {
                if (!g_betterF3Mod) return;
                if (ev.screen == bedrocktools::events::ScreenKind::Container) {
                    g_betterF3Mod->mContainerOpen.store(
                        ev.phase == bedrocktools::events::ScreenPhase::Opened,
                        std::memory_order_relaxed);
                    bumpNativeCoordsMeshGeneration();
                }
            });
    }
}

void BetterF3Module::installNativeHooks() {
    if (mHooksInstalled) return;
    mHooksInstalled = true;

    resolveGameFunctions();

    if (const auto addr = bedrocktools::memory::resolve(SignatureId::GetFov)) {
        bedrocktools::hooks::install(reinterpret_cast<void*>(addr),
                                     reinterpret_cast<void*>(&getFovDetour),
                                     reinterpret_cast<void**>(&s_getFovOriginal));
    }
    if (const auto addr = bedrocktools::memory::resolve(SignatureId::GetPerspective)) {
        bedrocktools::hooks::install(reinterpret_cast<void*>(addr),
                                     reinterpret_cast<void*>(&getPerspectiveDetour),
                                     reinterpret_cast<void**>(&s_getPerspectiveOriginal));
    }
    if (const auto addr = bedrocktools::memory::resolve(SignatureId::RaknetUpdate)) {
        bedrocktools::hooks::install(reinterpret_cast<void*>(addr),
                                     reinterpret_cast<void*>(&raknetUpdateDetour),
                                     reinterpret_cast<void**>(&s_raknetUpdateOriginal));
    }
    if (const auto addr = bedrocktools::memory::resolve(SignatureId::LoopbackPacketSenderSendToServer)) {
        bedrocktools::hooks::install(reinterpret_cast<void*>(addr),
                                     reinterpret_cast<void*>(&sendToServerDetour),
                                     reinterpret_cast<void**>(&s_sendToServerOriginal));
    }
    if (const auto addr = bedrocktools::memory::resolve(SignatureId::ServerPlayerNormalTick)) {
        bedrocktools::hooks::install(reinterpret_cast<void*>(addr),
                                     reinterpret_cast<void*>(&serverPlayerTickDetour),
                                     reinterpret_cast<void**>(&s_serverPlayerTickOriginal));
    }

    // Native Bedrock coordinates suppression hooks (24MinecraftUIRenderContext + ScreenView::render).
    std::uintptr_t drawText6 = pl::memory::resolveVtableFunction(
        "24MinecraftUIRenderContext",
        off::VTable::MinecraftUIRenderContextDrawText,
        kMinecraftLibrary);
    if (!drawText6) {
        drawText6 = bedrocktools::memory::resolve(SignatureId::MinecraftUIRenderContextDrawText);
    }
    if (drawText6) {
        bedrocktools::hooks::install(reinterpret_cast<void*>(drawText6),
                                     reinterpret_cast<void*>(&drawTextSlot6Detour),
                                     reinterpret_cast<void**>(&s_drawText6Original));
    }

    const std::uintptr_t drawText7 = pl::memory::resolveVtableFunction(
        "24MinecraftUIRenderContext",
        off::VTable::MinecraftUIRenderContextDrawTextView,
        kMinecraftLibrary);
    if (drawText7 && drawText7 != drawText6) {
        bedrocktools::hooks::install(reinterpret_cast<void*>(drawText7),
                                     reinterpret_cast<void*>(&drawTextSlot7Detour),
                                     reinterpret_cast<void**>(&s_drawText7Original));
    }

    const std::uintptr_t drawImage = pl::memory::resolveVtableFunction(
        "24MinecraftUIRenderContext",
        off::VTable::MinecraftUIRenderContextDrawImage,
        kMinecraftLibrary);
    if (drawImage) {
        bedrocktools::hooks::install(reinterpret_cast<void*>(drawImage),
                                     reinterpret_cast<void*>(&drawImageDetour),
                                     reinterpret_cast<void**>(&s_drawImageOriginal));
    }

    const std::uintptr_t drawNineslice = pl::memory::resolveVtableFunction(
        "24MinecraftUIRenderContext",
        off::VTable::MinecraftUIRenderContextDrawNineslice,
        kMinecraftLibrary);
    if (drawNineslice) {
        bedrocktools::hooks::install(reinterpret_cast<void*>(drawNineslice),
                                     reinterpret_cast<void*>(&drawNinesliceDetour),
                                     reinterpret_cast<void**>(&s_drawNinesliceOriginal));
    }

    if (const auto addr = bedrocktools::memory::resolve(SignatureId::ScreenViewRender)) {
        bedrocktools::hooks::install(reinterpret_cast<void*>(addr),
                                     reinterpret_cast<void*>(&screenViewRenderDetour),
                                     reinterpret_cast<void**>(&s_screenViewRenderOriginal));
    }
}

void BetterF3Module::registerMinecraftFont() {
    if (mFontRegistered) return;
    const std::filesystem::path fontPath =
        bedrocktools::core::Runtime::get().resourceDirectory() / "minecraft.ttf";
    std::ifstream file(fontPath, std::ios::binary | std::ios::ate);
    if (!file.is_open()) return;
    const auto sz = file.tellg();
    if (sz <= 0 || sz > 4 * 1024 * 1024) return;
    std::vector<unsigned char> bytes(static_cast<std::size_t>(sz));
    file.seekg(0, std::ios::beg);
    if (file.read(reinterpret_cast<char*>(bytes.data()), sz)) {
        pl::modmenu::registerFont("minecraft", bytes);
        mFontRegistered = true;
    }
}

void BetterF3Module::registerOverlayButton() {
    pl::modmenu::unregisterButton("better_f3_toggle");
    mButtonRegistered = false;
    if (moduleId.empty() || !showF3Button) return;

    const std::string inactiveSvg = overlaystyle::opacitySvg(kF3ButtonSvg, 0.90f);
    const std::string activeSvg = overlaystyle::opacitySvg(kF3ButtonActiveSvg, 0.92f);

    pl::modmenu::ButtonBuilder builder("better_f3_toggle", "F3");
    builder.moduleId(moduleId)
        .label("F3")
        .behavior(pl::modmenu::ButtonBehavior::Click)
        .defaultVisible(true)
        .stylePreset(pl::modmenu::ButtonStylePreset::Accent)
        .styleColors(0x00000001u, 0x00000001u, 0x00000001u)
        .svgIcon(inactiveSvg.c_str(), false)
        .activeSvgIcon(activeSvg.c_str())
        .textColor(0xFFFFFFFFu)
        .activeTextColor(0xFF55FF55u)
        .sizeScale(0.95f, 0.95f)
        .onEvent([](std::string_view, pl::modmenu::ButtonEvent ev, float) {
            if (ev == pl::modmenu::ButtonEvent::Click && g_betterF3Mod) {
                if (!g_betterF3Mod->enabled) {
                    g_betterF3Mod->enabled = true;
                    g_betterF3Mod->onEnable();
                    g_betterF3Mod->setOverlayOpen(true);
                } else {
                    g_betterF3Mod->toggleOverlay();
                }
            }
        });
    (void)builder.registerButton();
    mButtonRegistered = true;
}

void BetterF3Module::onMenuRegistered() {
    registerMinecraftFont();
    registerOverlayButton();
}

void BetterF3Module::onEnable() {
    installNativeHooks();
    registerMinecraftFont();
    if (!mButtonRegistered) registerOverlayButton();
    mOverlayOpen.store(autoStart, std::memory_order_relaxed);
    mNativeCoordsMode.store(b3::safeNativeCoordsMode(nativeCoordsMode), std::memory_order_relaxed);
    mLastFrameTime = Clock::now();
    mFpsTracker.reset();
    bumpNativeCoordsMeshGeneration();
}

void BetterF3Module::onDisable() {
    mOverlayOpen.store(false, std::memory_order_relaxed);
    mAnimator.progress = 0.0f;
    clearOverlay();
    bumpNativeCoordsMeshGeneration();
}

bool BetterF3Module::onKeyEvent(int keyCode, bool down) {
    if (!down || keyCode != b3::kAndroidKeyCodeF3) return false;
    if (!enabled) return false;
    toggleOverlay();
    return true;
}

void BetterF3Module::toggleOverlay() {
    const bool next = !mOverlayOpen.load(std::memory_order_relaxed);
    mOverlayOpen.store(next, std::memory_order_relaxed);
    bumpNativeCoordsMeshGeneration();
}

void BetterF3Module::setOverlayOpen(bool open) {
    mOverlayOpen.store(open, std::memory_order_relaxed);
    bumpNativeCoordsMeshGeneration();
}

bool BetterF3Module::isOverlayOpen() const noexcept {
    return mOverlayOpen.load(std::memory_order_relaxed);
}

void BetterF3Module::setNativeCoordsMode(int mode) {
    nativeCoordsMode = b3::safeNativeCoordsMode(mode);
    mNativeCoordsMode.store(nativeCoordsMode, std::memory_order_relaxed);
    bumpNativeCoordsMeshGeneration();
}

bool BetterF3Module::shouldSuppressNativeCoords() const noexcept {
    const bool containerHidden = hideInContainer && mContainerOpen.load(std::memory_order_relaxed);
    const bool overlayVisible = enabled && mOverlayOpen.load(std::memory_order_relaxed) && !containerHidden;
    return b3::shouldSuppressNativeCoords(
        enabled,
        mNativeCoordsMode.load(std::memory_order_relaxed),
        overlayVisible);
}

b3::Config BetterF3Module::buildConfig() const {
    b3::Config cfg{};
    cfg.autoStart = autoStart;
    cfg.showF3Button = showF3Button;
    cfg.nativeCoordsMode = b3::safeNativeCoordsMode(nativeCoordsMode);
    cfg.shadowText = shadowText;
    cfg.spaceModules = spaceModules;
    cfg.enableAnimations = enableAnimations;
    cfg.animationSpeed = std::clamp(animationSpeed, 0.2f, 3.0f);
    cfg.fontScale = std::clamp(fontScale, 0.5f, 2.5f);
    cfg.backgroundColorRgb = b3::parseHexRgb(backgroundColor, b3::kColorDefaultBgRgb);
    cfg.backgroundOpacity = std::clamp(backgroundOpacity, 0.0f, 1.0f);
    cfg.hideInContainer = hideInContainer;
    cfg.memoryColorToggle = memoryColorToggle;
    cfg.showMinecraft = showMinecraft;
    cfg.showFps = showFps;
    cfg.showCoords = showCoords;
    cfg.showLocation = showLocation;
    cfg.showEntities = showEntities;
    cfg.showServer = showServer;
    cfg.showGraphics = showGraphics;
    cfg.showSystem = showSystem;
    cfg.showTarget = showTarget;
    return cfg;
}

b3::DebugSnapshot BetterF3Module::currentSnapshot() const {
    std::lock_guard lock(mSnapshotMutex);
    return mSnapshot;
}

void BetterF3Module::updateWorldSnapshot(const b3::DebugSnapshot& worldSnapshot) {
    std::lock_guard lock(mSnapshotMutex);
    // Preserve system & GPU telemetry across world tick refreshes.
    const std::string clockText = mSnapshot.clockText;
    const std::string osLabel = mSnapshot.osLabel;
    const std::uint64_t memUsedMb = mSnapshot.memUsedMb;
    const std::uint64_t memTotalMb = mSnapshot.memTotalMb;
    const std::uint64_t processRssMb = mSnapshot.processRssMb;
    const int cpuCores = mSnapshot.cpuCores;
    const std::string cpuModel = mSnapshot.cpuModel;
    const int displayW = mSnapshot.displayWidth;
    const int displayH = mSnapshot.displayHeight;
    const std::string gpuRenderer = mSnapshot.gpuRenderer;
    const std::string glVersion = mSnapshot.glVersion;

    mSnapshot = worldSnapshot;
    mSnapshot.clockText = clockText;
    mSnapshot.osLabel = osLabel;
    mSnapshot.memUsedMb = memUsedMb;
    mSnapshot.memTotalMb = memTotalMb;
    mSnapshot.processRssMb = processRssMb;
    mSnapshot.cpuCores = cpuCores;
    mSnapshot.cpuModel = cpuModel;
    mSnapshot.displayWidth = displayW;
    mSnapshot.displayHeight = displayH;
    mSnapshot.gpuRenderer = gpuRenderer;
    mSnapshot.glVersion = glVersion;
    mUseInjectedSnapshot = false;
}

void BetterF3Module::setSnapshotForTest(const b3::DebugSnapshot& snapshot) {
    std::lock_guard lock(mSnapshotMutex);
    mSnapshot = snapshot;
    mUseInjectedSnapshot = true;
}

void BetterF3Module::refreshSystemStatsLocked(b3::DebugSnapshot& snap) {
    const auto now = Clock::now();
    const float age = (mLastSystemRefresh.time_since_epoch().count() != 0)
        ? std::chrono::duration<float>(now - mLastSystemRefresh).count()
        : 99.0f;
    if (age >= 0.5f) {
        mLastSystemRefresh = now;
        snap.clockText = currentLocalClock();
        readLinuxMemory(snap.memUsedMb, snap.memTotalMb, snap.processRssMb);
        readCpuInfoOnce(snap.cpuCores, snap.cpuModel, snap.osLabel);
    }

    {
        std::lock_guard glLock(s_glInfoMutex);
        if (!s_gpuRenderer.empty()) snap.gpuRenderer = s_gpuRenderer;
        if (!s_glVersion.empty()) snap.glVersion = s_glVersion;
        if (s_viewportW > 0 && s_viewportH > 0) {
            snap.displayWidth = s_viewportW;
            snap.displayHeight = s_viewportH;
        }
    }
}

void BetterF3Module::clearOverlay() {
    if (!mOverlayDrawn || moduleId.empty()) return;
    std::vector<pl::modmenu::DrawCommand> empty;
    ::submitDrawCommands(moduleId, empty);
    mOverlayDrawn = false;
}

void BetterF3Module::onFrame() {
    captureGlInfoOnce();

    const auto now = Clock::now();
    float dt = 0.0166f;
    if (mLastFrameTime.time_since_epoch().count() != 0) {
        dt = std::chrono::duration<float>(now - mLastFrameTime).count();
    }
    mLastFrameTime = now;
    mFpsTracker.recordFrame(dt);

    const bool containerHidden = hideInContainer && mContainerOpen.load(std::memory_order_relaxed);
    const bool wantOpen = enabled && mOverlayOpen.load(std::memory_order_relaxed) && !containerHidden;

    const b3::Config cfg = buildConfig();
    const float eased = mAnimator.update(wantOpen, dt, cfg.enableAnimations, cfg.animationSpeed);
    if (!mAnimator.visible()) {
        clearOverlay();
        return;
    }

    if (moduleId.empty()) return;

    // Resolve overlay surface dimensions (preloader surface -> GL viewport -> 1920x1080 fallback).
    float surfW = 0.0f;
    float surfH = 0.0f;
    const auto surface = pl::modmenu::getHudSurfaceSize();
    if (surface.width > 16.0f && surface.height > 16.0f) {
        surfW = surface.width;
        surfH = surface.height;
    } else {
        std::lock_guard glLock(s_glInfoMutex);
        if (s_viewportW > 16 && s_viewportH > 16) {
            surfW = static_cast<float>(s_viewportW);
            surfH = static_cast<float>(s_viewportH);
        } else {
            surfW = 1920.0f;
            surfH = 1080.0f;
        }
    }

    b3::DebugSnapshot snap{};
    {
        std::lock_guard lock(mSnapshotMutex);
        if (!mUseInjectedSnapshot) {
            refreshSystemStatsLocked(mSnapshot);
            if (mSnapshot.minecraftVersion.empty()) {
                mSnapshot.minecraftVersion = bedrocktools::core::gamehooks::gameVersion();
                if (mSnapshot.minecraftVersion.empty()) mSnapshot.minecraftVersion = "1.26.60";
            }
            if (mSnapshot.displayWidth <= 0 || mSnapshot.displayHeight <= 0) {
                mSnapshot.displayWidth = static_cast<int>(std::lround(surfW));
                mSnapshot.displayHeight = static_cast<int>(std::lround(surfH));
            }
            mSnapshot.fps = mFpsTracker.currentFps();
            mSnapshot.onePercentLowFps = mFpsTracker.onePercentLowFps();
            mSnapshot.frameMs = mFpsTracker.frameMs();
        }
        snap = mSnapshot;
    }

    const auto leftLines = b3::buildLeftLines(snap, cfg);
    const auto rightLines = b3::buildRightLines(snap, cfg);
    const auto layout = b3::buildLayout(leftLines, rightLines, surfW, surfH, cfg, eased);

    std::vector<pl::modmenu::DrawCommand> cmds;
    cmds.reserve(layout.rects.size() + layout.texts.size());

    for (const auto& r : layout.rects) {
        pl::modmenu::DrawCommand cmd{};
        cmd.type = pl::modmenu::DrawCommandType::RectFilled;
        cmd.x = r.x;
        cmd.y = r.y;
        cmd.w = r.w;
        cmd.h = r.h;
        cmd.x3 = 0.0f;
        cmd.color = r.color;
        cmds.push_back(std::move(cmd));
    }

    const std::string fontId = mFontRegistered ? "minecraft" : "";
    for (const auto& t : layout.texts) {
        pl::modmenu::DrawCommand cmd{};
        cmd.type = pl::modmenu::DrawCommandType::Text;
        cmd.x = t.x;
        cmd.y = t.y;
        cmd.w = t.w;
        cmd.h = t.h;
        cmd.size = t.size;
        cmd.color = t.color;
        cmd.fontId = fontId;
        cmd.text = t.text;
        cmds.push_back(std::move(cmd));
    }

    ::submitDrawCommands(moduleId, cmds);
    mOverlayDrawn = true;
}

bool BetterF3Module::onMenuConfigChanged(std::string_view key, std::string_view value) {
    if (key == "autoStart") {
        autoStart = parseBoolString(value);
        return true;
    } else if (key == "showF3Button") {
        showF3Button = parseBoolString(value);
        registerOverlayButton();
        return true;
    } else if (key == "nativeCoords") {
        setNativeCoordsMode(b3::parseNativeCoordsRadio(value, nativeCoordsMode));
        return true;
    } else if (key == "shadowText") {
        shadowText = parseBoolString(value);
        return true;
    } else if (key == "spaceModules") {
        spaceModules = parseBoolString(value);
        return true;
    } else if (key == "enableAnimations") {
        enableAnimations = parseBoolString(value);
        return true;
    } else if (key == "animationSpeed") {
        animationSpeed = std::clamp(parseFloatOr(value, animationSpeed), 0.2f, 3.0f);
        return true;
    } else if (key == "fontScale") {
        fontScale = std::clamp(parseFloatOr(value, fontScale), 0.5f, 2.5f);
        return true;
    } else if (key == "backgroundColor") {
        backgroundColor = b3::formatHexRgb(b3::parseHexRgb(value, b3::kColorDefaultBgRgb));
        return true;
    } else if (key == "backgroundOpacity") {
        backgroundOpacity = std::clamp(parseFloatOr(value, backgroundOpacity), 0.0f, 1.0f);
        return true;
    } else if (key == "hideInContainer") {
        hideInContainer = parseBoolString(value);
        bumpNativeCoordsMeshGeneration();
        return true;
    } else if (key == "memoryColorToggle") {
        memoryColorToggle = parseBoolString(value);
        return true;
    } else if (key == "showMinecraft") {
        showMinecraft = parseBoolString(value);
        return true;
    } else if (key == "showFps") {
        showFps = parseBoolString(value);
        return true;
    } else if (key == "showCoords") {
        showCoords = parseBoolString(value);
        return true;
    } else if (key == "showLocation") {
        showLocation = parseBoolString(value);
        return true;
    } else if (key == "showEntities") {
        showEntities = parseBoolString(value);
        return true;
    } else if (key == "showServer") {
        showServer = parseBoolString(value);
        return true;
    } else if (key == "showGraphics") {
        showGraphics = parseBoolString(value);
        return true;
    } else if (key == "showSystem") {
        showSystem = parseBoolString(value);
        return true;
    } else if (key == "showTarget") {
        showTarget = parseBoolString(value);
        return true;
    }
    return false;
}

void BetterF3Module::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    j["autoStart"] = autoStart;
    j["showF3Button"] = showF3Button;
    j["nativeCoords"] = b3::nativeCoordsRadioValue(nativeCoordsMode);
    j["shadowText"] = shadowText;
    j["spaceModules"] = spaceModules;
    j["enableAnimations"] = enableAnimations;
    j["animationSpeed"] = animationSpeed;
    j["fontScale"] = fontScale;
    j["backgroundColor"] = backgroundColor;
    j["backgroundOpacity"] = backgroundOpacity;
    j["hideInContainer"] = hideInContainer;
    j["memoryColorToggle"] = memoryColorToggle;
    j["showMinecraft"] = showMinecraft;
    j["showFps"] = showFps;
    j["showCoords"] = showCoords;
    j["showLocation"] = showLocation;
    j["showEntities"] = showEntities;
    j["showServer"] = showServer;
    j["showGraphics"] = showGraphics;
    j["showSystem"] = showSystem;
    j["showTarget"] = showTarget;
}

void BetterF3Module::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    auto loadBool = [&](const char* k, bool& dst) {
        if (j.contains(k) && j[k].is_boolean()) dst = j[k].get<bool>();
    };
    auto loadFloat = [&](const char* k, float& dst, float lo, float hi) {
        if (!j.contains(k)) return;
        try {
            const float v = j[k].get<float>();
            if (std::isfinite(v)) dst = std::clamp(v, lo, hi);
        } catch (...) {
        }
    };

    loadBool("autoStart", autoStart);
    loadBool("showF3Button", showF3Button);
    if (j.contains("nativeCoords")) {
        if (j["nativeCoords"].is_string()) {
            setNativeCoordsMode(b3::parseNativeCoordsRadio(j["nativeCoords"].get<std::string>(), nativeCoordsMode));
        } else if (j["nativeCoords"].is_number_integer()) {
            setNativeCoordsMode(j["nativeCoords"].get<int>());
        }
    }
    loadBool("shadowText", shadowText);
    loadBool("spaceModules", spaceModules);
    loadBool("enableAnimations", enableAnimations);
    loadFloat("animationSpeed", animationSpeed, 0.2f, 3.0f);
    loadFloat("fontScale", fontScale, 0.5f, 2.5f);
    if (j.contains("backgroundColor") && j["backgroundColor"].is_string()) {
        backgroundColor = b3::formatHexRgb(b3::parseHexRgb(j["backgroundColor"].get<std::string>(), b3::kColorDefaultBgRgb));
    }
    loadFloat("backgroundOpacity", backgroundOpacity, 0.0f, 1.0f);
    loadBool("hideInContainer", hideInContainer);
    loadBool("memoryColorToggle", memoryColorToggle);

    loadBool("showMinecraft", showMinecraft);
    loadBool("showFps", showFps);
    loadBool("showCoords", showCoords);
    loadBool("showLocation", showLocation);
    loadBool("showEntities", showEntities);
    loadBool("showServer", showServer);
    loadBool("showGraphics", showGraphics);
    loadBool("showSystem", showSystem);
    loadBool("showTarget", showTarget);

    mOverlayOpen.store(autoStart, std::memory_order_relaxed);
    bumpNativeCoordsMeshGeneration();
}
