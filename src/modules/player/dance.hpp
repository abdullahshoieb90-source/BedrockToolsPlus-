#pragma once

#include "modules/Module.hpp"
#include "modules/player/dance_logic.hpp"

#include <atomic>
#include <cstdint>
#include <functional>

namespace bedrocktools::events {
struct LocalPlayerTickEvent;
struct ActorRenderEvent;
enum class ActorRenderPhase : std::uint8_t;
}

// Local-only procedural dances. The module never sends a packet and never
// changes the real player transform outside the render call: it applies a
// pose immediately before the local player is drawn and restores the saved
// rotation/position immediately afterwards.
class DanceModule final : public Module {
public:
    DanceModule();
    ~DanceModule() override;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;
    void onFrame() override;
    void onMenuRegistered() override;
    bool onMenuConfigChanged(std::string_view key, std::string_view value) override;
    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

    void startDance(bedrocktools::dance::DanceId id);
    void stopDance();
    void toggleMenu();
    void syncOverlayButtons();

    bedrocktools::dance::DanceId activeDance() const noexcept {
        return static_cast<bedrocktools::dance::DanceId>(m_activeDance.load(std::memory_order_acquire));
    }
    bool menuOpen() const noexcept { return m_menuOpen.load(std::memory_order_acquire); }
    bedrocktools::dance::DancePose currentPose() const noexcept;

    // Runtime entry points are public so host tests can drive the same paths
    // without a launcher or a running game.
    void onLocalPlayerTick(void* player);
    void onActorRender(bedrocktools::events::ActorRenderPhase phase, void* actor);

    bool showScreenButton = true;
    float buttonScale = 1.0f;
    float buttonOpacity = 0.90f;
    float danceSpeed = 1.0f;

private:
    void publishSettings();
    void updatePose();
    std::uint64_t steadyNowMs() const;
    void registerButton(const char* id, const char* displayName, const char* label,
                        bool active, std::function<void(DanceModule&)> callback);

    std::atomic<int> m_activeDance{static_cast<int>(bedrocktools::dance::DanceId::None)};
    std::atomic<bool> m_menuOpen{false};
    std::atomic<void*> m_localPlayer{nullptr};
    std::atomic<float> m_speed{1.0f};
    std::atomic<float> m_poseYaw{0.0f};
    std::atomic<float> m_posePitch{0.0f};
    std::atomic<float> m_poseSide{0.0f};
    std::atomic<float> m_poseForward{0.0f};
    std::atomic<float> m_poseY{0.0f};
    std::atomic<std::uint64_t> m_startedAtMs{0};

    std::uint64_t m_tickSubscription = 0;
    std::uint64_t m_renderSubscription = 0;
    bool m_initialized = false;
};

extern DanceModule* g_danceMod;
