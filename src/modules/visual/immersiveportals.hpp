#pragma once

#include "../Module.hpp"

class ImmersivePortalsModule : public Module {
public:
    // Maximum block depth sampled & rendered behind each linked Nether portal.
    int renderDepth = 16;
    // Maximum player distance (in blocks) to detect and render active portals.
    int portalRange = 24;
    // Maximum nearby portals rendered simultaneously.
    int maxPortals = 3;
    // Subtle violet translucent glass shimmer over the portal opening (0 = crystal clear).
    float portalShimmer = 0.08f;
    // Glowing inner border aura around the portal opening.
    bool frameGlow = true;
    // Dimension-accurate atmospheric distance fog (Nether crimson / Overworld sky).
    bool fogBlending = true;
    // Voxel corner ambient occlusion on rendered destination blocks.
    bool ambientOcclusion = true;
    // Near-instant portal crossing (~0.25s instead of 4.0s) in singleplayer.
    bool instantCrossing = true;
    // Disables the vanilla purple camera warp/swirl distortion near portals.
    bool disablePortalWobble = true;

    ImmersivePortalsModule();
    ~ImmersivePortalsModule() override;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;

    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

private:
    void installHooks();
    bool m_hooksInstalled = false;
};
