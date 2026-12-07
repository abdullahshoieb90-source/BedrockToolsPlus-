#pragma once

#include "modules/Module.hpp"
#include "modules/misc/autoarmor_logic.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

class AutoArmorModule : public Module {
public:
    // User-configurable settings (exposed in LeviLauncher ModMenu).
    int mode = static_cast<int>(bedrocktools::autoarmor::OperatingMode::Smart);
    int equipDelayMs = bedrocktools::autoarmor::kDefaultEquipDelayMs;
    int minDurabilityPercent = bedrocktools::autoarmor::kDefaultMinDurabilityPercent;
    int enchantPriority = static_cast<int>(bedrocktools::autoarmor::EnchantPriority::Balanced);
    bool keepElytra = true;
    bool keepCarvedPumpkin = true;
    bool avoidCurseOfBinding = true;
    bool restoreHotbarSlot = true;
    bool equipWhileUsingItem = false;
    bool preferThorns = true;
    bool cleanUpArmor = false;
    int disposalScope = static_cast<int>(bedrocktools::autoarmor::DisposalScope::SessionLoot);
    bool keepEnchantedArmor = true;
    // Where a disposed piece goes. Drop is the ground, through the game's own
    // drop transfer, so it looks exactly like the player dropping it by hand.
    // A fresh install drops: that is what the option is for. A config written
    // before this setting existed has no "disposalTarget" key, and loadConfig
    // pins those to OpenContainer so an upgrade never starts dropping pieces a
    // player was only ever having handed back.
    int disposalTarget = static_cast<int>(bedrocktools::autoarmor::DisposalTarget::Drop);
    bool keepAnyEnchanted = true;
    bool showScreenButton = true;

    AutoArmorModule();
    ~AutoArmorModule() override;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;
    bool onMenuConfigChanged(std::string_view key, std::string_view value) override;
    void onMenuRegistered() override;
    void saveConfig(nlohmann::json& j) override;
    void loadConfig(const nlohmann::json& j) override;

    bedrocktools::autoarmor::Config snapshotConfig() const;

    // Runtime entry points (public for deterministic host testing).
    void onLocalPlayerTick(void* localPlayer);
    void onContainerTick(void* screenController);
    void onContainerLeave(void* screenController);
    void onScreenState(bool isContainer, bool opened, void* controller);

    // Re-applies the floating keycap so it shows the module's current state.
    // Public so a host test can drive it without a launcher.
    void syncScreenButton();
    bool screenButtonRegistered() const noexcept;

    bool isContainerOpen() const noexcept;
    bool isChatOpen() const noexcept;
    std::uint64_t equipCount() const noexcept;
    std::uint64_t disposeCount() const noexcept;

    // Test seams (unused in production Android builds).
    using ClockFn = std::uint64_t (*)();
    using ArmorContainerFn = void* (*)(void* localPlayer);
    static void setClockOverrideForTest(ClockFn fn) noexcept;
    static void setArmorContainerOverrideForTest(ArmorContainerFn fn) noexcept;
    static void resetRuntimeForTest() noexcept;

private:
    void installNativeHooks();
    void resetRuntimeState();

    mutable std::mutex m_configMutex;
    std::atomic<bool> m_initialized{false};
    std::atomic<std::uint64_t> m_equipCount{0};
    std::atomic<std::uint64_t> m_disposeCount{0};

    // Last state pushed to the launcher, so a toggle that arrives through both
    // the button handler and onEnable()/onDisable() only rebuilds once.
    std::atomic<bool> m_buttonRegistered{false};
    std::atomic<int> m_buttonAppliedState{-1};
};

extern AutoArmorModule* g_autoArmorMod;
