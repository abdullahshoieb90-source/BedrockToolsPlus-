#pragma once

#include "../Module.hpp"
#include "trajectory_physics.hpp"

#include <cstdint>
#include <mutex>

class ProjectileTrajectoryModule final : public Module {
public:
    struct ConfigSnapshot {
        int lineStyle = trajectory::StyleSolid;
        std::uint32_t lineColor = 0xFF33DDFFu;
        std::uint32_t entityHitColor = 0xFFFF3B30u;
        float lineOpacity = 0.90f;
        float lineThickness = trajectory::kDefaultLineThickness;
        bool rainbow = false;
        float rainbowSpeed = 0.25f;

        bool impactMarker = true;
        bool blockHighlight = true;
        std::uint32_t blockHighlightColor = 0xFF33DDFFu;
        float blockHighlightOpacity = 0.30f;

        bool entityHighlight = true;
        std::uint32_t entityHighlightColor = 0xFFFF3B30u;
        float entityHighlightOpacity = 0.30f;

        bool onlyWhenAiming = false;
        bool onlyOnEntityHit = false;
        bool showBowsAndCrossbows = true;
        bool showTridents = true;
        bool showThrowables = true;
        bool showFishingRod = false;
        bool checkOffhand = true;
        bool throughWalls = false;
    };

    ProjectileTrajectoryModule();
    ~ProjectileTrajectoryModule() override;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;
    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

    ConfigSnapshot snapshotConfig() const;

    int lineStyle = trajectory::StyleSolid;
    std::uint32_t lineColor = 0xFF33DDFFu;
    std::uint32_t entityHitColor = 0xFFFF3B30u;
    float lineOpacity = 0.90f;
    float lineThickness = trajectory::kDefaultLineThickness;
    bool rainbow = false;
    float rainbowSpeed = 0.25f;

    bool impactMarker = true;
    bool blockHighlight = true;
    std::uint32_t blockHighlightColor = 0xFF33DDFFu;
    float blockHighlightOpacity = 0.30f;

    bool entityHighlight = true;
    std::uint32_t entityHighlightColor = 0xFFFF3B30u;
    float entityHighlightOpacity = 0.30f;

    bool onlyWhenAiming = false;
    bool onlyOnEntityHit = false;
    bool showBowsAndCrossbows = true;
    bool showTridents = true;
    bool showThrowables = true;
    bool showFishingRod = false;
    bool checkOffhand = true;
    bool throughWalls = false;

private:
    mutable std::mutex m_configMutex;
    bool m_patched = false;
    void* m_patchTarget = nullptr;

    void applyPatch();
};
