#include "physicscape.hpp"

#include "core/memory/Hooks.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <elf.h>
#include <limits>
#include <link.h>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace {

// The 24-byte prologue used by the original resolver is not unique in the
// inspected libminecraftpe.so. Preloader's resolveSignature returns the first
// readable match, so do not use that result as a hook target. The user's
// inspection of Build ID e96ddd68541814923c35460f8b99f27a66c51232 identifies
// this RVA as the intended candidate. Mapping/prologue checks are only guards;
// they do not establish the function's ABI or prove the render-field offsets.
constexpr uintptr_t kCapeCalcTargetRva = 0xFFDEDB0;
constexpr uintptr_t kGetInterpolatedPosRva = 0xFDAB7EC;
constexpr std::array<std::uint8_t, 24> kCapeCalcPrologue{
    0xFF, 0x83, 0x01, 0xD1, 0xEB, 0x2B, 0x01, 0x6D,
    0xE9, 0x23, 0x02, 0x6D, 0xFD, 0x7B, 0x03, 0xA9,
    0xF6, 0x57, 0x04, 0xA9, 0xF4, 0x4F, 0x05, 0xA9,
};

struct MinecraftImage {
    uintptr_t base = 0;
    uintptr_t capeCalcTarget = 0;
    uintptr_t getInterpolatedPos = 0;
    bool capeCalcIsExecutable = false;
    bool getInterpolatedPosIsExecutable = false;
};

bool containsReadableExecutableRange(const dl_phdr_info* image, uintptr_t address, std::size_t size) {
    if (!image || !address || size == 0) return false;

    const auto loadBias = static_cast<uintptr_t>(image->dlpi_addr);
    const auto maxAddress = std::numeric_limits<uintptr_t>::max();
    if (size > maxAddress - address) return false;
    const uintptr_t rangeEnd = address + size;

    for (ElfW(Half) index = 0; index < image->dlpi_phnum; ++index) {
        const auto& header = image->dlpi_phdr[index];
        if (header.p_type != PT_LOAD || (header.p_flags & (PF_R | PF_X)) != (PF_R | PF_X)) {
            continue;
        }

        const auto virtualAddress = static_cast<uintptr_t>(header.p_vaddr);
        const auto memorySize = static_cast<uintptr_t>(header.p_memsz);
        if (virtualAddress > maxAddress - loadBias) continue;
        const uintptr_t segmentStart = loadBias + virtualAddress;
        if (memorySize > maxAddress - segmentStart) continue;
        const uintptr_t segmentEnd = segmentStart + memorySize;
        if (address >= segmentStart && rangeEnd <= segmentEnd) return true;
    }
    return false;
}

MinecraftImage findLibMinecraftImage() {
    MinecraftImage result;
    dl_iterate_phdr(
        [](struct dl_phdr_info* info, size_t, void* data) -> int {
            if (!info->dlpi_name ||
                std::string_view(info->dlpi_name).find("libminecraftpe.so") == std::string_view::npos) {
                return 0;
            }

            auto& image = *static_cast<MinecraftImage*>(data);
            image.base = static_cast<uintptr_t>(info->dlpi_addr);
            const auto maxAddress = std::numeric_limits<uintptr_t>::max();
            if (image.base <= maxAddress - kCapeCalcTargetRva) {
                image.capeCalcTarget = image.base + kCapeCalcTargetRva;
                image.capeCalcIsExecutable = containsReadableExecutableRange(
                    info, image.capeCalcTarget, kCapeCalcPrologue.size());
            }
            if (image.base <= maxAddress - kGetInterpolatedPosRva) {
                image.getInterpolatedPos = image.base + kGetInterpolatedPosRva;
                image.getInterpolatedPosIsExecutable = containsReadableExecutableRange(
                    info, image.getInterpolatedPos, sizeof(std::uint32_t));
            }
            return 1;
        },
        &result);
    return result;
}

bool hasExpectedCapePrologue(uintptr_t address) {
    return address != 0 &&
           std::memcmp(reinterpret_cast<const void*>(address),
                       kCapeCalcPrologue.data(), kCapeCalcPrologue.size()) == 0;
}

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct ActorCapeState {
    Vec3 prevPos{};
    bool hasPrevPos = false;
    float currentFlap = 0.0f;
    float flapVelocity = 0.0f;
};

using GetInterpolatedPosFn = Vec3 (*)(void* actor, float alpha);
using CapeCalcFn = void* (*)(void* renderParams, int arg2);

GetInterpolatedPosFn g_getInterpolatedPos = nullptr;
CapeCalcFn g_origCapeCalc = nullptr;
bedrocktools::hooks::Handle g_hookHandle = nullptr;

std::mutex g_stateMutex;
std::unordered_map<void*, ActorCapeState> g_actorStates;

PhysicsCapeModule* g_instance = nullptr;
float g_stiffness = 0.18f;
float g_damping = 0.84f;
float g_speedMultiplier = 4.5f;
float g_windStrength = 0.06f;

void* hkCapeCalc(void* renderParams, int arg2) {
    void* ret = g_origCapeCalc ? g_origCapeCalc(renderParams, arg2) : nullptr;

    if (!g_instance || !g_instance->enabled || !renderParams || !g_getInterpolatedPos) {
        return ret;
    }

    auto paramsAddr = reinterpret_cast<uintptr_t>(renderParams);
    if (ret != reinterpret_cast<void*>(paramsAddr + 0x170)) {
        return ret;
    }

    void* actor = *reinterpret_cast<void**>(paramsAddr + 0x38);
    float alpha = *reinterpret_cast<float*>(paramsAddr + 0xF8);
    if (!actor) {
        return ret;
    }

    Vec3 pos = g_getInterpolatedPos(actor, alpha);

    float resultFlap = 0.0f;
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        auto& state = g_actorStates[actor];

        if (!state.hasPrevPos) {
            state.prevPos = pos;
            state.hasPrevPos = true;
            return ret;
        }

        float dx = pos.x - state.prevPos.x;
        float dy = pos.y - state.prevPos.y;
        float dz = pos.z - state.prevPos.z;
        state.prevPos = pos;

        float horizSpeed = std::sqrt(dx * dx + dz * dz);
        float fallLift = (dy < 0.0f) ? std::min(0.6f, -dy * 2.2f) : 0.0f;

        auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count();
        float windWave = std::sin(static_cast<float>(nowMs) * 0.0045f) * g_windStrength;

        float targetFlap = std::clamp(horizSpeed * g_speedMultiplier + fallLift + windWave, 0.0f, 1.0f);

        state.flapVelocity = (state.flapVelocity + (targetFlap - state.currentFlap) * g_stiffness) * g_damping;
        state.currentFlap = std::clamp(state.currentFlap + state.flapVelocity, 0.0f, 1.0f);
        resultFlap = state.currentFlap;
    }

    *reinterpret_cast<float*>(paramsAddr + 0x178) = resultFlap;
    return ret;
}

} // namespace

PhysicsCapeModule::PhysicsCapeModule()
    : Module("Physics Cape", "Adds smooth spring and wind physics to player capes.") {
    g_instance = this;
}

PhysicsCapeModule::~PhysicsCapeModule() {
    if (m_hookInstalled && g_hookHandle) {
        bedrocktools::hooks::remove(g_hookHandle);
        g_hookHandle = nullptr;
        m_hookInstalled = false;
        g_origCapeCalc = nullptr;
    }
    if (g_instance == this) {
        g_instance = nullptr;
    }
}

void PhysicsCapeModule::onInit() {
    g_stiffness = m_stiffness;
    g_damping = m_damping;
    g_speedMultiplier = m_speedMultiplier;
    g_windStrength = m_windStrength;

    if (m_hookInstalled) {
        return;
    }

    const MinecraftImage image = findLibMinecraftImage();
    if (!image.base) {
        g_getInterpolatedPos = nullptr;
        description = "ERR: libminecraftpe.so not loaded";
        return;
    }
    if (!image.getInterpolatedPosIsExecutable) {
        g_getInterpolatedPos = nullptr;
        description = "ERR: interpolated-position RVA is not executable";
        return;
    }
    if (!image.capeCalcIsExecutable) {
        g_getInterpolatedPos = nullptr;
        description = "ERR: cape target RVA is not executable";
        return;
    }
    if (!hasExpectedCapePrologue(image.capeCalcTarget)) {
        g_getInterpolatedPos = nullptr;
        description = "ERR: cape target prologue does not match";
        return;
    }

    g_getInterpolatedPos = reinterpret_cast<GetInterpolatedPosFn>(image.getInterpolatedPos);
    g_origCapeCalc = nullptr;
    g_hookHandle = bedrocktools::hooks::install(
        reinterpret_cast<void*>(image.capeCalcTarget),
        reinterpret_cast<void*>(&hkCapeCalc),
        reinterpret_cast<void**>(&g_origCapeCalc));

    if (!g_hookHandle) {
        g_origCapeCalc = nullptr;
        description = "ERR: hook install failed at validated cape target";
        return;
    }
    if (!g_origCapeCalc) {
        bedrocktools::hooks::remove(g_hookHandle);
        g_hookHandle = nullptr;
        description = "ERR: hook installed without original trampoline";
        return;
    }

    m_hookInstalled = true;
    description = "Hook installed at validated cape RVA 0xFFDEDB0.";
}

void PhysicsCapeModule::onEnable() {
    g_stiffness = m_stiffness;
    g_damping = m_damping;
    g_speedMultiplier = m_speedMultiplier;
    g_windStrength = m_windStrength;
}

void PhysicsCapeModule::onDisable() {
    std::lock_guard<std::mutex> lock(g_stateMutex);
    g_actorStates.clear();
}

void PhysicsCapeModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    m_stiffness = j.value("stiffness", 0.18f);
    m_damping = j.value("damping", 0.84f);
    m_speedMultiplier = j.value("speedMultiplier", 4.5f);
    m_windStrength = j.value("windStrength", 0.06f);
    g_stiffness = m_stiffness;
    g_damping = m_damping;
    g_speedMultiplier = m_speedMultiplier;
    g_windStrength = m_windStrength;
}

void PhysicsCapeModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    j["stiffness"] = m_stiffness;
    j["damping"] = m_damping;
    j["speedMultiplier"] = m_speedMultiplier;
    j["windStrength"] = m_windStrength;
}
