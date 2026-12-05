#include "physicscape.hpp"

#include "core/memory/Hooks.hpp"
#include <pl/memory/Signature.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <dlfcn.h>
#include <link.h>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace {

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

uintptr_t findLibMinecraftBase() {
    uintptr_t base = 0;
    dl_iterate_phdr(
        [](struct dl_phdr_info* info, size_t, void* data) -> int {
            if (info->dlpi_name &&
                std::string_view(info->dlpi_name).find("libminecraftpe.so") != std::string_view::npos) {
                *static_cast<uintptr_t*>(data) = static_cast<uintptr_t>(info->dlpi_addr);
                return 1;
            }
            return 0;
        },
        &base);
    return base;
}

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

    uintptr_t mcBase = findLibMinecraftBase();
    if (mcBase) {
        g_getInterpolatedPos = reinterpret_cast<GetInterpolatedPosFn>(mcBase + 0xFDAB7EC);
    }

    auto resolved = pl::memory::resolveSignature(
        "FF 83 01 D1 EB 2B 01 6D E9 23 02 6D FD 7B 03 A9 F6 57 04 A9 F4 4F 05 A9",
        "libminecraftpe.so");

    if (!resolved && !mcBase) {
        description = "ERR: mcBase=0 & sig=0";
        return;
    }

    void* hookTarget = resolved ? reinterpret_cast<void*>(resolved)
                                : reinterpret_cast<void*>(mcBase + 0xFFDEDB0);

    g_hookHandle = bedrocktools::hooks::install(
        hookTarget,
        reinterpret_cast<void*>(&hkCapeCalc),
        reinterpret_cast<void**>(&g_origCapeCalc));
    m_hookInstalled = (g_hookHandle != nullptr);

    if (!m_hookInstalled) {
        description = "ERR: hook install failed";
    } else if (!g_getInterpolatedPos) {
        description = "ERR: hooked but mcBase=0";
    } else {
        description = "Adds smooth spring and wind physics to player capes.";
    }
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
