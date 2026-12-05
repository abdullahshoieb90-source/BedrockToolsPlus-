#pragma once

#include "modules/Module.hpp"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <mutex>
#include <vector>
#include <cmath>

// ---------------------------------------------------------------------------
// Cape - Physic module (direct skin modification version)
//
// Modifies the game's original cape texture pixels (mCapeImage inside
// SerializedSkinImpl) so the vanilla cape itself waves with physics.
//
// Cape physics model: a spring-mass chain along the cape height. Each point
// has position, velocity and accumulated force. Forces applied each tick:
//   * gravity (pulls down)
//   * air resistance (drag, opposes motion)
//   * player movement (the top point follows the player's back)
//   * water resistance (slower, floatier descent when submerged)
// Springs between adjacent points keep the fabric connected and create the
// bending / folding look when the player turns or drops fast.
//
// Styles:
//   classic   - simple spring chain, default look
//   simulation - richer physics with independent upper/lower stiffness
//   dungeons  - stiffer, slower wave like Minecraft Dungeons capes
//
// Only affects the local player's own cape. Requires the player to already
// have a cape (mCapeId != 0 or mCapeImage with valid pixel data).
//
// Config:
//   Wave Speed [0.1, 10.0]   - animation speed multiplier
//   Wave Height [0.1, 2.0]   - displacement amplitude in blocks
//   Wind Sway [0.0, 5.0]     - left/right wind drift strength
//   Cape Style radio         - classic / simulation / dungeons
//   Cape Color picker        - #RRGGBB tint applied to cape pixels

struct CapePoint {
    float x = 0.0f;   // horizontal offset from spine (blocks)
    float y = 0.0f;   // vertical offset from spine (blocks, down = positive)
    float vx = 0.0f;  // horizontal velocity
    float vy = 0.0f;  // vertical velocity
    float fx = 0.0f;  // accumulated horizontal force
    float fy = 0.0f;  // accumulated vertical force
    bool pinned = false; // true for the top spine point (attached to player)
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

    // Advances the cape physics by dtSeconds given the player's current
    // horizontal and vertical speed (blocks/second).
    void advanceCapePhysics(float dtSeconds, float horizontalSpeed, float verticalSpeed);

    // Current physics state (computed on the tick).
    struct CapeState {
        float intensity = 0.0f;   // 0 = still .. 1 = full motion
        float glide = 0.0f;       // 0 = normal .. 1 = slow underwater descent
        float swayAngle = 0.0f;   // radians, whole-cape left/right sway
    };
    CapeState currentCapeState() const;

    // Wave speed multiplier shown in the launcher menu (0.1 = slow,
    // 10 = very fast, 1.0 = default).
    float m_waveSpeed = 1.0f;

    // Wave height in blocks (how far the cape fabric displaces).
    float m_waveHeight = 0.5f;

    // Wind sway strength (0 = none, higher = stronger left/right drift).
    float m_windSway = 1.0f;

    // Cape style: "classic", "simulation" or "dungeons".
    std::string m_capeStyle = "classic";
    int m_capeStyleIndex = 0;

    // Cape tint color as "#RRGGBB".
    std::string m_capeColor = "#666666";

    // Animation timing constants.
    static constexpr float kWalkSpeedFull = 4.3f;    // blocks/s: vanilla walk
    static constexpr float kSpeedFilterRate = 12.0f; // low-pass on AABB-derived speeds
    static constexpr float kGravity = 9.81f;         // blocks/s^2
    static constexpr float kAirDrag = 2.5f;          // air resistance coefficient
    static constexpr float kWaterDrag = 12.0f;       // underwater resistance coefficient
    static constexpr float kSpringStiffness = 40.0f; // spring N/m per segment
    static constexpr float kSpringDamping = 8.0f;    // spring damping coefficient
    static constexpr float kMass = 0.1f;             // mass per point (kg)

private:
    // ---- Physics state ---------------------------------------------------
    mutable std::mutex m_physicsMutex;
    std::vector<CapePoint> m_points;   // cape points from top (spine) to hem
    int m_pointCount = 10;             // number of points along cape height
    float m_segmentLength = 0.15f;     // rest length between points (blocks)

    // Player speed estimation from consecutive AABBs.
    bool m_hasPrevCenter = false;
    float m_prevCenterX = 0.0f;
    float m_prevCenterY = 0.0f;
    float m_prevCenterZ = 0.0f;

    // Smoothing for player-derived forces.
    float m_horizontalSpeed = 0.0f;
    float m_verticalSpeed = 0.0f;
    float m_windAngle = 0.0f;          // radians, accumulates wind sway

    // ---- Render-thread helpers -----------------------------------------
    CapeState computeCapeState() const;

    // ---- Animation state ----------------------------------------------
    float m_waveTime = 0.0f;     // accumulated wave animation time (seconds)
    float m_wavePhase = 0.0f;    // current wave phase offset
    float m_swayAngle = 0.0f;    // whole-cape left/right sway angle (radians)
    float m_intensity = 0.0f;    // smoothed motion intensity 0..1
    float m_glide = 0.0f;        // smoothed underwater glide 0..1

    static constexpr float kWaveBaseRate = 2.0f;    // base wave animation rate (rad/s)
    static constexpr float kIntensityAttackRate = 8.0f;  // intensity rise rate (1/s)
    static constexpr float kIntensityDecayRate = 6.0f;   // intensity fall rate (1/s)

    // ---- Skin / cape texture access ------------------------------------
    // Safe access to the player's cape image (mce::Image inside SerializedSkinImpl)
    struct CapeImageInfo {
        void* pixelPtr = nullptr;   // mce::Blob::mBlob  (Image + 0x18)
        std::uint32_t width = 0;    // Image + 0x04
        std::uint32_t height = 0;   // Image + 0x08
        std::uint32_t format = 0;   // Image + 0x00  (3 = RGBA8Unorm)
        std::size_t pixelSize = 0;  // mce::Blob::mSize  (Image + 0x28)
    };

    static void* getPlayerSkinRef(void* player);
    static void* getSkinImpl(void* skinRef);
    static CapeImageInfo getCapeImageInfo(void* skinImpl);

    // Apply a horizontal shift per row based on physics point displacements.
    // Also applies cape color tint if m_capeColor is set.
    void applyCapeDisplacement(void* pixelPtr, int w, int h, size_t rowBytes);

    // ---- Rendering signature (future direct mesh hooking) --------------
    void* m_patchTarget = nullptr;
};
