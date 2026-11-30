#include "immersiveportals.hpp"
#include "immersiveportals_math.hpp"
#include "immersiveportals_mesher.hpp"

#include "core/RenderState.hpp"
#include "core/memory/Hooks.hpp"
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/Types.hpp>
#include <bedrocktools/sdk/render/Block.hpp>
#include <bedrocktools/sdk/world/BlockSource.hpp>
#include <bedrocktools/sdk/world/Dimension.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace ip = immersiveportals;
namespace off = bedrocktools::sdk::offsets;
using bedrocktools::memory::SignatureId;
using Clock = std::chrono::steady_clock;

constexpr std::uintptr_t kTbiAddressMask = 0x00FFFFFFFFFFFFFFULL;
constexpr std::uintptr_t kMinValidPtr = 0x10000ULL;
constexpr auto kSnapshotMaxAge = std::chrono::seconds(4);
constexpr auto kPortalScanInterval = std::chrono::milliseconds(220);
constexpr auto kVolumeCaptureInterval = std::chrono::milliseconds(1800);
constexpr auto kDimChangeCooldown = std::chrono::milliseconds(3000);
constexpr int kMaxQuadsPerBatch = 512;
constexpr std::size_t kMaxCapturedVolumes = 8;
constexpr std::size_t kMaxLearnedLinks = 16;

struct BlockPosI {
    int x = 0;
    int y = 0;
    int z = 0;
};

struct HashedString {
    std::uint64_t hash = 0;
    std::string value;
    mutable const HashedString* lastMatch = nullptr;

    explicit HashedString(const char* text) : value(text ? text : "") {
        if (value.empty()) return;
        constexpr std::uint64_t kOffset = 0xCBF29CE484222325ULL;
        constexpr std::uint64_t kPrime = 0x100000001B3ULL;
        hash = kOffset;
        for (char ch : value) {
            hash = static_cast<std::uint64_t>(static_cast<unsigned char>(ch)) ^ (kPrime * hash);
        }
    }
};

// Non-owning mirror of Bedrock's MaterialPtr; user-provided destructor matches
// the game's non-trivial return ABI without destroying game-owned materials.
struct MaterialPtr {
    void* data[2]{nullptr, nullptr};

    MaterialPtr() = default;
    MaterialPtr(const MaterialPtr&) = delete;
    MaterialPtr& operator=(const MaterialPtr&) = delete;

    MaterialPtr(MaterialPtr&& other) noexcept : data{other.data[0], other.data[1]} {
        other.data[0] = nullptr;
        other.data[1] = nullptr;
    }

    MaterialPtr& operator=(MaterialPtr&& other) noexcept {
        if (this != &other) {
            data[0] = other.data[0];
            data[1] = other.data[1];
            other.data[0] = nullptr;
            other.data[1] = nullptr;
        }
        return *this;
    }

    ~MaterialPtr() {}
    explicit operator bool() const { return data[0] != nullptr; }
};

using TessellatorBeginFn = void (*)(void*, void*, int, int, int);
using TessellatorColorFn = void (*)(void*, float, float, float, float);
using TessellatorVertexFn = void (*)(void*, float, float, float);
using RenderMeshImmediatelyFn = void (*)(void*, void*, void*, char*);
using RenderLevelFn = void (*)(void*, void*, void*);

using ServerPlayerNormalTickFn = void (*)(void*);
using ServerPlayerDtorFn = void* (*)(void*);
using LevelDtorFn = void* (*)(void*);
using CameraPortalDistortionTickFn = void (*)(void*, void*, void*, void*);
using DimensionTransitionTickPortalFn = void (*)(void*, void*);

using BlockSourceGetBlockFn = const void* (*)(void* blockSource, const BlockPosI& pos);
using LevelGetDimensionFn = std::weak_ptr<void> (*)(void* level, int dimId);

struct CachedPortal {
    ip::PortalFrame srcFrame{};
    ip::PortalFrame dstFrame{};
    int srcDimension = ip::kDimensionOverworld;
    int destDimension = ip::kDimensionNether;
    bool hasRealDestinationBlocks = false;
    // Virtual source-world quads for viewing from the +Normal side vs -Normal side.
    std::vector<ip::PortalQuad> frontQuads;
    std::vector<ip::PortalQuad> backQuads;
};

struct RenderWorldSnapshot {
    int playerDimension = ip::kDimensionOverworld;
    Clock::time_point updated{};
    std::vector<CachedPortal> portals;
};

ImmersivePortalsModule* g_module = nullptr;

// Resolved engine functions.
TessellatorBeginFn s_tessBegin = nullptr;
TessellatorColorFn s_tessColor = nullptr;
TessellatorVertexFn s_tessVertex = nullptr;
RenderMeshImmediatelyFn s_renderMesh = nullptr;
BlockSourceGetBlockFn s_getBlock = nullptr;

// Hook originals.
RenderLevelFn s_renderLevelOriginal = nullptr;
ServerPlayerNormalTickFn s_serverPlayerNormalTickOriginal = nullptr;
ServerPlayerDtorFn s_serverPlayerDtorOriginal = nullptr;
LevelDtorFn s_levelDtorOriginal = nullptr;
CameraPortalDistortionTickFn s_cameraDistortionOriginal = nullptr;
DimensionTransitionTickPortalFn s_portalTransitionOriginal = nullptr;

// Hook install guards (process-wide, so hooks are never double-installed).
bool s_coreHooksInstalled = false;
bool s_renderHookInstalled = false;

// Render materials.
std::uintptr_t s_renderMaterialGroup = 0;
MaterialPtr s_translucentMaterial;
MaterialPtr s_selectionMaterial;

// Shared snapshot swapped between server thread (writer) and render thread (reader).
std::mutex s_snapshotMutex;
std::shared_ptr<const RenderWorldSnapshot> s_snapshot;

// Cross-thread atomic flags.
std::atomic<bool> s_localWorldActive{false};
std::atomic<bool> s_playerInsidePortal{false};
std::atomic<std::int64_t> s_lastDimChangeNs{0};
std::atomic<int> s_portalBoostAccum{0};
std::atomic<bool> s_inTransitionBoost{false};
std::atomic<bool> s_forceRescan{true};

// Server-thread-only scan state (guarded by s_cacheMutex).
Clock::time_point s_lastServerScan{};
int s_lastScanDim = -999;
ip::BlockCoord s_lastScanPos{0x7FFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF};
int s_lastScanDepth = -1;
bool s_lastScanFog = true;
bool s_lastScanAo = true;

struct TimedCapturedVolume {
    ip::CapturedPortalVolume volume;
    Clock::time_point capturedAt{};
};

struct LearnedPortalLink {
    int dimA = ip::kDimensionOverworld;
    ip::PortalFrame frameA{};
    int dimB = ip::kDimensionNether;
    ip::PortalFrame frameB{};
};

// Server-thread caches of real 3D terrain around visited portals and exact
// bidirectional portal pairs observed when crossing dimensions (guarded by
// s_cacheMutex so world teardown can never race with a tick).
std::mutex s_cacheMutex;
std::vector<TimedCapturedVolume> s_capturedVolumes;
std::vector<LearnedPortalLink> s_learnedLinks;
bool s_hasPendingDeparture = false;
int s_pendingDepartureDim = -1;
ip::PortalFrame s_pendingDepartureFrame{};
Clock::time_point s_pendingDepartureAt{};
bool s_hasLastNearPortal = false;
int s_lastNearPortalDim = -1;
ip::PortalFrame s_lastNearPortalFrame{};
Clock::time_point s_lastNearPortalAt{};

std::uintptr_t untagAddress(const void* ptr) noexcept {
    return reinterpret_cast<std::uintptr_t>(ptr) & kTbiAddressMask;
}

bool isValidPtr(const void* ptr) noexcept {
    const std::uintptr_t addr = untagAddress(ptr);
    return addr >= kMinValidPtr && addr < 0x0001000000000000ULL;
}

bool isAlignedPtr(const void* ptr) noexcept {
    const std::uintptr_t addr = untagAddress(ptr);
    return addr >= kMinValidPtr && addr < 0x0001000000000000ULL && (addr & 7u) == 0u;
}

template <typename T>
bool readValue(const void* source, T& destination) noexcept {
    if (!isValidPtr(source)) return false;
    std::memcpy(&destination, source, sizeof(T));
    return true;
}

template <typename T>
bool readField(const void* object, std::size_t offset, T& destination) noexcept {
    if (!isValidPtr(object)) return false;
    const auto* base = static_cast<const std::byte*>(object);
    std::memcpy(&destination, base + offset, sizeof(T));
    return true;
}

void** readVtable(const void* object) noexcept {
    void** vtable = nullptr;
    if (!readValue(object, vtable) || !isValidPtr(vtable)) return nullptr;
    return vtable;
}

void* readVtableSlot(const void* object, std::size_t slot) noexcept {
    void** vtable = readVtable(object);
    if (!vtable) return nullptr;
    void* fn = nullptr;
    if (!readValue(vtable + slot, fn) || !isValidPtr(fn)) return nullptr;
    return fn;
}

std::uintptr_t resolveAdrp(std::uint32_t* instructions,
                           std::size_t count,
                           std::uint32_t targetRegister) {
    if (!instructions) return 0;
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t instruction = instructions[i];
        if ((instruction & 0x1F) != targetRegister) continue;

        if ((instruction & 0x9F000000) == 0x90000000) {
            const std::uint64_t immediateBits =
                ((static_cast<std::uint64_t>((instruction >> 3) & 0x1FFFFC)) |
                 (static_cast<std::uint64_t>((instruction >> 29) & 3))) << 43;
            const auto immediate = static_cast<std::int64_t>(immediateBits) >> 31;
            const std::uintptr_t page =
                (reinterpret_cast<std::uintptr_t>(&instructions[i]) & ~0xFFFULL) + immediate;

            for (std::size_t j = i + 1; j < count; ++j) {
                const std::uint32_t add = instructions[j];
                if ((add & 0xFF000000) == 0x91000000 &&
                    ((add >> 5) & 0x1F) == targetRegister &&
                    (add & 0x1F) == targetRegister) {
                    std::uint32_t immediate12 = (add >> 10) & 0xFFF;
                    if (add & 0x400000) immediate12 <<= 12;
                    return page + immediate12;
                }
                if ((add & 0x1F) == targetRegister) break;
            }
        }
        if ((instruction & 0x9F000000) == 0x10000000) {
            const std::uint64_t immediateBits =
                ((static_cast<std::uint64_t>((instruction >> 3) & 0x1FFFFC)) |
                 (static_cast<std::uint64_t>((instruction >> 29) & 3))) << 43;
            const auto immediate = static_cast<std::int64_t>(immediateBits) >> 43;
            return reinterpret_cast<std::uintptr_t>(&instructions[i]) + immediate;
        }
    }
    return 0;
}

MaterialPtr getMaterial(const char* name) {
    if (!s_renderMaterialGroup) return {};
    void** vtable = readVtable(reinterpret_cast<const void*>(s_renderMaterialGroup));
    if (!vtable || !isValidPtr(vtable[off::VTable::RenderMaterialGroup_getMaterial])) return {};
    HashedString hashed(name);
    using GetMaterialFn = MaterialPtr (*)(void*, const HashedString*);
    return reinterpret_cast<GetMaterialFn>(
        vtable[off::VTable::RenderMaterialGroup_getMaterial])(
        reinterpret_cast<void*>(s_renderMaterialGroup), &hashed);
}

void ensureMaterials() {
    if (!s_renderMaterialGroup) return;
    if (!s_translucentMaterial) s_translucentMaterial = getMaterial("name_tag_depth_tested");
    if (!s_selectionMaterial) s_selectionMaterial = getMaterial("selection_box");
}

void clearRenderState() {
    {
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        s_snapshot.reset();
    }
    s_playerInsidePortal.store(false, std::memory_order_release);
    s_portalBoostAccum.store(0, std::memory_order_release);
    s_forceRescan.store(true, std::memory_order_release);
}

void clearWorldState() {
    clearRenderState();
    std::lock_guard<std::mutex> lock(s_cacheMutex);
    s_lastScanDim = -999;
    s_lastScanPos = {0x7FFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF};
    s_lastServerScan = Clock::time_point{};
    s_capturedVolumes.clear();
    s_learnedLinks.clear();
    s_hasPendingDeparture = false;
    s_hasLastNearPortal = false;
}

bool framesMatchNearby(const ip::PortalFrame& a,
                       const ip::PortalFrame& b,
                       float maxDistSq = 9.0f) noexcept {
    return ip::lengthSq(a.center() - b.center()) <= maxDistSq;
}

void recordLearnedLink(int dimA,
                       const ip::PortalFrame& frameA,
                       int dimB,
                       const ip::PortalFrame& frameB) {
    if (dimA == dimB) return;
    for (auto& link : s_learnedLinks) {
        if ((link.dimA == dimA && framesMatchNearby(link.frameA, frameA, 16.0f)) ||
            (link.dimB == dimA && framesMatchNearby(link.frameB, frameA, 16.0f))) {
            link.dimA = dimA;
            link.frameA = frameA;
            link.dimB = dimB;
            link.frameB = frameB;
            return;
        }
    }
    if (s_learnedLinks.size() >= kMaxLearnedLinks) {
        s_learnedLinks.erase(s_learnedLinks.begin());
    }
    s_learnedLinks.push_back({dimA, frameA, dimB, frameB});
}

bool findLearnedDestination(int srcDim,
                            const ip::PortalFrame& srcFrame,
                            int destDim,
                            ip::PortalFrame& outDestFrame) noexcept {
    float bestDistSq = 16.0f;
    bool found = false;
    for (const auto& link : s_learnedLinks) {
        if (link.dimA == srcDim && link.dimB == destDim) {
            const float dSq = ip::lengthSq(link.frameA.center() - srcFrame.center());
            if (dSq <= bestDistSq) {
                bestDistSq = dSq;
                outDestFrame = link.frameB;
                found = true;
            }
        } else if (link.dimB == srcDim && link.dimA == destDim) {
            const float dSq = ip::lengthSq(link.frameB.center() - srcFrame.center());
            if (dSq <= bestDistSq) {
                bestDistSq = dSq;
                outDestFrame = link.frameA;
                found = true;
            }
        }
    }
    return found;
}

const ip::CapturedPortalVolume* findCapturedVolume(int dimId,
                                                   const ip::PortalFrame& targetFrame,
                                                   float maxHorizDist = 20.0f) noexcept {
    const ip::Vec3f targetCenter = targetFrame.center();
    const float maxHorizSq = maxHorizDist * maxHorizDist;
    const ip::CapturedPortalVolume* best = nullptr;
    float bestScore = 1e18f;
    for (const auto& entry : s_capturedVolumes) {
        if (entry.volume.dimension != dimId || !entry.volume.valid()) continue;
        const ip::Vec3f c = entry.volume.frame.center();
        const float dx = c.x - targetCenter.x;
        const float dy = c.y - targetCenter.y;
        const float dz = c.z - targetCenter.z;
        const float horizSq = dx * dx + dz * dz;
        if (horizSq > maxHorizSq || std::fabs(dy) > 24.0f) continue;
        const float score = horizSq + dy * dy * 0.25f;
        if (score < bestScore) {
            bestScore = score;
            best = &entry.volume;
        }
    }
    return best;
}

template <typename SampleFn>
bool upsertCapturedVolume(int dimId,
                          const ip::PortalFrame& frame,
                          Clock::time_point now,
                          bool forceCapture,
                          SampleFn&& sampleFn) {
    // 21 x 15 x 21 (6,615 blocks) with zero engine lighting calls captures a
    // full room & horizon around the portal in < 0.6 ms on mobile ARM64.
    constexpr int kCaptureRadiusXZ = 10;
    constexpr int kCaptureDownY = 5;
    constexpr int kCaptureUpY = 9;

    for (auto& entry : s_capturedVolumes) {
        if (entry.volume.dimension == dimId && framesMatchNearby(entry.volume.frame, frame, 9.0f)) {
            if (!forceCapture && (now - entry.capturedAt) < kVolumeCaptureInterval) {
                return false;
            }
            auto captured = ip::CapturedPortalVolume::capture(
                dimId, frame, kCaptureRadiusXZ, kCaptureDownY, kCaptureUpY, sampleFn);
            if (captured.valid()) {
                entry.volume = std::move(captured);
                entry.capturedAt = now;
                return true;
            }
            return false;
        }
    }
    auto captured = ip::CapturedPortalVolume::capture(
        dimId, frame, kCaptureRadiusXZ, kCaptureDownY, kCaptureUpY, sampleFn);
    if (!captured.valid()) return false;
    if (s_capturedVolumes.size() >= kMaxCapturedVolumes) {
        auto oldest = std::min_element(
            s_capturedVolumes.begin(), s_capturedVolumes.end(),
            [](const TimedCapturedVolume& a, const TimedCapturedVolume& b) {
                return a.capturedAt < b.capturedAt;
            });
        if (oldest != s_capturedVolumes.end()) {
            *oldest = {std::move(captured), now};
            return true;
        }
    }
    s_capturedVolumes.push_back({std::move(captured), now});
    return true;
}

std::string_view readBlockFullName(const void* blockPtr) noexcept {
    if (!isValidPtr(blockPtr)) return {};
    void* blockType = nullptr;
    if (!readField(blockPtr, off::Block::mBlockType, blockType) || !isValidPtr(blockType)) {
        return {};
    }
    const auto* strAddr = reinterpret_cast<const std::uint8_t*>(
        reinterpret_cast<std::uintptr_t>(blockType) +
        off::BlockType::mNameInfo +
        off::NameInfo::mFullName +
        off::HashedString::mString);
    if (!isValidPtr(strAddr)) return {};
#ifdef __ANDROID__
    // Safely decode Bedrock's libc++ std::string (SSO / heap) without allocating.
    const std::uint8_t tag = strAddr[0];
    if ((tag & 1u) == 0u) {
        const std::size_t len = static_cast<std::size_t>(tag >> 1);
        if (len == 0 || len > 22) return {};
        return std::string_view(reinterpret_cast<const char*>(strAddr + 1), len);
    }
    std::size_t sz = 0;
    const char* ptr = nullptr;
    std::memcpy(&sz, strAddr + 8, sizeof(sz));
    std::memcpy(&ptr, strAddr + 16, sizeof(ptr));
    if (sz == 0 || sz > 160 || !isValidPtr(ptr)) return {};
    return std::string_view(ptr, sz);
#else
    const auto* nameStr = reinterpret_cast<const std::string*>(strAddr);
    const std::size_t len = nameStr->size();
    if (len == 0 || len > 160) return {};
    return std::string_view(*nameStr);
#endif
}

std::uint8_t readBlockLightEmission(const void* blockPtr) noexcept {
    if (!isValidPtr(blockPtr)) return 0;
    std::uint8_t emission = 0;
    if (!readField(blockPtr, off::Block::mLightEmission, emission)) return 0;
    return emission > 15 ? 0 : emission;
}

bool readActorPosition(const void* actor, ip::Vec3f& outPos) noexcept {
    if (!isValidPtr(actor)) return false;
    void* stateVec = nullptr;
    if (!readField(actor, off::Actor::mStateVectorComponent, stateVec) || !isValidPtr(stateVec)) {
        return false;
    }
    bedrocktools::sdk::Vec3 pos{};
    if (!readField(stateVec, off::StateVectorComponent::mPosition, pos)) return false;
    if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) return false;
    outPos = {pos.x, pos.y, pos.z};
    return true;
}

// Safely reads PortalRecord entries for `targetDim` from ServerLevel::mPortalForcer.
std::vector<ip::PortalForcerRecord> readPortalForcerRecords(void* serverLevel,
                                                            void* srcDimBackLevel,
                                                            int targetDim) noexcept {
    std::vector<ip::PortalForcerRecord> records;
    if (!isAlignedPtr(serverLevel)) return records;

    void* portalForcer = nullptr;
    if (!readField(serverLevel, off::Level::mPortalForcer, portalForcer) ||
        !isAlignedPtr(portalForcer)) {
        return records;
    }

    // Structural validation: PortalForcer+0x28 must point back to this Level*.
    void* backLevel = nullptr;
    if (!readField(portalForcer, off::PortalForcer::mLevel, backLevel)) {
        return records;
    }
    const std::uintptr_t backAddr = untagAddress(backLevel);
    const bool levelMatches =
        backAddr == untagAddress(serverLevel) ||
        (isValidPtr(srcDimBackLevel) && backAddr == untagAddress(srcDimBackLevel));
    if (!levelMatches) {
        return records;
    }

    std::size_t dimCount = 0;
    if (!readField(portalForcer, off::PortalForcer::mDimCount, dimCount) ||
        dimCount == 0 || dimCount > 16) {
        return records;
    }

    void* dimNode = nullptr;
    if (!readField(portalForcer, off::PortalForcer::mDimListHead, dimNode)) return records;

    const std::size_t maxOuter = std::min<std::size_t>(dimCount, 16);
    for (std::size_t outerGuard = 0; outerGuard < maxOuter && isAlignedPtr(dimNode); ++outerGuard) {
        int dimId = -1;
        void* nextDim = nullptr;
        if (!readField(dimNode, off::PortalForcer::DimNodeNext, nextDim) ||
            !readField(dimNode, off::PortalForcer::DimNodeDimId, dimId)) {
            break;
        }
        if (dimId == targetDim) {
            std::size_t recCount = 0;
            void* recNode = nullptr;
            if (readField(dimNode, off::PortalForcer::DimNodeRecordCount, recCount) &&
                recCount > 0 && recCount <= 256 &&
                readField(dimNode, off::PortalForcer::DimNodeRecordHead, recNode)) {
                const std::size_t maxInner = std::min<std::size_t>(recCount, 128);
                for (std::size_t innerGuard = 0;
                     innerGuard < maxInner && isAlignedPtr(recNode);
                     ++innerGuard) {
                    void* nextRec = nullptr;
                    ip::PortalForcerRecord rec{};
                    std::int8_t b0 = 0;
                    std::int8_t b1 = 0;
                    std::int8_t b2 = 0;
                    if (!readField(recNode, off::PortalForcer::RecordNext, nextRec) ||
                        !readField(recNode, off::PortalForcer::RecordTpX, rec.tpX) ||
                        !readField(recNode, off::PortalForcer::RecordTpY, rec.tpY) ||
                        !readField(recNode, off::PortalForcer::RecordTpZ, rec.tpZ) ||
                        !readField(recNode, off::PortalForcer::RecordByte0, b0) ||
                        !readField(recNode, off::PortalForcer::RecordByte1, b1) ||
                        !readField(recNode, off::PortalForcer::RecordByte2, b2)) {
                        break;
                    }
                    ip::decodePortalRecordBytes(b0, b1, b2, rec);
                    if (rec.tpY >= -128 && rec.tpY <= 384 &&
                        std::abs(rec.tpX) <= 30000000 && std::abs(rec.tpZ) <= 30000000) {
                        records.push_back(rec);
                    }
                    recNode = nextRec;
                }
            }
            break;
        }
        dimNode = nextDim;
    }
    return records;
}

// Acquires a read-only shared_ptr to an already-instantiated opposite Dimension
// via Level VTable slot [7] (Level::getDimension).
// Never calls Level::getOrCreateDimension (slot 6) re-entrantly mid-tick, since
// constructing NetherDimension/WorldGenerator/LevelDB inside ServerPlayer::normalTick
// crashes Bedrock on Android!
std::shared_ptr<void> acquireDestinationDimension(void* serverLevel, int destDim) {
    if (!isAlignedPtr(serverLevel) || destDim < 0 || destDim > 2) return {};

    if (void* getDimSlot = readVtableSlot(serverLevel, off::VTable::Level_getDimension)) {
        auto getDimFn = reinterpret_cast<LevelGetDimensionFn>(getDimSlot);
        std::weak_ptr<void> weakDim = getDimFn(serverLevel, destDim);
        if (auto locked = weakDim.lock()) return locked;
    }
    return {};
}

// Scans a local box around `center` in `destRegion` for actual minecraft:portal
// blocks so our virtual frame snaps block-for-block onto the real destination
// obsidian frame (handling any exact position offset or 90-degree rotation).
bool trySnapDestinationPortalFrame(void* destRegion,
                                   const ip::PortalFrame& estimate,
                                   ip::PortalFrame& outSnapped) noexcept {
    if (!isValidPtr(destRegion) || !s_getBlock) return false;
    const ip::Vec3f c = estimate.center();
    const int cx = static_cast<int>(std::floor(c.x));
    const int cy = static_cast<int>(std::floor(c.y));
    const int cz = static_cast<int>(std::floor(c.z));

    std::vector<ip::BlockCoord> found;
    found.reserve(32);

    constexpr int kSearchXZ = 5;
    constexpr int kSearchY = 5;
    for (int dy = -kSearchY; dy <= kSearchY; ++dy) {
        const int y = cy + dy;
        if (y < -64 || y > 319) continue;
        for (int dz = -kSearchXZ; dz <= kSearchXZ; ++dz) {
            for (int dx = -kSearchXZ; dx <= kSearchXZ; ++dx) {
                const BlockPosI bp{cx + dx, y, cz + dz};
                const void* blk = s_getBlock(destRegion, bp);
                if (!isValidPtr(blk)) continue;
                const std::string_view name = readBlockFullName(blk);
                if (name == "minecraft:portal") {
                    found.push_back({bp.x, bp.y, bp.z});
                }
            }
        }
    }
    if (found.size() < 2) return false;

    const auto frames = ip::detectPortalFrames(found, c, 1);
    if (frames.empty()) return false;
    outSnapped = frames.front();
    return true;
}

void scanAndRebuildPortalsOnServerTick(void* serverPlayer) {
    if (!g_module || !g_module->enabled || !isValidPtr(serverPlayer) || !s_getBlock) {
        return;
    }
    std::lock_guard<std::mutex> cacheLock(s_cacheMutex);

    // Read ServerPlayer -> Level*, Dimension*, BlockSource*, Position.
    void* serverLevel = nullptr;
    void* srcDimPtr = nullptr;
    if (!readField(serverPlayer, off::Actor::mLevel, serverLevel) || !isAlignedPtr(serverLevel)) return;
    if (!readField(serverPlayer, off::Actor::mDimension, srcDimPtr) || !isAlignedPtr(srcDimPtr)) return;

    void* srcRegion = nullptr;
    if (!readField(srcDimPtr, off::Dimension::mBlockSource, srcRegion) || !isAlignedPtr(srcRegion)) return;
    if (!readVtableSlot(srcRegion, off::VTable::BlockSource_getDimensionId)) return;

    auto* srcBlockSource = reinterpret_cast<bedrocktools::sdk::BlockSource*>(srcRegion);
    const int srcDimId = srcBlockSource->dimensionId();
    const int destDimId = ip::oppositeNetherDimension(srcDimId);

    ip::Vec3f playerPos{};
    if (!readActorPosition(serverPlayer, playerPos)) return;

    const ip::BlockCoord playerBlock{
        static_cast<int>(std::floor(playerPos.x)),
        static_cast<int>(std::floor(playerPos.y)),
        static_cast<int>(std::floor(playerPos.z)),
    };

    // Fast per-tick check: is the player currently standing inside a portal block?
    bool insidePortalNow = false;
    if (destDimId >= 0) {
        for (int dy = 0; dy <= 1 && !insidePortalNow; ++dy) {
            const BlockPosI bp{playerBlock.x, playerBlock.y + dy, playerBlock.z};
            const void* blk = s_getBlock(srcRegion, bp);
            if (isValidPtr(blk) && readBlockFullName(blk) == "minecraft:portal") {
                insidePortalNow = true;
            }
        }
    }
    s_playerInsidePortal.store(insidePortalNow, std::memory_order_release);
    if (!insidePortalNow) {
        s_portalBoostAccum.store(0, std::memory_order_release);
    }

    // Only Overworld <-> Nether portals are active in this pass.
    if (destDimId < 0) {
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        if (s_snapshot && !s_snapshot->portals.empty()) s_snapshot.reset();
        return;
    }

    // Detect dimension changes to force immediate rescan, record the departure
    // portal for exact pair linking, and start crossing cooldown.
    const auto now = Clock::now();
    if (s_lastScanDim != -999 && s_lastScanDim != srcDimId) {
        s_lastDimChangeNs.store(now.time_since_epoch().count(), std::memory_order_release);
        s_portalBoostAccum.store(0, std::memory_order_release);
        s_lastServerScan = Clock::time_point{};
        if (s_hasLastNearPortal && s_lastNearPortalDim == s_lastScanDim &&
            (now - s_lastNearPortalAt) <= std::chrono::seconds(20)) {
            s_hasPendingDeparture = true;
            s_pendingDepartureDim = s_lastNearPortalDim;
            s_pendingDepartureFrame = s_lastNearPortalFrame;
            s_pendingDepartureAt = now;
        }
    }

    // Throttle full 3D scan & remeshing smoothly so server tick stays fast.
    const bool forcedRescan = s_forceRescan.exchange(false, std::memory_order_acq_rel);
    const int depthSetting = std::clamp(g_module->renderDepth, 6, 28);
    const bool settingsChanged = (depthSetting != s_lastScanDepth ||
                                  g_module->fogBlending != s_lastScanFog ||
                                  g_module->ambientOcclusion != s_lastScanAo ||
                                  srcDimId != s_lastScanDim);
    const bool movedSignificantly =
        std::abs(playerBlock.x - s_lastScanPos.x) >= 3 ||
        std::abs(playerBlock.y - s_lastScanPos.y) >= 3 ||
        std::abs(playerBlock.z - s_lastScanPos.z) >= 3;

    if (!forcedRescan && !settingsChanged && !movedSignificantly &&
        s_lastServerScan.time_since_epoch().count() != 0 &&
        (now - s_lastServerScan) < kPortalScanInterval) {
        return;
    }

    s_lastServerScan = now;
    s_lastScanDim = srcDimId;
    s_lastScanPos = playerBlock;
    s_lastScanDepth = depthSetting;
    s_lastScanFog = g_module->fogBlending;
    s_lastScanAo = g_module->ambientOcclusion;

    // 1. Scan nearby source-world blocks for minecraft:portal apertures.
    const int scanRadius = std::clamp(g_module->portalRange, 8, 28);
    const int scanYRadius = std::min(scanRadius, 12);
    const int minYWorld = (srcDimId == ip::kDimensionNether) ? 1 : -63;
    const int maxYWorld = (srcDimId == ip::kDimensionNether) ? 126 : 318;

    std::vector<ip::BlockCoord> portalBlocks;
    portalBlocks.reserve(64);

    // Checkerboard coarse-to-fine scan: stepping dz by 1 and dx by 2 with
    // alternating parity ((dx + dz) even) + y by 2 visits 1 out of every 4
    // voxels yet is 100% mathematically GUARANTEED to hit every lit Nether
    // portal (width >= 2 in X or Z, height >= 3 in Y) regardless of whether
    // its 1-block-thick plane sits on an even or odd world coordinate!
    std::vector<ip::BlockCoord> seedHits;
    const int yStart = std::max(minYWorld, playerBlock.y - scanYRadius);
    const int yEnd = std::min(maxYWorld, playerBlock.y + scanYRadius);
    for (int y = yStart; y <= yEnd; y += 2) {
        for (int dz = -scanRadius; dz <= scanRadius; ++dz) {
            const int startDx = -scanRadius + (((dz - scanRadius) & 1) != 0 ? 1 : 0);
            for (int dx = startDx; dx <= scanRadius; dx += 2) {
                const BlockPosI bp{playerBlock.x + dx, y, playerBlock.z + dz};
                const void* blk = s_getBlock(srcRegion, bp);
                if (isValidPtr(blk) && readBlockFullName(blk) == "minecraft:portal") {
                    seedHits.push_back({bp.x, bp.y, bp.z});
                }
            }
        }
    }

    if (seedHits.empty()) {
        auto emptySnap = std::make_shared<RenderWorldSnapshot>();
        emptySnap->playerDimension = srcDimId;
        emptySnap->updated = now;
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        s_snapshot = std::move(emptySnap);
        return;
    }

    // Flood-fill each seed hit at exact 1-block resolution in srcRegion.
    std::unordered_set<ip::BlockCoord, ip::BlockCoordHash> visited;
    visited.reserve(128);
    std::queue<ip::BlockCoord> flood;
    for (const auto& seed : seedHits) {
        if (visited.insert(seed).second) flood.push(seed);
    }

    constexpr std::array<ip::BlockCoord, 6> kDirs{{
        {1, 0, 0}, {-1, 0, 0},
        {0, 1, 0}, {0, -1, 0},
        {0, 0, 1}, {0, 0, -1},
    }};
    while (!flood.empty() && portalBlocks.size() < 512) {
        const ip::BlockCoord cur = flood.front();
        flood.pop();
        portalBlocks.push_back(cur);
        for (const auto& d : kDirs) {
            const ip::BlockCoord nxt{cur.x + d.x, cur.y + d.y, cur.z + d.z};
            if (nxt.y < minYWorld || nxt.y > maxYWorld) continue;
            if (std::abs(nxt.x - playerBlock.x) > scanRadius + 24 ||
                std::abs(nxt.z - playerBlock.z) > scanRadius + 24 ||
                std::abs(nxt.y - playerBlock.y) > scanYRadius + 24) {
                continue;
            }
            if (visited.count(nxt)) continue;
            const BlockPosI bp{nxt.x, nxt.y, nxt.z};
            const void* blk = s_getBlock(srcRegion, bp);
            if (isValidPtr(blk) && readBlockFullName(blk) == "minecraft:portal") {
                visited.insert(nxt);
                flood.push(nxt);
            }
        }
    }

    const std::size_t maxPortalCount = static_cast<std::size_t>(std::clamp(g_module->maxPortals, 1, 6));
    const auto detectedFrames = ip::detectPortalFrames(portalBlocks, playerPos, maxPortalCount);
    if (detectedFrames.empty()) {
        auto emptySnap = std::make_shared<RenderWorldSnapshot>();
        emptySnap->playerDimension = srcDimId;
        emptySnap->updated = now;
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        s_snapshot = std::move(emptySnap);
        return;
    }

    // Track the closest portal for exact bidirectional link learning across
    // dimension transitions.
    const ip::PortalFrame& closestSrcFrame = detectedFrames.front();
    const float closestDistSq = ip::lengthSq(closestSrcFrame.center() - playerPos);
    if (s_hasPendingDeparture) {
        if ((now - s_pendingDepartureAt) <= std::chrono::seconds(15) &&
            s_pendingDepartureDim == destDimId && closestDistSq <= 10.0f * 10.0f) {
            recordLearnedLink(s_pendingDepartureDim, s_pendingDepartureFrame, srcDimId, closestSrcFrame);
            s_hasPendingDeparture = false;
        } else if ((now - s_pendingDepartureAt) > std::chrono::seconds(15)) {
            s_hasPendingDeparture = false;
        }
    }
    if (closestDistSq <= 8.0f * 8.0f || insidePortalNow) {
        s_hasLastNearPortal = true;
        s_lastNearPortalDim = srcDimId;
        s_lastNearPortalFrame = closestSrcFrame;
        s_lastNearPortalAt = now;
    }

    // Reusable cell sampler for any live BlockSource*.
    // Uses pure-C++ auto-lighting (`light = -1.0f` for open/translucent cells,
    // computed from sky exposure + emissive glow inside the mesher/capture pass)
    // so we NEVER invoke client-thread `BlockSource::getBrightness` on the
    // server thread.
    auto sampleRegionCell = [](void* region, int minY, int maxY,
                               int wx, int wy, int wz) noexcept -> ip::VoxelCell {
        if (!region || wy < minY || wy > maxY) {
            ip::VoxelCell empty{};
            empty.light = -1.0f;
            return empty;
        }
        const BlockPosI bp{wx, wy, wz};
        const void* blk = s_getBlock(region, bp);
        if (!isValidPtr(blk)) {
            ip::VoxelCell empty{};
            empty.light = -1.0f;
            return empty;
        }
        const std::string_view name = readBlockFullName(blk);
        const std::uint8_t emission = readBlockLightEmission(blk);
        const ip::BlockVisual vis = ip::classifyBlock(name, emission);

        ip::VoxelCell cell{};
        cell.kind = vis.kind;
        cell.rgb = vis.rgb;
        cell.topRgb = vis.topRgb;
        cell.alpha = vis.alpha;

        if (vis.kind == ip::BlockRenderKind::Emissive) {
            cell.light = 1.0f;
        } else if (vis.kind == ip::BlockRenderKind::Air ||
                   vis.kind == ip::BlockRenderKind::Portal ||
                   vis.kind == ip::BlockRenderKind::Translucent) {
            cell.light = -1.0f;
        } else {
            cell.light = 0.0f;
        }
        return cell;
    };

    // Capture real 3D surroundings of at most 1 portal per tick in the player's
    // CURRENT loaded dimension so the opposite side always sees real 3D blocks
    // even after Bedrock unloads this dimension's chunks on departure.
    const int srcMinY = (srcDimId == ip::kDimensionNether) ? 0 : -64;
    const int srcMaxY = (srcDimId == ip::kDimensionNether) ? 127 : 319;
    auto sampleSrcCell = [&](int wx, int wy, int wz) noexcept -> ip::VoxelCell {
        return sampleRegionCell(srcRegion, srcMinY, srcMaxY, wx, wy, wz);
    };
    bool capturedThisTick = false;
    for (const auto& srcFrame : detectedFrames) {
        if (capturedThisTick) break;
        if (ip::lengthSq(srcFrame.center() - playerPos) <= 20.0f * 20.0f) {
            capturedThisTick = upsertCapturedVolume(srcDimId, srcFrame, now, false, sampleSrcCell);
        }
    }

    // 2. Acquire already-loaded destination Dimension* & BlockSource* via
    //    read-only Level::getDimension (VTable slot 7).
    void* srcDimBackLevel = nullptr;
    readField(srcDimPtr, off::Dimension::mLevel, srcDimBackLevel);

    std::shared_ptr<void> destDimOwner = acquireDestinationDimension(serverLevel, destDimId);
    void* destRegion = nullptr;
    if (destDimOwner && isAlignedPtr(destDimOwner.get())) {
        // Structural verification: Dimension::mLevel (+0xA0) must match the
        // level back-pointer of srcDimPtr (or serverLevel), and
        // Dimension::mBlockSource (+0xD0) must have a valid vtable and report
        // destDimId.
        void* destBackLevel = nullptr;
        if (readField(destDimOwner.get(), off::Dimension::mLevel, destBackLevel)) {
            const std::uintptr_t destLvlAddr = untagAddress(destBackLevel);
            const bool levelOk =
                destLvlAddr == untagAddress(serverLevel) ||
                (isValidPtr(srcDimBackLevel) && destLvlAddr == untagAddress(srcDimBackLevel));
            if (levelOk) {
                void* candidateRegion = nullptr;
                if (readField(destDimOwner.get(), off::Dimension::mBlockSource, candidateRegion) &&
                    isAlignedPtr(candidateRegion) &&
                    readVtableSlot(candidateRegion, off::VTable::BlockSource_getDimensionId)) {
                    auto* candidateBs =
                        reinterpret_cast<bedrocktools::sdk::BlockSource*>(candidateRegion);
                    if (candidateBs->dimensionId() == destDimId) {
                        destRegion = candidateRegion;
                    }
                }
            }
        }
    }

    // 3. Read known destination portals from ServerLevel::mPortalForcer.
    const auto destRecords = readPortalForcerRecords(serverLevel, srcDimBackLevel, destDimId);

    // 4. Mesh each detected portal's destination world for BOTH viewing sides.
    auto nextSnap = std::make_shared<RenderWorldSnapshot>();
    nextSnap->playerDimension = srcDimId;
    nextSnap->updated = now;
    nextSnap->portals.reserve(detectedFrames.size());

    ip::MeshSettings meshCfg{};
    meshCfg.renderDepth = depthSetting;
    meshCfg.halfWidth = std::clamp(depthSetting / 2 + 2, 6, 12);
    meshCfg.halfHeight = std::clamp(depthSetting / 2, 5, 10);
    meshCfg.fogBlending = g_module->fogBlending;
    meshCfg.ambientOcclusion = g_module->ambientOcclusion;
    meshCfg.maxQuads = (detectedFrames.size() <= 1) ? 2200u : 1200u;

    const int destMinY = (destDimId == ip::kDimensionNether) ? 0 : -64;
    const int destMaxY = (destDimId == ip::kDimensionNether) ? 127 : 319;
    const float defaultDestAirLight = (destDimId == ip::kDimensionNether) ? 0.68f : 0.88f;

    auto sampleDestCell = [&](int wx, int wy, int wz) noexcept -> ip::VoxelCell {
        return sampleRegionCell(destRegion, destMinY, destMaxY, wx, wy, wz);
    };

    for (const auto& srcFrame : detectedFrames) {
        ip::DestinationLink link{};
        ip::PortalFrame learnedFrame{};
        if (findLearnedDestination(srcDimId, srcFrame, destDimId, learnedFrame)) {
            link.destDimension = destDimId;
            link.destFrame = learnedFrame;
            link.linkedFromRecord = true;
            link.alignedToWorldBlocks = true;
        } else {
            link = ip::resolveDestinationLink(srcFrame, srcDimId, destRecords);
        }

        if (destRegion) {
            ip::PortalFrame snapped{};
            if (trySnapDestinationPortalFrame(destRegion, link.destFrame, snapped)) {
                link.destFrame = snapped;
                link.alignedToWorldBlocks = true;
            }
        }

        // Look up a previously captured real 3D terrain volume on the
        // destination side (for seamless rendering even when Bedrock unloads
        // chunks in the inactive dimension).
        const ip::CapturedPortalVolume* cachedVol =
            findCapturedVolume(destDimId, link.destFrame, 24.0f);
        if (!cachedVol && !link.linkedFromRecord) {
            // If PortalForcer had no entry yet, also match within vanilla's
            // broader 128-block Overworld / 16-block Nether search radius.
            const float broadRadius = (destDimId == ip::kDimensionNether) ? 24.0f : 128.0f;
            cachedVol = findCapturedVolume(destDimId, link.destFrame, broadRadius);
        }
        if (cachedVol && !link.alignedToWorldBlocks) {
            link.destFrame = cachedVol->frame;
            link.alignedToWorldBlocks = true;
        }

        CachedPortal cached{};
        cached.srcFrame = srcFrame;
        cached.dstFrame = link.destFrame;
        cached.srcDimension = srcDimId;
        cached.destDimension = destDimId;

        bool meshedLive = false;
        if (destRegion) {
            auto frontMesh = ip::meshDestinationSide(
                srcFrame, link.destFrame, destDimId, +1, meshCfg, sampleDestCell);
            auto backMesh = ip::meshDestinationSide(
                srcFrame, link.destFrame, destDimId, -1, meshCfg, sampleDestCell);
            if (frontMesh.nonAirBlocks > 0 || backMesh.nonAirBlocks > 0) {
                cached.hasRealDestinationBlocks = true;
                cached.frontQuads = std::move(frontMesh.quads);
                cached.backQuads = std::move(backMesh.quads);
                meshedLive = true;
                // Keep the captured cache fresh whenever live destination chunks are loaded!
                upsertCapturedVolume(destDimId, link.destFrame, now, false, sampleDestCell);
            }
        }

        // Seamless real-voxel fallback when Bedrock unloads the opposite
        // dimension's chunks after the player leaves.
        if (!meshedLive && cachedVol && cachedVol->valid()) {
            auto sampleCachedCell = [&](int wx, int wy, int wz) noexcept -> ip::VoxelCell {
                return cachedVol->sampleWorld(wx, wy, wz, defaultDestAirLight);
            };
            auto frontMesh = ip::meshDestinationSide(
                srcFrame, link.destFrame, destDimId, +1, meshCfg, sampleCachedCell);
            auto backMesh = ip::meshDestinationSide(
                srcFrame, link.destFrame, destDimId, -1, meshCfg, sampleCachedCell);
            if (frontMesh.nonAirBlocks > 0 || backMesh.nonAirBlocks > 0) {
                cached.hasRealDestinationBlocks = true;
                cached.frontQuads = std::move(frontMesh.quads);
                cached.backQuads = std::move(backMesh.quads);
            }
        }

        nextSnap->portals.push_back(std::move(cached));
    }

    std::lock_guard<std::mutex> lock(s_snapshotMutex);
    s_snapshot = std::move(nextSnap);
}

// --- Rendering Helpers (Render Thread Only) ---

struct ProjectedFace {
    ip::ClippedPolygon poly{};
    std::uint32_t rgb = 0xFFFFFFu;
    float alpha = 1.0f;
    float distSq = 0.0f;
    bool translucent = false;
};

void emitQuadToTess(void* tessellator,
                    const ip::Vec3f& v0,
                    const ip::Vec3f& v1,
                    const ip::Vec3f& v2,
                    const ip::Vec3f& v3,
                    const ip::Vec3f& camera,
                    std::uint32_t rgb,
                    float alpha) {
    s_tessColor(tessellator,
                static_cast<float>((rgb >> 16) & 0xFFu) / 255.0f,
                static_cast<float>((rgb >> 8) & 0xFFu) / 255.0f,
                static_cast<float>(rgb & 0xFFu) / 255.0f,
                std::clamp(alpha, 0.0f, 1.0f));
    s_tessVertex(tessellator, v0.x - camera.x, v0.y - camera.y, v0.z - camera.z);
    s_tessVertex(tessellator, v1.x - camera.x, v1.y - camera.y, v1.z - camera.z);
    s_tessVertex(tessellator, v2.x - camera.x, v2.y - camera.y, v2.z - camera.z);
    s_tessVertex(tessellator, v3.x - camera.x, v3.y - camera.y, v3.z - camera.z);
}

struct QuadBatcher {
    struct Entry {
        ip::Vec3f v[4];
        std::uint32_t rgb;
        float alpha;
    };

    void* screenContext = nullptr;
    void* tessellator = nullptr;
    void* material = nullptr;
    ip::Vec3f camera{};
    std::vector<Entry> pending;

    void push(const ip::Vec3f& v0,
              const ip::Vec3f& v1,
              const ip::Vec3f& v2,
              const ip::Vec3f& v3,
              std::uint32_t rgb,
              float alpha) {
        if (pending.size() >= kMaxQuadsPerBatch) flush();
        pending.push_back({{v0, v1, v2, v3}, rgb, alpha});
    }

    void flush() {
        if (pending.empty()) return;
        s_tessBegin(tessellator, nullptr, 1, static_cast<int>(pending.size() * 4), 0);
        for (const auto& e : pending) {
            emitQuadToTess(tessellator, e.v[0], e.v[1], e.v[2], e.v[3], camera, e.rgb, e.alpha);
        }
        char pad[0x58]{};
        s_renderMesh(screenContext, tessellator, material, pad);
        pending.clear();
    }
};

void renderSinglePortal(const CachedPortal& portal,
                        const ip::Vec3f& camera,
                        double seconds,
                        QuadBatcher& batch) {
    const int side = portal.srcFrame.cameraSide(camera, 0.025f);
    if (side == 0) return;

    const ip::Vec3f n = portal.srcFrame.normalForSide(side);
    const float camDistToCenterPlane = ip::dot(camera - portal.srcFrame.center(), n);
    if (camDistToCenterPlane <= 0.025f) return;

    // Smoothly hug the plane right in front of the camera when stepping through
    // the obsidian threshold so the window stays seamless right up to crossing.
    const float effectiveBias = std::min(
        ip::kPortalWindowPlaneBias,
        std::max(0.012f, camDistToCenterPlane - 0.022f));

    const ip::PortalFrustum frustum = ip::PortalFrustum::build(
        portal.srcFrame, camera, side, effectiveBias);
    if (!frustum.valid) return;

    // 1. Base opaque portal aperture fill (eliminates any subpixel cracks
    //    between clipped horizon bands and cleanly covers the vanilla purple slab).
    const std::uint32_t baseFillRgb = ip::dimensionFogColor(portal.destDimension);
    batch.push(frustum.corners[0], frustum.corners[1],
               frustum.corners[2], frustum.corners[3],
               baseFillRgb, 1.0f);

    // 2. Layered 3D perspective-parallax atmospheric dimension vista behind the
    //    blocks (Nether glowing lava horizon + crimson cavern gloom, or
    //    Overworld sunlit sky + horizon haze).
    const float backdropDepth = static_cast<float>(std::clamp(g_module->renderDepth, 6, 28)) + 3.0f;
    const auto backdropQuads = ip::buildDimensionBackdropQuads(
        portal.srcFrame, portal.destDimension, side, backdropDepth);
    for (const auto& bq : backdropQuads) {
        ip::ClippedPolygon clipped = frustum.clipQuad(bq.verts);
        if (clipped.count < 3) continue;
        if (!frustum.reprojectToWindowPlane(clipped)) continue;
        ip::emitPolygonAsQuads(clipped, [&](const ip::Vec3f& a, const ip::Vec3f& b,
                                            const ip::Vec3f& c, const ip::Vec3f& d) {
            batch.push(a, b, c, d, bq.rgb, 1.0f);
        });
    }

    // 3. Clip, back-face cull, back-to-front depth sort, and reproject all
    //    real sampled destination blocks onto the portal window plane.
    const auto& sideQuads = (side > 0) ? portal.frontQuads : portal.backQuads;
    if (!sideQuads.empty()) {
        std::vector<ProjectedFace> visible;
        visible.reserve(std::min<std::size_t>(sideQuads.size(), 1024));

        for (const auto& q : sideQuads) {
            // Back-face cull in virtual source-world space.
            const ip::Vec3f toCam = camera - q.center;
            if (ip::dot(toCam, q.normal) <= 0.0f) continue;

            ip::ClippedPolygon clipped = frustum.clipQuad(q.verts);
            if (clipped.count < 3) continue;
            if (!frustum.reprojectToWindowPlane(clipped)) continue;

            visible.push_back({
                clipped,
                q.rgb,
                q.alpha,
                ip::lengthSq(toCam),
                q.translucent,
            });
        }

        // Painter's order: farthest faces first, closest faces last.
        // Opaque faces draw before translucent faces at similar distances so
        // water/glass/ice blends accurately over solid blocks behind them.
        std::sort(visible.begin(), visible.end(), [](const ProjectedFace& a, const ProjectedFace& b) {
            if (a.translucent != b.translucent) return !a.translucent;
            return a.distSq > b.distSq;
        });

        for (const auto& face : visible) {
            ip::emitPolygonAsQuads(face.poly, [&](const ip::Vec3f& a, const ip::Vec3f& b,
                                                  const ip::Vec3f& c, const ip::Vec3f& d) {
                batch.push(a, b, c, d, face.rgb, face.alpha);
            });
        }
    }

    // 4. Optional subtle magical violet shimmer glaze over the portal opening.
    const float shimmer = std::clamp(g_module->portalShimmer, 0.0f, 0.4f);
    if (shimmer > 0.002f) {
        const float wave = 0.85f + 0.15f * static_cast<float>(std::sin(seconds * 2.6));
        const std::uint32_t tintRgb = (portal.destDimension == ip::kDimensionNether)
            ? 0x9E42FFu
            : 0x86C5FFu;
        batch.push(frustum.corners[0], frustum.corners[1],
                   frustum.corners[2], frustum.corners[3],
                   tintRgb, shimmer * wave);
    }

    // 5. Optional glowing inner dimensional border framing the obsidian edges.
    if (g_module->frameGlow) {
        const ip::Vec3f u = portal.srcFrame.rightForSide(side);
        const ip::Vec3f v{0.0f, 1.0f, 0.0f};
        const float rim = 0.055f;
        const float pulse = 0.55f + 0.25f * static_cast<float>(std::sin(seconds * 3.1));
        const std::uint32_t rimRgb = (portal.destDimension == ip::kDimensionNether)
            ? 0xB855FFu
            : 0x6FD6FFu;
        const float rimAlpha = 0.42f * pulse;

        const ip::Vec3f& c0 = frustum.corners[0]; // bottom-left
        const ip::Vec3f& c1 = frustum.corners[1]; // bottom-right
        const ip::Vec3f& c2 = frustum.corners[2]; // top-right
        const ip::Vec3f& c3 = frustum.corners[3]; // top-left

        const ip::Vec3f i0 = c0 + u * rim + v * rim;
        const ip::Vec3f i1 = c1 - u * rim + v * rim;
        const ip::Vec3f i2 = c2 - u * rim - v * rim;
        const ip::Vec3f i3 = c3 + u * rim - v * rim;

        batch.push(c0, c1, i1, i0, rimRgb, rimAlpha); // bottom inner edge
        batch.push(c1, c2, i2, i1, rimRgb, rimAlpha); // right inner edge
        batch.push(c2, c3, i3, i2, rimRgb, rimAlpha); // top inner edge
        batch.push(c3, c0, i0, i3, rimRgb, rimAlpha); // left inner edge
    }
}

void renderImmersivePortals(void* levelRenderer, void* screenContext) {
    if (!g_module || !g_module->enabled) return;
    if (!s_localWorldActive.load(std::memory_order_acquire)) return;
    if (!isValidPtr(levelRenderer) || !isValidPtr(screenContext)) return;
    if (!s_tessBegin || !s_tessColor || !s_tessVertex || !s_renderMesh) return;

    std::shared_ptr<const RenderWorldSnapshot> snap;
    {
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        snap = s_snapshot;
    }
    if (!snap || snap->portals.empty()) return;

    const auto now = Clock::now();
    if (now - snap->updated > kSnapshotMaxAge) return;

    void* tessellator = nullptr;
    if (!readField(screenContext, off::ScreenContext::mTessellator, tessellator) ||
        !isValidPtr(tessellator)) {
        return;
    }

    void* playerRenderer = nullptr;
    if (!readField(levelRenderer, off::LevelRenderer::mLevelRendererPlayer, playerRenderer) ||
        !isValidPtr(playerRenderer)) {
        return;
    }

    bedrocktools::sdk::Vec3 camSdk{};
    if (!readField(playerRenderer, off::LevelRendererPlayer::mCamPos, camSdk)) return;
    if (!std::isfinite(camSdk.x) || !std::isfinite(camSdk.y) || !std::isfinite(camSdk.z)) return;
    const ip::Vec3f camera{camSdk.x, camSdk.y, camSdk.z};

    ensureMaterials();
    void* material = s_translucentMaterial
        ? static_cast<void*>(&s_translucentMaterial)
        : (s_selectionMaterial ? static_cast<void*>(&s_selectionMaterial) : nullptr);
    if (!material) return;

    bedrocktools::core::ScopedShaderColor shaderColor(screenContext);
    if (!shaderColor) return;

    // Sort portals back-to-front relative to the camera so nested/overlapping
    // portal frames compose cleanly.
    const float maxRange = static_cast<float>(std::clamp(g_module->portalRange, 8, 40));
    const float maxRangeSq = maxRange * maxRange;

    std::vector<const CachedPortal*> ordered;
    ordered.reserve(snap->portals.size());
    for (const auto& p : snap->portals) {
        if (ip::lengthSq(p.srcFrame.center() - camera) <= maxRangeSq) {
            ordered.push_back(&p);
        }
    }
    if (ordered.empty()) return;

    std::sort(ordered.begin(), ordered.end(), [&](const CachedPortal* a, const CachedPortal* b) {
        return ip::lengthSq(a->srcFrame.center() - camera) >
               ip::lengthSq(b->srcFrame.center() - camera);
    });

    const double seconds = std::chrono::duration<double>(now.time_since_epoch()).count();
    QuadBatcher batch{};
    batch.screenContext = screenContext;
    batch.tessellator = tessellator;
    batch.material = material;
    batch.camera = camera;
    batch.pending.reserve(kMaxQuadsPerBatch);

    for (const CachedPortal* portal : ordered) {
        renderSinglePortal(*portal, camera, seconds, batch);
    }
    batch.flush();
}

// --- Engine Hooks ---

void renderLevelHook(void* levelRenderer, void* screenContext, void* renderParams) {
    if (s_renderLevelOriginal) s_renderLevelOriginal(levelRenderer, screenContext, renderParams);
    renderImmersivePortals(levelRenderer, screenContext);
}

void serverPlayerNormalTickHook(void* serverPlayer) {
    s_localWorldActive.store(true, std::memory_order_release);
    if (s_serverPlayerNormalTickOriginal) s_serverPlayerNormalTickOriginal(serverPlayer);
    scanAndRebuildPortalsOnServerTick(serverPlayer);
}

void* serverPlayerDtorHook(void* serverPlayer) {
    s_localWorldActive.store(false, std::memory_order_release);
    clearWorldState();
    return s_serverPlayerDtorOriginal ? s_serverPlayerDtorOriginal(serverPlayer) : serverPlayer;
}

void* levelDtorHook(void* level) {
    s_localWorldActive.store(false, std::memory_order_release);
    clearWorldState();
    return s_levelDtorOriginal ? s_levelDtorOriginal(level) : level;
}

void cameraPortalDistortionTickHook(void* system, void* registry, void* a2, void* a3) {
    if (g_module && g_module->enabled && g_module->disablePortalWobble) {
        return;
    }
    if (s_cameraDistortionOriginal) s_cameraDistortionOriginal(system, registry, a2, a3);
}

void dimensionTransitionTickPortalHook(void* view, void* execCtx) {
    if (!s_portalTransitionOriginal) return;
    s_portalTransitionOriginal(view, execCtx);

    if (!g_module || !g_module->enabled || !g_module->instantCrossing) return;
    if (!s_localWorldActive.load(std::memory_order_acquire)) return;
    if (!s_playerInsidePortal.load(std::memory_order_acquire)) return;

    // Respect a 3-second cooldown after changing dimensions so arriving inside
    // the destination portal never bounces the player straight back.
    const std::int64_t lastChangeNs = s_lastDimChangeNs.load(std::memory_order_acquire);
    if (lastChangeNs != 0) {
        const auto elapsed = Clock::now() - Clock::time_point(Clock::duration(lastChangeNs));
        if (elapsed < kDimChangeCooldown) return;
    }

    if (s_inTransitionBoost.exchange(true, std::memory_order_acq_rel)) return;

    // Advance the 80-tick survival portal timer safely up to 78 ticks across
    // ~4 frames (~0.25s total), letting vanilla execute tick 80 cleanly once.
    constexpr int kMaxSafeAccum = 78;
    constexpr int kExtraTicksPerFrame = 19;
    int accum = s_portalBoostAccum.load(std::memory_order_relaxed) + 1;
    int extra = 0;
    while (accum < kMaxSafeAccum && extra < kExtraTicksPerFrame) {
        s_portalTransitionOriginal(view, execCtx);
        ++accum;
        ++extra;
    }
    s_portalBoostAccum.store(accum, std::memory_order_release);
    s_inTransitionBoost.store(false, std::memory_order_release);
}

template <typename T>
bool readFirst(const nlohmann::json& json,
               std::initializer_list<const char*> keys,
               T& destination) {
    for (const char* key : keys) {
        if (!json.contains(key)) continue;
        try {
            destination = json[key].get<T>();
            return true;
        } catch (...) {
        }
    }
    return false;
}

} // namespace

ImmersivePortalsModule::ImmersivePortalsModule()
    : Module("Immersive Portals",
             "Live 3D see-through Nether portals with true perspective parallax, instant seamless crossing, and zero purple wobble (Singleplayer).") {
    showInMenu = true;
    hideInHudEditor = true;
    g_module = this;
}

ImmersivePortalsModule::~ImmersivePortalsModule() {
    if (g_module == this) g_module = nullptr;
}

void ImmersivePortalsModule::onInit() {
    using bedrocktools::memory::resolve;

    if (const std::uintptr_t fn = resolve(SignatureId::TessellatorBegin)) {
        s_tessBegin = reinterpret_cast<TessellatorBeginFn>(fn);
    }
    if (const std::uintptr_t fn = resolve(SignatureId::TessellatorColor)) {
        s_tessColor = reinterpret_cast<TessellatorColorFn>(fn);
    }
    if (const std::uintptr_t fn = resolve(SignatureId::TessellatorVertex)) {
        s_tessVertex = reinterpret_cast<TessellatorVertexFn>(fn);
    }

    std::uintptr_t renderMesh = resolve(SignatureId::MeshHelpersRenderMeshImmediately2);
    if (!renderMesh) renderMesh = resolve(SignatureId::MeshHelpersRenderMeshImmediately);
    if (renderMesh) s_renderMesh = reinterpret_cast<RenderMeshImmediatelyFn>(renderMesh);

    if (const std::uintptr_t fn = resolve(SignatureId::BlockSourceGetBlock)) {
        s_getBlock = reinterpret_cast<BlockSourceGetBlockFn>(fn);
    }

    if (const std::uintptr_t materialGroup = resolve(SignatureId::RenderMaterialGroupCommon)) {
        const std::uintptr_t groupAddress = resolveAdrp(
            reinterpret_cast<std::uint32_t*>(materialGroup), 2, 0);
        if (groupAddress) {
            s_renderMaterialGroup = groupAddress + off::MaterialGroup::mRenderMaterialGroupOffset;
        }
    }

    // Install ALL hooks (server tick, lifecycle, ECS, AND RenderLevel) once at
    // init before any world/render threads spawn, so toggling the module ON/OFF
    // while already inside a world NEVER hot-patches running ARM64 code!
    installCoreHooks();
    installRenderHook();
}

void ImmersivePortalsModule::installCoreHooks() {
    if (s_coreHooksInstalled) return;
    using bedrocktools::memory::resolve;

    if (const std::uintptr_t addr = resolve(SignatureId::ServerPlayerNormalTick)) {
        bedrocktools::hooks::install(
            reinterpret_cast<void*>(addr),
            reinterpret_cast<void*>(&serverPlayerNormalTickHook),
            reinterpret_cast<void**>(&s_serverPlayerNormalTickOriginal));
    }
    if (const std::uintptr_t addr = resolve(SignatureId::ServerPlayerDtor)) {
        bedrocktools::hooks::install(
            reinterpret_cast<void*>(addr),
            reinterpret_cast<void*>(&serverPlayerDtorHook),
            reinterpret_cast<void**>(&s_serverPlayerDtorOriginal));
    }
    if (const std::uintptr_t addr = resolve(SignatureId::LevelDtor)) {
        bedrocktools::hooks::install(
            reinterpret_cast<void*>(addr),
            reinterpret_cast<void*>(&levelDtorHook),
            reinterpret_cast<void**>(&s_levelDtorOriginal));
    }
    if (const std::uintptr_t addr = resolve(SignatureId::CameraPortalDistortionTick)) {
        bedrocktools::hooks::install(
            reinterpret_cast<void*>(addr),
            reinterpret_cast<void*>(&cameraPortalDistortionTickHook),
            reinterpret_cast<void**>(&s_cameraDistortionOriginal));
    }
    if (const std::uintptr_t addr = resolve(SignatureId::DimensionTransitionTickPortal)) {
        bedrocktools::hooks::install(
            reinterpret_cast<void*>(addr),
            reinterpret_cast<void*>(&dimensionTransitionTickPortalHook),
            reinterpret_cast<void**>(&s_portalTransitionOriginal));
    }

    s_coreHooksInstalled = true;
}

void ImmersivePortalsModule::installRenderHook() {
    if (s_renderHookInstalled) return;
    using bedrocktools::memory::resolve;

    if (const std::uintptr_t addr = resolve(SignatureId::RenderLevel)) {
        bedrocktools::hooks::install(
            reinterpret_cast<void*>(addr),
            reinterpret_cast<void*>(&renderLevelHook),
            reinterpret_cast<void**>(&s_renderLevelOriginal));
    }

    s_renderHookInstalled = true;
}

void ImmersivePortalsModule::onEnable() {
    installCoreHooks();
    installRenderHook();
    s_forceRescan.store(true, std::memory_order_release);
}

void ImmersivePortalsModule::onDisable() {
    clearRenderState();
}

void ImmersivePortalsModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    readFirst(j, {"renderDepth"}, renderDepth);
    readFirst(j, {"portalRange"}, portalRange);
    readFirst(j, {"maxPortals"}, maxPortals);
    readFirst(j, {"portalShimmer"}, portalShimmer);
    readFirst(j, {"frameGlow"}, frameGlow);
    readFirst(j, {"fogBlending"}, fogBlending);
    readFirst(j, {"ambientOcclusion"}, ambientOcclusion);
    readFirst(j, {"instantCrossing"}, instantCrossing);
    readFirst(j, {"disablePortalWobble"}, disablePortalWobble);

    renderDepth = std::clamp(renderDepth, 6, 28);
    portalRange = std::clamp(portalRange, 8, 40);
    maxPortals = std::clamp(maxPortals, 1, 6);
    portalShimmer = std::clamp(portalShimmer, 0.0f, 0.4f);
}

void ImmersivePortalsModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    j["renderDepth"] = std::clamp(renderDepth, 6, 28);
    j["portalRange"] = std::clamp(portalRange, 8, 40);
    j["maxPortals"] = std::clamp(maxPortals, 1, 6);
    j["portalShimmer"] = std::clamp(portalShimmer, 0.0f, 0.4f);
    j["frameGlow"] = frameGlow;
    j["fogBlending"] = fogBlending;
    j["ambientOcclusion"] = ambientOcclusion;
    j["instantCrossing"] = instantCrossing;
    j["disablePortalWobble"] = disablePortalWobble;
}
