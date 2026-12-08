#pragma once

#include "../Module.hpp"
#include "aimassist_logic.hpp"

#include <mutex>

class AimAssistModule : public Module {
public:
    // Target filter: Players (0), Mobs (1), Both (2) -- autobow::Target*.
    int targetMode = autobow::TargetBoth;
    // Target priority: Crosshair (0), Distance (1) -- autobow::Priority*.
    int priority = autobow::PriorityCrosshair;
    // Target box aim height: Head (0), Body (1), Feet (2) -- autobow::Aim*.
    int aimPoint = autobow::AimBody;
    // When to assist: Always (0), While Attacking (1), While Holding
    // Attack (2) -- aimassist::Activation*.
    int activation = aimassist::ActivationAlways;

    float maxRange = aimassist::defaultRange;
    float fovAngle = aimassist::defaultFovAngle;
    // Strength of the pull (frame-rate independent). 0.35 is a gentle
    // pull; 1.0 is the strongest setting. The applied turn is
    // velocity-smoothed (see aimassist::AssistSmoother): the higher the
    // Strength, the longer the acceleration ramp and braking settle, so
    // strong settings stay smooth instead of snapping.
    float strength = aimassist::defaultStrength;

    bool assistPitch = true;
    bool predictMovement = false;
    bool requireLineOfSight = true;
    bool ignoreInvisible = true;
    bool showScreenButton = true;

    struct ConfigSnapshot {
        int targetMode = autobow::TargetBoth;
        int priority = autobow::PriorityCrosshair;
        int aimPoint = autobow::AimBody;
        int activation = aimassist::ActivationAlways;
        float maxRange = aimassist::defaultRange;
        float fovAngle = aimassist::defaultFovAngle;
        float strength = aimassist::defaultStrength;
        bool assistPitch = true;
        bool predictMovement = false;
        bool requireLineOfSight = true;
        bool ignoreInvisible = true;
    };

    AimAssistModule();
    ~AimAssistModule() override;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;
    bool onMouseEvent(int button, bool isDown) override;
    bool onMenuConfigChanged(std::string_view key, std::string_view value) override;
    void onMenuRegistered() override;

    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

    // Re-applies the floating keycap so it shows the module's current state.
    // Public so a host test can drive it without a launcher.
    void syncScreenButton();
    bool screenButtonRegistered() const noexcept;

    ConfigSnapshot snapshotConfig() const;

    // Direct entry points invoked by event subscriptions and host tests.
    void onPlayerTick(void* localPlayer);
    void onClientUpdate(void* clientInstance);
    void onAttack();
    void onScreenStateChanged(bool opened);
    void clearRuntimeState();

private:
    mutable std::mutex m_configMutex;

    // Last state pushed to the launcher (-1 = no button), so a toggle that
    // arrives through both the button handler and onEnable()/onDisable() only
    // rebuilds the definition once.
    bool m_buttonRegistered = false;
    int m_buttonAppliedState = -1;
};
