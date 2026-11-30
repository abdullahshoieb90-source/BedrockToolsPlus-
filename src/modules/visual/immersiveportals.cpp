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

#ifdef __ANDROID__
#include <android/log.h>
#include <cstdio>
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <ucontext.h>
#include <unistd.h>
#define IP_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "ImmersivePortals", __VA_ARGS__)
#else
#define IP_LOGI(...) ((void)0)
#endif

namespace {

namespace ip = immersiveportals;
namespace off = bedrocktools::sdk::offsets;
using bedrocktools::memory::SignatureId;
using Clock = std::chrono::steady_clock;

#ifdef __ANDROID__
#ifdef BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY
constexpr const char* kTraceDir = "/sdcard/games/ImmersivePortals";
constexpr const char* kTracePathPrimary = "/sdcard/games/ImmersivePortals/debug.txt";
#else
constexpr const char* kTraceDir = "/sdcard/games/BedrockToolsPlus";
constexpr const char* kTracePathPrimary = "/sdcard/games/BedrockToolsPlus/immersiveportals_debug.txt";
#endif
constexpr const char* kTracePathFallback = "/sdcard/Download/immersiveportals_debug.txt";

char s_tracePath[128]{};
std::atomic<const char*> s_hookStep{"boot"};
std::atomic<const char*> s_serverStep{"idle"};
std::atomic<const char*> s_renderStep{"idle"};
std::atomic<std::uintptr_t> s_selfBase{0};
std::atomic<std::uintptr_t> s_mcBase{0};
std::atomic<int> s_crashLogCount{0};
std::atomic<std::uint64_t> s_lastCrashKey{0};
struct sigaction s_prevSigSegv{};
struct sigaction s_prevSigBus{};
struct sigaction s_prevSigAbrt{};
struct sigaction s_prevSigIll{};

std::atomic<bool> s_traceTickOnce{false};
std::atomic<bool> s_tracePortalOnce{false};
std::atomic<bool> s_traceCaptureOnce{false};
std::atomic<bool> s_traceRenderOnce{false};
std::atomic<bool> s_traceWobbleOnce{false};

void rawAppendStr(char* dst, std::size_t& pos, std::size_t cap, const char* s) noexcept {
    if (!s) return;
    while (*s && pos + 1 < cap) dst[pos++] = *s++;
}

void rawAppendHex(char* dst, std::size_t& pos, std::size_t cap, std::uint64_t v) noexcept {
    static constexpr char kHex[] = "0123456789abcdef";
    rawAppendStr(dst, pos, cap, "0x");
    char tmp[16];
    int n = 0;
    do {
        tmp[n++] = kHex[v & 0xFu];
        v >>= 4;
    } while (v != 0 && n < 16);
    while (n > 0 && pos + 1 < cap) dst[pos++] = tmp[--n];
}

void rawAppendDec(char* dst, std::size_t& pos, std::size_t cap, std::int64_t v) noexcept {
    if (v < 0) {
        if (pos + 1 < cap) dst[pos++] = '-';
        v = -v;
    }
    char tmp[24];
    int n = 0;
    do {
        tmp[n++] = static_cast<char>('0' + (v % 10));
        v /= 10;
    } while (v != 0 && n < 24);
    while (n > 0 && pos + 1 < cap) dst[pos++] = tmp[--n];
}

void traceWriteRaw(const char* data, std::size_t len) noexcept {
    if (s_tracePath[0] == '\0' || !data || len == 0) return;
    const int fd = ::open(s_tracePath, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd >= 0) {
        (void)::write(fd, data, len);
        ::close(fd);
    }
}

void traceLine(const char* text) noexcept {
    if (!text) return;
    IP_LOGI("%s", text);
    char buf[320];
    std::size_t pos = 0;
    rawAppendStr(buf, pos, sizeof(buf), text);
    if (pos + 1 < sizeof(buf)) buf[pos++] = '\n';
    traceWriteRaw(buf, pos);
}

void initTraceFile() noexcept {
    ::mkdir("/sdcard/games", 0777);
    ::mkdir(kTraceDir, 0777);
    int fd = ::open(kTracePathPrimary, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd >= 0) {
        std::strncpy(s_tracePath, kTracePathPrimary, sizeof(s_tracePath) - 1);
        ::close(fd);
    } else {
        fd = ::open(kTracePathFallback, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (fd >= 0) {
            std::strncpy(s_tracePath, kTracePathFallback, sizeof(s_tracePath) - 1);
            ::close(fd);
        }
    }
}

void crashSignalHandler(int sig, siginfo_t* info, void* uctx) {
    std::uint64_t pc = 0;
#if defined(__aarch64__)
    if (uctx) {
        pc = reinterpret_cast<const ucontext_t*>(uctx)->uc_mcontext.pc;
    }
#endif
    const std::uint64_t faultAddr = info ? reinterpret_cast<std::uintptr_t>(info->si_addr) : 0ULL;
    const std::uint64_t key =
        (pc ^ (faultAddr * 0x9e3779b97f4a7c15ULL) ^ static_cast<std::uint64_t>(sig)) | 1ULL;

    // If the exact same signal re-fires at the same PC/addr, restore SIG_DFL
    // immediately so the process terminates cleanly instead of looping.
    if (s_lastCrashKey.exchange(key, std::memory_order_acq_rel) == key) {
        signal(sig, SIG_DFL);
        if (sig == SIGABRT) raise(sig);
        return;
    }

    if (s_crashLogCount.fetch_add(1, std::memory_order_acq_rel) < 6) {
        char buf[1280];
        std::size_t pos = 0;
        const std::uintptr_t selfBase = s_selfBase.load(std::memory_order_acquire);
        const std::uintptr_t mcBase = s_mcBase.load(std::memory_order_acquire);

        rawAppendStr(buf, pos, sizeof(buf), "\n=== CRASH ===\nsig=");
        rawAppendDec(buf, pos, sizeof(buf), sig);
        rawAppendStr(buf, pos, sizeof(buf), " code=");
        rawAppendDec(buf, pos, sizeof(buf), info ? info->si_code : 0);
        rawAppendStr(buf, pos, sizeof(buf), " addr=");
        rawAppendHex(buf, pos, sizeof(buf), faultAddr);
        rawAppendStr(buf, pos, sizeof(buf), "\nhookStep=");
        rawAppendStr(buf, pos, sizeof(buf), s_hookStep.load(std::memory_order_acquire));
        rawAppendStr(buf, pos, sizeof(buf), " serverStep=");
        rawAppendStr(buf, pos, sizeof(buf), s_serverStep.load(std::memory_order_acquire));
        rawAppendStr(buf, pos, sizeof(buf), " renderStep=");
        rawAppendStr(buf, pos, sizeof(buf), s_renderStep.load(std::memory_order_acquire));
        rawAppendStr(buf, pos, sizeof(buf), "\nselfBase=");
        rawAppendHex(buf, pos, sizeof(buf), selfBase);
        rawAppendStr(buf, pos, sizeof(buf), " mcBase=");
        rawAppendHex(buf, pos, sizeof(buf), mcBase);

#if defined(__aarch64__)
        if (uctx) {
            const auto* uc = reinterpret_cast<const ucontext_t*>(uctx);
            const std::uint64_t lr = uc->uc_mcontext.regs[30];
            const std::uint64_t fp = uc->uc_mcontext.regs[29];
            const std::uint64_t sp = uc->uc_mcontext.sp;
            rawAppendStr(buf, pos, sizeof(buf), "\npc=");
            rawAppendHex(buf, pos, sizeof(buf), pc);
            if (selfBase && pc >= selfBase && (pc - selfBase) < 0x1000000ULL) {
                rawAppendStr(buf, pos, sizeof(buf), " (self+");
                rawAppendHex(buf, pos, sizeof(buf), pc - selfBase);
                rawAppendStr(buf, pos, sizeof(buf), ")");
            } else if (mcBase && pc >= mcBase && (pc - mcBase) < 0x20000000ULL) {
                rawAppendStr(buf, pos, sizeof(buf), " (mc+");
                rawAppendHex(buf, pos, sizeof(buf), pc - mcBase);
                rawAppendStr(buf, pos, sizeof(buf), ")");
            }
            rawAppendStr(buf, pos, sizeof(buf), "\nlr=");
            rawAppendHex(buf, pos, sizeof(buf), lr);
            if (selfBase && lr >= selfBase && (lr - selfBase) < 0x1000000ULL) {
                rawAppendStr(buf, pos, sizeof(buf), " (self+");
                rawAppendHex(buf, pos, sizeof(buf), lr - selfBase);
                rawAppendStr(buf, pos, sizeof(buf), ")");
            } else if (mcBase && lr >= mcBase && (lr - mcBase) < 0x20000000ULL) {
                rawAppendStr(buf, pos, sizeof(buf), " (mc+");
                rawAppendHex(buf, pos, sizeof(buf), lr - mcBase);
                rawAppendStr(buf, pos, sizeof(buf), ")");
            }
            rawAppendStr(buf, pos, sizeof(buf), "\nsp=");
            rawAppendHex(buf, pos, sizeof(buf), sp);
            rawAppendStr(buf, pos, sizeof(buf), " fp=");
            rawAppendHex(buf, pos, sizeof(buf), fp);
            rawAppendStr(buf, pos, sizeof(buf), "\nx0=");
            rawAppendHex(buf, pos, sizeof(buf), uc->uc_mcontext.regs[0]);
            rawAppendStr(buf, pos, sizeof(buf), " x1=");
            rawAppendHex(buf, pos, sizeof(buf), uc->uc_mcontext.regs[1]);
            rawAppendStr(buf, pos, sizeof(buf), " x2=");
            rawAppendHex(buf, pos, sizeof(buf), uc->uc_mcontext.regs[2]);
            rawAppendStr(buf, pos, sizeof(buf), " x3=");
            rawAppendHex(buf, pos, sizeof(buf), uc->uc_mcontext.regs[3]);
            rawAppendStr(buf, pos, sizeof(buf), "\nx4=");
            rawAppendHex(buf, pos, sizeof(buf), uc->uc_mcontext.regs[4]);
            rawAppendStr(buf, pos, sizeof(buf), " x5=");
            rawAppendHex(buf, pos, sizeof(buf), uc->uc_mcontext.regs[5]);
            rawAppendStr(buf, pos, sizeof(buf), " x6=");
            rawAppendHex(buf, pos, sizeof(buf), uc->uc_mcontext.regs[6]);
            rawAppendStr(buf, pos, sizeof(buf), " x7=");
            rawAppendHex(buf, pos, sizeof(buf), uc->uc_mcontext.regs[7]);
        }
#endif
        rawAppendStr(buf, pos, sizeof(buf), "\n=== END ===\n");
        traceWriteRaw(buf, pos);
    }

    const struct sigaction* prev = nullptr;
    if (sig == SIGSEGV) prev = &s_prevSigSegv;
    else if (sig == SIGBUS) prev = &s_prevSigBus;
    else if (sig == SIGABRT) prev = &s_prevSigAbrt;
    else if (sig == SIGILL) prev = &s_prevSigIll;

    if (prev) {
        if ((prev->sa_flags & SA_SIGINFO) && prev->sa_sigaction &&
            prev->sa_sigaction != &crashSignalHandler) {
            prev->sa_sigaction(sig, info, uctx);
            // If prev was Android ART handling a benign Java NPE SIGSEGV,
            // it redirected uctx->pc and returned here; clear the loop key so
            // our handler remains armed for any future native crash.
#if defined(__aarch64__)
            if (sig == SIGSEGV && uctx &&
                reinterpret_cast<const ucontext_t*>(uctx)->uc_mcontext.pc != pc) {
                s_lastCrashKey.store(0, std::memory_order_release);
            }
#endif
            return;
        }
        if (!(prev->sa_flags & SA_SIGINFO) &&
            prev->sa_handler && prev->sa_handler != SIG_DFL && prev->sa_handler != SIG_IGN) {
            prev->sa_handler(sig);
            return;
        }
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

void installOneSignal(int sig, struct sigaction& prevStorage) noexcept {
    struct sigaction cur{};
    if (sigaction(sig, nullptr, &cur) == 0 &&
        (cur.sa_flags & SA_SIGINFO) &&
        cur.sa_sigaction == &crashSignalHandler) {
        return;
    }
    struct sigaction sa{};
    sa.sa_sigaction = &crashSignalHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(sig, &sa, &prevStorage);
}

void ensureCrashHandlerInstalled() noexcept {
    installOneSignal(SIGSEGV, s_prevSigSegv);
    installOneSignal(SIGBUS, s_prevSigBus);
    installOneSignal(SIGABRT, s_prevSigAbrt);
    installOneSignal(SIGILL, s_prevSigIll);
}

#define IP_SET_HOOK_STEP(name) s_hookStep.store((name), std::memory_order_release)
#define IP_SET_SERVER_STEP(name) s_serverStep.store((name), std::memory_order_release)
#define IP_SET_RENDER_STEP(name) s_renderStep.store((name), std::memory_order_release)
#define IP_TRACE_FMT(...) do { \
    char ipBuf_[256]; \
    std::snprintf(ipBuf_, sizeof(ipBuf_), __VA_ARGS__); \
    traceLine(ipBuf_); \
} while (0)
#else
#define IP_SET_HOOK_STEP(name) ((void)0)
#define IP_SET_SERVER_STEP(name) ((void)0)
#define IP_SET_RENDER_STEP(name) ((void)0)
#define IP_TRACE_FMT(...) ((void)0)
#endif

constexpr std::uintptr_t kTbiAddressMask = 0x00FFFFFFFFFFFFFFULL;
constexpr std::uintptr_t kMinValidPtr = 0x10000ULL;
constexpr auto kSnapshotMaxAge = std::chrono::seconds(4);
constexpr auto kPortalScanInterval = std::chrono::milliseconds(220);
constexpr auto kVolumeCaptureInterval = std::chrono::milliseconds(2000);
constexpr auto kDimChangeCooldown = std::chrono::milliseconds(3000);
constexpr int kMaxQuadsPerBatch = 128;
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
bool s_hasPendingCapture = false;
int s_pendingCaptureDim = -1;
ip::PortalFrame s_pendingCaptureFrame{};
bool s_loggedFirstPortal = false;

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
    s_hasPendingCapture = false;
    s_loggedFirstPortal = false;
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
    // 17 x 13 x 17 (3,757 blocks) strictly inside the player's own loaded
    // dimension captures a full room & horizon around the portal quickly and
    // safely on mobile ARM64.
    constexpr int kCaptureRadiusXZ = 8;
    constexpr int kCaptureDownY = 4;
    constexpr int kCaptureUpY = 8;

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

void scanAndRebuildPortalsOnServerTick(void* serverPlayer) {
    if (!g_module || !g_module->enabled || !isValidPtr(serverPlayer) || !s_getBlock) {
        return;
    }
    IP_SET_SERVER_STEP("tick_lock");
    std::lock_guard<std::mutex> cacheLock(s_cacheMutex);

    // Read ServerPlayer -> Dimension*, BlockSource*, Position.
    // Strictly stays inside the player's own active loaded Dimension/BlockSource
    // (never calls Level::getDimension/getOrCreateDimension, never queries an
    // inactive opposite Dimension's BlockSource, and never chases raw
    // PortalForcer hash-table pointers).
    IP_SET_SERVER_STEP("tick_read_dim");
    void* srcDimPtr = nullptr;
    if (!readField(serverPlayer, off::Actor::mDimension, srcDimPtr) || !isAlignedPtr(srcDimPtr)) return;

    void* srcRegion = nullptr;
    if (!readField(srcDimPtr, off::Dimension::mBlockSource, srcRegion) || !isAlignedPtr(srcRegion)) return;
    if (!readVtableSlot(srcRegion, off::VTable::BlockSource_getDimensionId)) return;

    IP_SET_SERVER_STEP("tick_dim_id");
    auto* srcBlockSource = reinterpret_cast<bedrocktools::sdk::BlockSource*>(srcRegion);
    const int srcDimId = srcBlockSource->dimensionId();
    const int destDimId = ip::oppositeNetherDimension(srcDimId);

    IP_SET_SERVER_STEP("tick_read_pos");
    ip::Vec3f playerPos{};
    if (!readActorPosition(serverPlayer, playerPos)) return;

    const ip::BlockCoord playerBlock{
        static_cast<int>(std::floor(playerPos.x)),
        static_cast<int>(std::floor(playerPos.y)),
        static_cast<int>(std::floor(playerPos.z)),
    };

#ifdef __ANDROID__
    if (!s_traceTickOnce.exchange(true, std::memory_order_acq_rel)) {
        IP_TRACE_FMT("S1 tick_enter dim=%d pos=(%d,%d,%d) srcDim=%p srcReg=%p",
                     srcDimId, playerBlock.x, playerBlock.y, playerBlock.z, srcDimPtr, srcRegion);
    }
#endif

    // Fast per-tick check: is the player currently standing inside a portal block?
    IP_SET_SERVER_STEP("tick_inside_check");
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
        IP_SET_SERVER_STEP("tick_idle");
        return;
    }

    // Detect dimension changes to force immediate rescan, record the departure
    // portal for exact pair linking, and start crossing cooldown.
    const auto now = Clock::now();
    if (s_lastScanDim != -999 && s_lastScanDim != srcDimId) {
        IP_TRACE_FMT("S_dim_change %d -> %d", s_lastScanDim, srcDimId);
        s_lastDimChangeNs.store(now.time_since_epoch().count(), std::memory_order_release);
        s_portalBoostAccum.store(0, std::memory_order_release);
        s_lastServerScan = Clock::time_point{};
        s_hasPendingCapture = false;
        if (s_hasLastNearPortal && s_lastNearPortalDim == s_lastScanDim &&
            (now - s_lastNearPortalAt) <= std::chrono::seconds(20)) {
            s_hasPendingDeparture = true;
            s_pendingDepartureDim = s_lastNearPortalDim;
            s_pendingDepartureFrame = s_lastNearPortalFrame;
            s_pendingDepartureAt = now;
        }
    }

    const int minYWorld = (srcDimId == ip::kDimensionNether) ? 1 : -63;
    const int maxYWorld = (srcDimId == ip::kDimensionNether) ? 126 : 318;

    // Sample a single block strictly inside the player's OWN active BlockSource
    // (proven safe across Bedrock 1.26.60.X) using pure-C++ auto-lighting.
    auto sampleSrcCell = [&](int wx, int wy, int wz) noexcept -> ip::VoxelCell {
        if (wy < minYWorld || wy > maxYWorld) {
            ip::VoxelCell empty{};
            empty.light = -1.0f;
            return empty;
        }
        const BlockPosI bp{wx, wy, wz};
        const void* blk = s_getBlock(srcRegion, bp);
        if (!isValidPtr(blk)) {
            ip::VoxelCell empty{};
            empty.light = -1.0f;
            return empty;
        }
        const std::string_view name = readBlockFullName(blk);
        const ip::BlockVisual vis = ip::classifyBlock(name, 0);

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

    // Execute deferred 3D surroundings capture on its own tick (separate from
    // the coarse portal scan) so no single tick ever spikes.
    if (s_hasPendingCapture) {
        s_hasPendingCapture = false;
        if (s_pendingCaptureDim == srcDimId &&
            ip::lengthSq(s_pendingCaptureFrame.center() - playerPos) <= 24.0f * 24.0f) {
            IP_SET_SERVER_STEP("tick_capture_start");
#ifdef __ANDROID__
            const bool logCap = !s_traceCaptureOnce.exchange(true, std::memory_order_acq_rel);
            if (logCap) {
                const auto fc = s_pendingCaptureFrame.center();
                IP_TRACE_FMT("S5 capture_start dim=%d center=(%.1f,%.1f,%.1f)",
                             srcDimId, fc.x, fc.y, fc.z);
            }
#endif
            const bool ok = upsertCapturedVolume(
                srcDimId, s_pendingCaptureFrame, now, false, sampleSrcCell);
            IP_SET_SERVER_STEP("tick_capture_done");
#ifdef __ANDROID__
            if (logCap || ok) {
                IP_TRACE_FMT("S6 capture_done ok=%d cached=%zu", ok ? 1 : 0, s_capturedVolumes.size());
            }
#else
            (void)ok;
#endif
            IP_SET_SERVER_STEP("tick_idle");
            return;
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
        IP_SET_SERVER_STEP("tick_idle");
        return;
    }

    s_lastServerScan = now;
    s_lastScanDim = srcDimId;
    s_lastScanPos = playerBlock;
    s_lastScanDepth = depthSetting;
    s_lastScanFog = g_module->fogBlending;
    s_lastScanAo = g_module->ambientOcclusion;

    // 1. Scan nearby source-world blocks for minecraft:portal apertures.
    IP_SET_SERVER_STEP("tick_coarse_scan");
    const int scanRadius = std::clamp(g_module->portalRange, 8, 28);
    const int scanYRadius = std::min(scanRadius, 10);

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
#ifdef __ANDROID__
        if (!s_tracePortalOnce.exchange(true, std::memory_order_acq_rel)) {
            IP_TRACE_FMT("S2 scan_done seeds=0 y=[%d..%d] r=%d", yStart, yEnd, scanRadius);
        }
#endif
        auto emptySnap = std::make_shared<RenderWorldSnapshot>();
        emptySnap->playerDimension = srcDimId;
        emptySnap->updated = now;
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        s_snapshot = std::move(emptySnap);
        IP_SET_SERVER_STEP("tick_idle");
        return;
    }

    // Flood-fill each seed hit at exact 1-block resolution in srcRegion.
    IP_SET_SERVER_STEP("tick_flood_fill");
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

    IP_SET_SERVER_STEP("tick_detect_frames");
    const std::size_t maxPortalCount = static_cast<std::size_t>(std::clamp(g_module->maxPortals, 1, 6));
    const auto detectedFrames = ip::detectPortalFrames(portalBlocks, playerPos, maxPortalCount);
    if (detectedFrames.empty()) {
        auto emptySnap = std::make_shared<RenderWorldSnapshot>();
        emptySnap->playerDimension = srcDimId;
        emptySnap->updated = now;
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        s_snapshot = std::move(emptySnap);
        IP_SET_SERVER_STEP("tick_idle");
        return;
    }

    if (!s_loggedFirstPortal) {
        s_loggedFirstPortal = true;
        [[maybe_unused]] const auto c = detectedFrames.front().center();
        IP_TRACE_FMT("S3 portal_found count=%zu dim=%d center=(%.1f,%.1f,%.1f) blocks=%zu",
                     detectedFrames.size(), srcDimId, c.x, c.y, c.z, portalBlocks.size());
    }

    // Track the closest portal for exact bidirectional link learning across
    // dimension transitions.
    IP_SET_SERVER_STEP("tick_link_and_mesh");
    const ip::PortalFrame& closestSrcFrame = detectedFrames.front();
    const float closestDistSq = ip::lengthSq(closestSrcFrame.center() - playerPos);
    if (s_hasPendingDeparture) {
        if ((now - s_pendingDepartureAt) <= std::chrono::seconds(15) &&
            s_pendingDepartureDim == destDimId && closestDistSq <= 10.0f * 10.0f) {
            recordLearnedLink(s_pendingDepartureDim, s_pendingDepartureFrame, srcDimId, closestSrcFrame);
            IP_TRACE_FMT("S_learned_link dim %d <-> dim %d", s_pendingDepartureDim, srcDimId);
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

    // Schedule next-tick 3D capture of the nearest portal's loaded surroundings
    // if no fresh capture exists yet.
    if (closestDistSq <= 20.0f * 20.0f) {
        bool needsCapture = true;
        for (const auto& entry : s_capturedVolumes) {
            if (entry.volume.dimension == srcDimId &&
                framesMatchNearby(entry.volume.frame, closestSrcFrame, 9.0f) &&
                (now - entry.capturedAt) < kVolumeCaptureInterval) {
                needsCapture = false;
                break;
            }
        }
        if (needsCapture) {
            s_hasPendingCapture = true;
            s_pendingCaptureDim = srcDimId;
            s_pendingCaptureFrame = closestSrcFrame;
        }
    }

    // 2. Mesh each detected portal's destination view from captured 3D terrain
    //    volumes (with smooth 16-band perspective-parallax vista behind it).
    auto nextSnap = std::make_shared<RenderWorldSnapshot>();
    nextSnap->playerDimension = srcDimId;
    nextSnap->updated = now;
    nextSnap->portals.reserve(detectedFrames.size());

    ip::MeshSettings meshCfg{};
    meshCfg.renderDepth = depthSetting;
    meshCfg.halfWidth = std::clamp(depthSetting / 2 + 2, 6, 10);
    meshCfg.halfHeight = std::clamp(depthSetting / 2, 5, 8);
    meshCfg.fogBlending = g_module->fogBlending;
    meshCfg.ambientOcclusion = g_module->ambientOcclusion;
    meshCfg.maxQuads = (detectedFrames.size() <= 1) ? 1600u : 900u;

    const float defaultDestAirLight = (destDimId == ip::kDimensionNether) ? 0.68f : 0.88f;

    for (const auto& srcFrame : detectedFrames) {
        ip::DestinationLink link{};
        ip::PortalFrame learnedFrame{};
        if (findLearnedDestination(srcDimId, srcFrame, destDimId, learnedFrame)) {
            link.destDimension = destDimId;
            link.destFrame = learnedFrame;
            link.linkedFromRecord = true;
            link.alignedToWorldBlocks = true;
        } else {
            link = ip::resolveDestinationLink(srcFrame, srcDimId, {});
        }

        // Look up a previously captured real 3D terrain volume on the
        // destination side (exact match first, then vanilla's broad link
        // search radius: 128 blocks in Overworld, 24 blocks in Nether).
        const ip::CapturedPortalVolume* cachedVol =
            findCapturedVolume(destDimId, link.destFrame, 24.0f);
        if (!cachedVol && !link.linkedFromRecord) {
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

        if (cachedVol && cachedVol->valid()) {
            IP_SET_SERVER_STEP("tick_mesh_cached");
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

    IP_SET_SERVER_STEP("tick_publish_snap");
    {
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        s_snapshot = std::move(nextSnap);
    }
    IP_SET_SERVER_STEP("tick_idle");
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
        IP_SET_RENDER_STEP("render_tess_begin");
        s_tessBegin(tessellator, nullptr, 1, static_cast<int>(pending.size() * 4), 0);
        IP_SET_RENDER_STEP("render_tess_verts");
        for (const auto& e : pending) {
            emitQuadToTess(tessellator, e.v[0], e.v[1], e.v[2], e.v[3], camera, e.rgb, e.alpha);
        }
        char pad[0x58]{};
        IP_SET_RENDER_STEP("render_mesh_submit");
        s_renderMesh(screenContext, tessellator, material, pad);
        IP_SET_RENDER_STEP("render_flush_done");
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
    IP_SET_RENDER_STEP("render_backdrop");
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
    IP_SET_RENDER_STEP("render_quads");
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

    IP_SET_RENDER_STEP("render_snap");
    std::shared_ptr<const RenderWorldSnapshot> snap;
    {
        std::lock_guard<std::mutex> lock(s_snapshotMutex);
        snap = s_snapshot;
    }
    if (!snap || snap->portals.empty()) {
        IP_SET_RENDER_STEP("render_idle");
        return;
    }

    const auto now = Clock::now();
    if (now - snap->updated > kSnapshotMaxAge) {
        IP_SET_RENDER_STEP("render_idle");
        return;
    }

    IP_SET_RENDER_STEP("render_read_ptrs");
    void* tessellator = nullptr;
    if (!readField(screenContext, off::ScreenContext::mTessellator, tessellator) ||
        !isValidPtr(tessellator)) {
        IP_SET_RENDER_STEP("render_idle");
        return;
    }

    void* playerRenderer = nullptr;
    if (!readField(levelRenderer, off::LevelRenderer::mLevelRendererPlayer, playerRenderer) ||
        !isValidPtr(playerRenderer)) {
        IP_SET_RENDER_STEP("render_idle");
        return;
    }

    bedrocktools::sdk::Vec3 camSdk{};
    if (!readField(playerRenderer, off::LevelRendererPlayer::mCamPos, camSdk)) {
        IP_SET_RENDER_STEP("render_idle");
        return;
    }
    if (!std::isfinite(camSdk.x) || !std::isfinite(camSdk.y) || !std::isfinite(camSdk.z)) {
        IP_SET_RENDER_STEP("render_idle");
        return;
    }
    const ip::Vec3f camera{camSdk.x, camSdk.y, camSdk.z};

    IP_SET_RENDER_STEP("render_materials");
    ensureMaterials();
    void* material = s_translucentMaterial
        ? static_cast<void*>(&s_translucentMaterial)
        : (s_selectionMaterial ? static_cast<void*>(&s_selectionMaterial) : nullptr);
    if (!material) {
        IP_SET_RENDER_STEP("render_idle");
        return;
    }

    IP_SET_RENDER_STEP("render_shader_color");
    bedrocktools::core::ScopedShaderColor shaderColor(screenContext);
    if (!shaderColor) {
        IP_SET_RENDER_STEP("render_idle");
        return;
    }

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
    if (ordered.empty()) {
        IP_SET_RENDER_STEP("render_idle");
        return;
    }

    std::sort(ordered.begin(), ordered.end(), [&](const CachedPortal* a, const CachedPortal* b) {
        return ip::lengthSq(a->srcFrame.center() - camera) >
               ip::lengthSq(b->srcFrame.center() - camera);
    });

#ifdef __ANDROID__
    const bool logRender = !s_traceRenderOnce.exchange(true, std::memory_order_acq_rel);
    if (logRender) {
        IP_TRACE_FMT("R1 render_start portals=%zu cam=(%.1f,%.1f,%.1f) tess=%p mat=%p",
                     ordered.size(), camera.x, camera.y, camera.z, tessellator, material);
    }
#endif

    const double seconds = std::chrono::duration<double>(now.time_since_epoch()).count();
    QuadBatcher batch{};
    batch.screenContext = screenContext;
    batch.tessellator = tessellator;
    batch.material = material;
    batch.camera = camera;
    batch.pending.reserve(kMaxQuadsPerBatch);

    IP_SET_RENDER_STEP("render_single_portal");
    for (const CachedPortal* portal : ordered) {
        renderSinglePortal(*portal, camera, seconds, batch);
    }
    IP_SET_RENDER_STEP("render_final_flush");
    batch.flush();
#ifdef __ANDROID__
    if (logRender) {
        IP_TRACE_FMT("R2 render_complete");
    }
#endif
    IP_SET_RENDER_STEP("render_idle");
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
    if (g_module && g_module->enabled && g_module->disablePortalWobble &&
        s_localWorldActive.load(std::memory_order_acquire)) {
#ifdef __ANDROID__
        if (!s_traceWobbleOnce.exchange(true, std::memory_order_acq_rel)) {
            IP_SET_HOOK_STEP("wobble_suppressed");
            IP_TRACE_FMT("H_wobble_suppressed");
        }
#endif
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
    IP_SET_HOOK_STEP("portal_boost");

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
    IP_SET_HOOK_STEP("onInit_start");
#ifdef __ANDROID__
    initTraceFile();
    {
        Dl_info selfInfo{};
        if (dladdr(reinterpret_cast<const void*>(&scanAndRebuildPortalsOnServerTick), &selfInfo) &&
            selfInfo.dli_fbase) {
            s_selfBase.store(reinterpret_cast<std::uintptr_t>(selfInfo.dli_fbase),
                             std::memory_order_release);
        }
    }
    ensureCrashHandlerInstalled();
    IP_TRACE_FMT("=== ImmersivePortals diag-v1 onInit start ===");
#endif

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

#ifdef __ANDROID__
    {
        const void* probeMc = s_getBlock
            ? reinterpret_cast<const void*>(s_getBlock)
            : reinterpret_cast<const void*>(s_tessBegin);
        Dl_info mcInfo{};
        if (probeMc && dladdr(probeMc, &mcInfo) && mcInfo.dli_fbase) {
            s_mcBase.store(reinterpret_cast<std::uintptr_t>(mcInfo.dli_fbase),
                           std::memory_order_release);
        }
        const std::uintptr_t sb = s_selfBase.load(std::memory_order_acquire);
        const std::uintptr_t mb = s_mcBase.load(std::memory_order_acquire);
        auto rva = [](const void* p, std::uintptr_t base) -> unsigned long long {
            const auto a = reinterpret_cast<std::uintptr_t>(p);
            return (a && base && a >= base) ? static_cast<unsigned long long>(a - base) : 0ULL;
        };
        IP_TRACE_FMT("bases self=0x%llx mc=0x%llx",
                     static_cast<unsigned long long>(sb), static_cast<unsigned long long>(mb));
        IP_TRACE_FMT("self_rva scan=0x%llx render=0x%llx single=0x%llx wobble=0x%llx",
                     rva(reinterpret_cast<const void*>(&scanAndRebuildPortalsOnServerTick), sb),
                     rva(reinterpret_cast<const void*>(&renderImmersivePortals), sb),
                     rva(reinterpret_cast<const void*>(&renderSinglePortal), sb),
                     rva(reinterpret_cast<const void*>(&cameraPortalDistortionTickHook), sb));
        IP_TRACE_FMT("mc_rva tessB=0x%llx mesh=0x%llx getBlk=0x%llx matGrp=0x%llx",
                     rva(reinterpret_cast<const void*>(s_tessBegin), mb),
                     rva(reinterpret_cast<const void*>(s_renderMesh), mb),
                     rva(reinterpret_cast<const void*>(s_getBlock), mb),
                     rva(reinterpret_cast<const void*>(s_renderMaterialGroup), mb));
    }
#endif

    // Install ALL hooks (server tick, lifecycle, ECS, AND RenderLevel) once at
    // init before any world/render threads spawn, so toggling the module ON/OFF
    // while already inside a world NEVER hot-patches running ARM64 code!
    IP_SET_HOOK_STEP("onInit_hooks");
    installCoreHooks();
    installRenderHook();
    IP_SET_HOOK_STEP("onInit_done");
    IP_TRACE_FMT("onInit done (tess=%d mesh=%d getBlock=%d matGrp=%d coreH=%d renH=%d)",
                 s_tessBegin != nullptr, s_renderMesh != nullptr,
                 s_getBlock != nullptr, s_renderMaterialGroup != 0,
                 s_coreHooksInstalled ? 1 : 0, s_renderHookInstalled ? 1 : 0);
}

void ImmersivePortalsModule::installCoreHooks() {
    if (s_coreHooksInstalled) return;
    using bedrocktools::memory::resolve;

    const std::uintptr_t tickAddr = resolve(SignatureId::ServerPlayerNormalTick);
    const std::uintptr_t spDtorAddr = resolve(SignatureId::ServerPlayerDtor);
    const std::uintptr_t lvlDtorAddr = resolve(SignatureId::LevelDtor);
    const std::uintptr_t wobbleAddr = resolve(SignatureId::CameraPortalDistortionTick);
    const std::uintptr_t transAddr = resolve(SignatureId::DimensionTransitionTickPortal);

#ifdef __ANDROID__
    {
        const std::uintptr_t mb = s_mcBase.load(std::memory_order_acquire);
        auto rva = [mb](std::uintptr_t a) -> unsigned long long {
            return (a && mb && a >= mb) ? static_cast<unsigned long long>(a - mb) : 0ULL;
        };
        IP_TRACE_FMT("hooks_core tick=0x%llx spD=0x%llx lvlD=0x%llx wob=0x%llx trn=0x%llx",
                     rva(tickAddr), rva(spDtorAddr), rva(lvlDtorAddr),
                     rva(wobbleAddr), rva(transAddr));
    }
#endif

    if (tickAddr) {
        bedrocktools::hooks::install(
            reinterpret_cast<void*>(tickAddr),
            reinterpret_cast<void*>(&serverPlayerNormalTickHook),
            reinterpret_cast<void**>(&s_serverPlayerNormalTickOriginal));
    }
    if (spDtorAddr) {
        bedrocktools::hooks::install(
            reinterpret_cast<void*>(spDtorAddr),
            reinterpret_cast<void*>(&serverPlayerDtorHook),
            reinterpret_cast<void**>(&s_serverPlayerDtorOriginal));
    }
    if (lvlDtorAddr) {
        bedrocktools::hooks::install(
            reinterpret_cast<void*>(lvlDtorAddr),
            reinterpret_cast<void*>(&levelDtorHook),
            reinterpret_cast<void**>(&s_levelDtorOriginal));
    }
    if (wobbleAddr) {
        bedrocktools::hooks::install(
            reinterpret_cast<void*>(wobbleAddr),
            reinterpret_cast<void*>(&cameraPortalDistortionTickHook),
            reinterpret_cast<void**>(&s_cameraDistortionOriginal));
    }
    if (transAddr) {
        bedrocktools::hooks::install(
            reinterpret_cast<void*>(transAddr),
            reinterpret_cast<void*>(&dimensionTransitionTickPortalHook),
            reinterpret_cast<void**>(&s_portalTransitionOriginal));
    }

    s_coreHooksInstalled = true;
}

void ImmersivePortalsModule::installRenderHook() {
    if (s_renderHookInstalled) return;
    using bedrocktools::memory::resolve;

    const std::uintptr_t addr = resolve(SignatureId::RenderLevel);
#ifdef __ANDROID__
    {
        const std::uintptr_t mb = s_mcBase.load(std::memory_order_acquire);
        const unsigned long long rva = (addr && mb && addr >= mb)
            ? static_cast<unsigned long long>(addr - mb) : 0ULL;
        IP_TRACE_FMT("hooks_render renderLvl=0x%llx", rva);
    }
#endif
    if (addr) {
        bedrocktools::hooks::install(
            reinterpret_cast<void*>(addr),
            reinterpret_cast<void*>(&renderLevelHook),
            reinterpret_cast<void**>(&s_renderLevelOriginal));
    }

    s_renderHookInstalled = true;
}

void ImmersivePortalsModule::onEnable() {
    IP_SET_HOOK_STEP("onEnable_enter");
#ifdef __ANDROID__
    if (s_tracePath[0] == '\0') initTraceFile();
    ensureCrashHandlerInstalled();
    s_traceTickOnce.store(false, std::memory_order_release);
    s_tracePortalOnce.store(false, std::memory_order_release);
    s_traceCaptureOnce.store(false, std::memory_order_release);
    s_traceRenderOnce.store(false, std::memory_order_release);
    s_traceWobbleOnce.store(false, std::memory_order_release);
#endif
    IP_TRACE_FMT("H1 onEnable enter localWorld=%d coreH=%d renH=%d",
                 s_localWorldActive.load(std::memory_order_acquire) ? 1 : 0,
                 s_coreHooksInstalled ? 1 : 0, s_renderHookInstalled ? 1 : 0);
    installCoreHooks();
    installRenderHook();
    s_forceRescan.store(true, std::memory_order_release);
    IP_SET_HOOK_STEP("onEnable_done");
    IP_TRACE_FMT("H2 onEnable exit");
}

void ImmersivePortalsModule::onDisable() {
    IP_SET_HOOK_STEP("onDisable");
    IP_TRACE_FMT("H_onDisable");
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
