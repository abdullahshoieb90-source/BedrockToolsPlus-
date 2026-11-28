#pragma once

#include "../Module.hpp"
#include "autobow_aim.hpp"

#include <atomic>
#include <mutex>

class AutoBowModule : public Module {
public:
    // Target filter: Players (0), Mobs (1), Both (2).
    int targetMode = autobow::TargetBoth;
    // Target priority: Crosshair (0), Distance (1).
    int priority = autobow::PriorityCrosshair;
    // Target box aim height: Head (0), Body (1), Feet (2).
    int aimPoint = autobow::AimBody;

    float maxRange = autobow::defaultRange;
    float fovAngle = autobow::defaultFovAngle;

    bool smoothAim = true;
    float smoothAimSpeed = autobow::defaultSmoothSpeed;

    bool gravityCompensation = true;
    bool predictMovement = true;
    bool requireLineOfSight = true;
    bool ignoreInvisible = true;
    bool includeCrossbow = false;

    struct ConfigSnapshot {
        int targetMode = autobow::TargetBoth;
        int priority = autobow::PriorityCrosshair;
        int aimPoint = autobow::AimBody;
        float maxRange = autobow::defaultRange;
        float fovAngle = autobow::defaultFovAngle;
        bool smoothAim = true;
        float smoothAimSpeed = autobow::defaultSmoothSpeed;
        bool gravityCompensation = true;
        bool predictMovement = true;
        bool requireLineOfSight = true;
        bool ignoreInvisible = true;
        bool includeCrossbow = false;
    };

    AutoBowModule();
    ~AutoBowModule() override;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;

    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

    ConfigSnapshot snapshotConfig() const;

    // Direct entry points invoked by event subscriptions and host tests.
    void onPlayerTick(void* localPlayer);
    void onClientUpdate(void* clientInstance);
    void onScreenStateChanged(bool opened);
    void clearRuntimeState();

private:
    mutable std::mutex m_configMutex;
    std::atomic<int> m_openScreens{0};
};
