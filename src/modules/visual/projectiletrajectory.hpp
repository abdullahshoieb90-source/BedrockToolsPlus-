#pragma once

#include "../Module.hpp"
#include <bedrocktools/sdk/Types.hpp>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string_view>
#include <vector>

// Projectile Trajectory Preview — draws the predicted flight path of the
// projectile the player is currently holding/aiming (bow, crossbow, trident,
// snowball, egg, ender pearl, etc.). The trajectory is computed client-side
// from the game's known projectile physics: initial velocity derived from the
// item and charge level, constant gravity, and linear drag. The preview is a
// world-space overlay rendered through the same tessellator path used by Hit
// Range, Jump Circle, etc., so it respects the depth material and the
// "see through walls" option.
class ProjectileTrajectoryModule final : public Module {
public:
    ProjectileTrajectoryModule();
    ~ProjectileTrajectoryModule() override;
    void onInit() override;
    void onEnable() override;
    void onDisable() override;
    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;
    bool showInLegacyMenu(std::string_view key) const override;

    // Configuration
    float lineWidth = 0.08f;
    std::uint32_t trajectoryColor = 0xFF00BFFF;      // bright cyan
    std::uint32_t impactColor = 0xFFFFFF00;          // yellow impact point
    bool showImpactPoint = true;
    bool showBounce = false;                         // predict bounces (ender pearls)
    int maxSteps = 300;                              // simulation steps (ticks)
    float stepTime = 0.05f;                          // seconds per step
    bool onlyWhenCharging = true;                    // only show while drawing bow/charging crossbow
    bool seeThrough = false;

public:
    // Projectile state sampled each tick (public for access from anonymous namespace)
    struct ProjectileState {
        bool valid = false;
        bool charging = false;
        float charge = 0.0f;              // 0..1 for bow/crossbow
        int itemType = 0;                 // 0=none, 1=bow, 2=crossbow, 3=trident, 4=snowball, 5=egg, 6=ender_pearl, 7=arrow (from dispenser), etc.
        bedrocktools::sdk::Vec3 startPos; // muzzle position
        bedrocktools::sdk::Vec3 velocity; // initial velocity
        float gravity = 0.05f;            // blocks/tick^2
        float drag = 0.99f;               // velocity multiplier per tick
        int maxSteps = 300;
        float stepTime = 0.05f;
    };

private:
    bool m_patched = false;
    void* m_patchTarget = nullptr;

    // Render function pointers (resolved in onInit)
    using Begin = void (*)(void*, void*, int, int, int);
    using TessColor = void (*)(void*, float, float, float, float);
    using TessVertex = void (*)(void*, float, float, float);
    using RenderMesh = void (*)(void*, void*, void*, char*);
    using RenderLevel = void (*)(void*, void*, void*);

    Begin tessBegin = nullptr;
    TessColor tessColor = nullptr;
    TessVertex tessVertex = nullptr;
    RenderMesh renderMesh = nullptr;
    RenderLevel originalRender = nullptr;

    // Material for rendering
    struct MaterialPtr {
        void* data[2]{nullptr, nullptr};
        MaterialPtr() = default;
        MaterialPtr(const MaterialPtr&) = delete;
        MaterialPtr& operator=(const MaterialPtr&) = delete;
        MaterialPtr(MaterialPtr&& o) noexcept : data{o.data[0], o.data[1]} { o.data[0] = o.data[1] = nullptr; }
        MaterialPtr& operator=(MaterialPtr&& o) noexcept { data[0] = o.data[0]; data[1] = o.data[1]; o.data[0] = o.data[1] = nullptr; return *this; }
        ~MaterialPtr() {}
        explicit operator bool() const { return data[0] != nullptr; }
    };
    std::uintptr_t m_materialGroup = 0;
    MaterialPtr m_depthMaterial;
    MaterialPtr m_throughMaterial;

    std::mutex m_stateMutex;
    ProjectileState m_currentState;

    // Cached player pointer for render hook
    void* m_lastPlayer = nullptr;

    // Helpers
    void ensureMaterials();
    MaterialPtr getMaterial(const char* name);
    ProjectileState computeProjectileState(void* rawPlayer);
    static void renderHook(void* renderer, void* screen, void* params);
    void renderTrajectory(void* renderer, void* screen);
};