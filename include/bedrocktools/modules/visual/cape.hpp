#pragma once

#include "modules/Module.hpp"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <mutex>

// Cape - direct skin modification version
//
// Modifies the game's original cape texture pixels (mCapeImage inside
// SerializedSkinImpl) so the vanilla cape itself becomes wavy. No overlay,
// no tessellator, no skin replacement - the game's own cape renderer draws
// the modified texture.
//
// The cape texture pixels are shifted horizontally each tick by a sine wave
// whose phase travels down the cape height, giving the classic "flowing
// fabric" look. The whole cape also sways left/right with a configurable
// wind component, and the wave slows down during sustained descent
// (underwater-style resistance). Styles:
//
//   classic   - simple travelling sine wave (the default Wavey Capes look)
//   simulation - richer multi-layer wave with independent upper/lower flow
//   dungeons  - stiffer, slower wave like Minecraft Dungeons capes
//
// Only affects the local player's own cape. Requires the player to already
// have a cape (mCapeId != 0 or mCapeImage with valid pixel data).
//
// Wave Speed [0.1, 10.0], Wave Height [0.1, 2.0], Wind Sway [0.0, 5.0],
// Cape Style radio (classic/simulation/dungeons), Cape Color picker.

struct CapeWaveState {
    float wavePhase = 0.0f;     // radians, advances each tick
    float swayAngle = 0.0f;     // radians, left/right sway of the whole cape
    float intensity = 0.0f;     // 0 = still .. 1 = full wave (movement-driven)
    float glide = 0.0f;         // 0 = normal .. 1 = slow underwater descent
};

class CapeModule : public Module {
public:
    CapeModule();
    ~CapeModule() override;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;
    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

    // Called from the LocalPlayerTickEvent subscription.
    void onLocalPlayerTick(void* player);

    // Advances the cape animation by dtSeconds given the player's current
    // horizontal and vertical speed (blocks/second).
    void advanceCapeAnimation(float dtSeconds, float horizontalSpeed, float verticalSpeed);

    // Current wave state (computed on the tick).
    CapeWaveState currentWaveState() const;

    // Interpolated wave state (adds time since last tick).
    CapeWaveState currentWaveStateInterpolated() const;

    // Wave speed multiplier shown in the launcher menu (0.1 = slow,
    // 10 = very fast, 1.0 = default).
    float m_waveSpeed = 1.0f;

    // Wave height in blocks (how far the wave displaces the cape fabric).
    float m_waveHeight = 0.5f;

    // Wind sway strength (0 = none, higher = stronger left/right drift).
    float m_windSway = 1.0f;

    // Cape style: "classic", "simulation" or "dungeons".
    std::string m_capeStyle = "classic";
    int m_capeStyleIndex = 0;

    // Cape tint color as "#RRGGBB".
    std::string m_capeColor = "#666666";

    // Render-thread helpers
    float waveTime() const { return m_waveTime; }

    // Animation timing.
    static constexpr float kWaveBaseRate = 4.0f;    // rad/s at speed 1.0
    static constexpr float kSwayBaseRate = 1.5f;    // rad/s for wind sway
    static constexpr float kWalkSpeedFull = 4.3f;   // blocks/s: vanilla walk
    static constexpr float kSpeedFilterRate = 12.0f; // low-pass on AABB-derived speeds
    static constexpr float kIntensityAttackRate = 8.0f;
    static constexpr float kIntensityDecayRate = 6.0f;

private:
    // Render-frame wave state; caller must hold m_animationMutex.
    CapeWaveState poseAtLocked(float elapsedSinceTick, float tickInterval) const;

    mutable std::mutex m_animationMutex;
    float m_waveTime = 0.0f;
    float m_intensity = 0.0f;
    float m_glide = 0.0f;
    float m_prevIntensity = 0.0f;
    float m_prevGlide = 0.0f;
    float m_tickInterval = 0.05f;
    float m_horizontalSpeed = 0.0f;
    float m_verticalSpeed = 0.0f;
    bool m_waveClockStarted = false;
    std::chrono::steady_clock::time_point m_lastWaveTick;

    // Player speed estimation from consecutive AABBs.
    bool m_hasPrevCenter = false;
    float m_prevCenterX = 0.0f;
    float m_prevCenterY = 0.0f;
    float m_prevCenterZ = 0.0f;

    // CapeRenderer signature target (resolved on init, kept for future
    // direct mesh hooking; current implementation modifies mCapeImage pixels).
    void* m_patchTarget = nullptr;
};
