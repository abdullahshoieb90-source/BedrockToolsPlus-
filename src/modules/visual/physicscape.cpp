#include "physicscape.hpp"

#include "core/memory/Hooks.hpp"
#include <pl/memory/Signature.hpp>

#include <dlfcn.h>
#include <link.h>
#include <string_view>

namespace {

using GetInterpolatedPosFn = void (*)(void); // مؤقت للاختبار
using CapeCalcFn = void* (*)(void* renderParams, int arg2);

CapeCalcFn g_origCapeCalc = nullptr;
bedrocktools::hooks::Handle g_hookHandle = nullptr;

PhysicsCapeModule* g_instance = nullptr;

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

    if (!g_instance || !g_instance->enabled || !renderParams) {
        return ret;
    }

    auto paramsAddr = reinterpret_cast<uintptr_t>(renderParams);
    if (ret == reinterpret_cast<void*>(paramsAddr + 0x170)) {
        // اختبار تشخيصي: تثبيت العباءة مرفوعة بالكامل (1.0) حتى أثناء الوقوف
        *reinterpret_cast<float*>(paramsAddr + 0x178) = 1.0f;
    }

    return ret;
}

} // namespace

PhysicsCapeModule::PhysicsCapeModule()
    : Module("Physics Cape", "Adds smooth spring and wind physics to player capes.") {
    g_instance = this;
}

PhysicsCapeModule::~PhysicsCapeModule() {
    onDisable();
    if (g_instance == this) {
        g_instance = nullptr;
    }
}

void PhysicsCapeModule::onInit() {
}

void PhysicsCapeModule::onEnable() {
    if (m_hookInstalled) {
        return;
    }

    uintptr_t mcBase = findLibMinecraftBase();

    auto resolved = pl::memory::resolveSignature(
        "FF 83 01 D1 EB 2B 01 6D E9 23 02 6D FD 7B 03 A9 F6 57 04 A9 F4 4F 05 A9",
        "libminecraftpe.so");
    void* hookTarget = resolved ? reinterpret_cast<void*>(resolved)
                                : (mcBase ? reinterpret_cast<void*>(mcBase + 0xFFDEDB0) : nullptr);

    if (hookTarget) {
        g_hookHandle = bedrocktools::hooks::install(
            hookTarget,
            reinterpret_cast<void*>(&hkCapeCalc),
            reinterpret_cast<void**>(&g_origCapeCalc));
        m_hookInstalled = (g_hookHandle != nullptr);
    }
}

void PhysicsCapeModule::onDisable() {
    if (m_hookInstalled && g_hookHandle) {
        bedrocktools::hooks::remove(g_hookHandle);
        g_hookHandle = nullptr;
        m_hookInstalled = false;
        g_origCapeCalc = nullptr;
    }
}

void PhysicsCapeModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    m_stiffness = j.value("stiffness", 0.18f);
    m_damping = j.value("damping", 0.84f);
    m_speedMultiplier = j.value("speedMultiplier", 4.5f);
    m_windStrength = j.value("windStrength", 0.06f);
}

void PhysicsCapeModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    j["stiffness"] = m_stiffness;
    j["damping"] = m_damping;
    j["speedMultiplier"] = m_speedMultiplier;
    j["windStrength"] = m_windStrength;
}
