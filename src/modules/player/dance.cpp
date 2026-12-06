#include "dance.hpp"

#include "modules/misc/overlay_toggle_button.hpp"

#include <bedrocktools/events/Events.hpp>
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/sdk/Offsets.hpp>
#include <bedrocktools/sdk/SafeMemory.hpp>
#include <bedrocktools/sdk/Types.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

namespace bedrocktools::dance {
namespace {

constexpr const char* kMenuButtonId = "bedrocktoolsplus.Dance.Menu";
constexpr const char* kStopButtonId = "bedrocktoolsplus.Dance.Stop";

std::string danceButtonId(DanceId id) {
    return "bedrocktoolsplus.Dance." + std::string(label(id));
}

void unregisterButtons() {
    pl::modmenu::unregisterButton(kMenuButtonId);
    pl::modmenu::unregisterButton(kStopButtonId);
    for (const auto& dance : kDances) {
        pl::modmenu::unregisterButton(danceButtonId(dance.id));
    }
}

std::string musicGlyph(const char* color) {
    const std::string c(color);
    return "<path d=\"M20 14 v20 M20 15 l14-4 v18 M20 19 l14-4\" fill=\"none\" stroke=\"" + c +
           "\" stroke-width=\"3\" stroke-linecap=\"round\" stroke-linejoin=\"round\"/>"
           "<ellipse cx=\"16\" cy=\"35\" rx=\"5\" ry=\"4\" fill=\"" + c + "\"/>"
           "<ellipse cx=\"30\" cy=\"30\" rx=\"5\" ry=\"4\" fill=\"" + c + "\"/>";
}

std::string buttonIcon(bool active) {
    return overlaytoggle::keycapIcon(musicGlyph, active);
}

struct SavedVisual {
    void* actor = nullptr;
    void* rotationComponent = nullptr;
    void* stateComponent = nullptr;
    bedrocktools::sdk::Vec2 rotation{};
    bedrocktools::sdk::Vec3 position{};
    bedrocktools::sdk::Vec3 previousPosition{};
};

// ActorRenderDispatcher can be re-entered by nested renderers. A tiny
// thread-local stack keeps each Before/After pair independent without
// allocating on the render thread.
thread_local std::array<SavedVisual, 8> g_savedVisuals{};
thread_local std::size_t g_savedVisualCount = 0;

bool restoreVisual(const SavedVisual& saved) {
    bool ok = true;
    if (saved.rotationComponent) {
        ok = bedrocktools::sdk::safemem::write(saved.rotationComponent, 0, saved.rotation) && ok;
    }
    if (saved.stateComponent) {
        auto* state = saved.stateComponent;
        ok = bedrocktools::sdk::safemem::write(state, bedrocktools::sdk::offsets::StateVectorComponent::mPosition,
                                              saved.position) && ok;
        ok = bedrocktools::sdk::safemem::write(
                 state, bedrocktools::sdk::offsets::StateVectorComponent::mPreviousPosition,
                 saved.previousPosition) && ok;
    }
    return ok;
}

void removeSavedVisual(std::size_t index) {
    for (std::size_t i = index + 1; i < g_savedVisualCount; ++i) {
        g_savedVisuals[i - 1] = g_savedVisuals[i];
    }
    if (g_savedVisualCount > 0) --g_savedVisualCount;
    g_savedVisuals[g_savedVisualCount] = SavedVisual{};
}

float parseFloat(std::string_view text, float fallback) {
    if (text.empty()) return fallback;
    const std::string copy(text);
    char* end = nullptr;
    const float value = std::strtof(copy.c_str(), &end);
    return end != copy.c_str() && std::isfinite(value) ? value : fallback;
}

bool parseBool(std::string_view text, bool fallback) {
    if (text == "true" || text == "1" || text == "on") return true;
    if (text == "false" || text == "0" || text == "off") return false;
    return fallback;
}

} // namespace
} // namespace bedrocktools::dance

using namespace bedrocktools::dance;

DanceModule* g_danceMod = nullptr;

DanceModule::DanceModule()
    : Module("Dance",
             "Local-only procedural dances: Spin, Headbang, Robot and Bounce. "
             "Tap the Dances button to open the list. Nothing is sent to the server.") {
    g_danceMod = this;
    hideInHudEditor = true; // the launcher hosts the floating buttons
}

DanceModule::~DanceModule() {
    auto& bus = bedrocktools::events::bus();
    if (m_tickSubscription) bus.unsubscribe(m_tickSubscription);
    if (m_renderSubscription) bus.unsubscribe(m_renderSubscription);
    unregisterButtons();
    if (g_danceMod == this) g_danceMod = nullptr;
}

void DanceModule::onInit() {
    if (m_initialized) return;
    m_initialized = true;
    auto& bus = bedrocktools::events::bus();
    m_tickSubscription = bus.subscribe<bedrocktools::events::LocalPlayerTickEvent>(
        [this](auto& event) { onLocalPlayerTick(event.player); });
    m_renderSubscription = bus.subscribe<bedrocktools::events::ActorRenderEvent>(
        [this](auto& event) { onActorRender(event.phase, event.actor); });
    publishSettings();
    syncOverlayButtons();
}

void DanceModule::onEnable() {
    publishSettings();
    if (activeDance() == bedrocktools::dance::DanceId::None) updatePose();
    syncOverlayButtons();
}

void DanceModule::onDisable() {
    m_activeDance.store(static_cast<int>(bedrocktools::dance::DanceId::None), std::memory_order_release);
    m_menuOpen.store(false, std::memory_order_release);
    updatePose();
    syncOverlayButtons();
}

void DanceModule::onFrame() {
    if (enabled) updatePose();
}

void DanceModule::onMenuRegistered() {
    syncOverlayButtons();
}

void DanceModule::publishSettings() {
    m_speed.store(bedrocktools::dance::sanitizeSpeed(danceSpeed), std::memory_order_relaxed);
}

std::uint64_t DanceModule::steadyNowMs() const {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

void DanceModule::updatePose() {
    const auto id = activeDance();
    const std::uint64_t started = m_startedAtMs.load(std::memory_order_acquire);
    if (!enabled || id == bedrocktools::dance::DanceId::None || started == 0) {
        m_poseYaw.store(0.0f, std::memory_order_relaxed);
        m_posePitch.store(0.0f, std::memory_order_relaxed);
        m_poseSide.store(0.0f, std::memory_order_relaxed);
        m_poseForward.store(0.0f, std::memory_order_relaxed);
        m_poseY.store(0.0f, std::memory_order_relaxed);
        return;
    }

    const std::uint64_t now = steadyNowMs();
    const float elapsed = now >= started ? static_cast<float>(now - started) / 1000.0f : 0.0f;
    const auto pose = bedrocktools::dance::poseAt(
        id, elapsed, m_speed.load(std::memory_order_relaxed));
    m_poseYaw.store(pose.yawOffsetDeg, std::memory_order_relaxed);
    m_posePitch.store(pose.pitchOffsetDeg, std::memory_order_relaxed);
    m_poseSide.store(pose.sideOffset, std::memory_order_relaxed);
    m_poseForward.store(pose.forwardOffset, std::memory_order_relaxed);
    m_poseY.store(pose.yOffset, std::memory_order_relaxed);
}

bedrocktools::dance::DancePose DanceModule::currentPose() const noexcept {
    bedrocktools::dance::DancePose pose{};
    pose.yawOffsetDeg = m_poseYaw.load(std::memory_order_relaxed);
    pose.pitchOffsetDeg = m_posePitch.load(std::memory_order_relaxed);
    pose.sideOffset = m_poseSide.load(std::memory_order_relaxed);
    pose.forwardOffset = m_poseForward.load(std::memory_order_relaxed);
    pose.yOffset = m_poseY.load(std::memory_order_relaxed);
    return pose;
}

void DanceModule::startDance(bedrocktools::dance::DanceId id) {
    if (id < bedrocktools::dance::DanceId::Spin || id >= bedrocktools::dance::DanceId::Count) {
        stopDance();
        return;
    }
    if (!enabled) setMasterEnabled(true);
    if (activeDance() == id) {
        stopDance();
        return;
    }

    m_activeDance.store(static_cast<int>(id), std::memory_order_release);
    m_startedAtMs.store(steadyNowMs(), std::memory_order_release);
    m_menuOpen.store(true, std::memory_order_release);
    updatePose();
    syncOverlayButtons();
}

void DanceModule::stopDance() {
    m_activeDance.store(static_cast<int>(bedrocktools::dance::DanceId::None), std::memory_order_release);
    m_startedAtMs.store(0, std::memory_order_release);
    updatePose();
    syncOverlayButtons();
}

void DanceModule::toggleMenu() {
    if (!enabled) setMasterEnabled(true);
    m_menuOpen.store(!menuOpen(), std::memory_order_release);
    syncOverlayButtons();
}

void DanceModule::onLocalPlayerTick(void* player) {
    if (!player) {
        if (activeDance() != bedrocktools::dance::DanceId::None) stopDance();
        m_localPlayer.store(nullptr, std::memory_order_release);
        return;
    }
    if (m_localPlayer.exchange(player, std::memory_order_acq_rel) != player) {
        // Leave any saved transform for the old player alone until its After
        // callback restores it; only the new identity starts a new routine.
        if (activeDance() != bedrocktools::dance::DanceId::None) stopDance();
    }
}

void DanceModule::onActorRender(bedrocktools::events::ActorRenderPhase phase, void* actor) {
    if (phase == bedrocktools::events::ActorRenderPhase::After) {
        for (std::size_t i = g_savedVisualCount; i > 0; --i) {
            if (g_savedVisuals[i - 1].actor == actor) {
                (void)restoreVisual(g_savedVisuals[i - 1]);
                removeSavedVisual(i - 1);
                return;
            }
        }
        return;
    }

    if (!enabled || !actor || actor != m_localPlayer.load(std::memory_order_acquire) ||
        activeDance() == bedrocktools::dance::DanceId::None || g_savedVisualCount >= g_savedVisuals.size()) {
        return;
    }

    const auto pose = currentPose();
    if (pose.isIdentity()) return;
    if (g_savedVisualCount > 0 && g_savedVisuals[g_savedVisualCount - 1].actor == actor) return;

    namespace off = bedrocktools::sdk::offsets;
    namespace mem = bedrocktools::sdk::safemem;
    using bedrocktools::sdk::Vec2;
    using bedrocktools::sdk::Vec3;

    SavedVisual saved{};
    saved.actor = actor;
    if (!mem::read(actor, off::Actor::mActorRotationComponent, saved.rotationComponent) ||
        !mem::plausibleAddress(saved.rotationComponent, alignof(Vec2)) ||
        !mem::read(saved.rotationComponent, 0, saved.rotation) ||
        !mem::read(actor, off::Actor::mStateVectorComponent, saved.stateComponent) ||
        !mem::plausibleAddress(saved.stateComponent, alignof(Vec3)) ||
        !mem::read(saved.stateComponent, off::StateVectorComponent::mPosition, saved.position) ||
        !mem::read(saved.stateComponent, off::StateVectorComponent::mPreviousPosition,
                   saved.previousPosition)) {
        return;
    }

    const float yawRadians = saved.rotation.y * bedrocktools::dance::kDegreesToRadians;
    const float cosine = std::cos(yawRadians);
    const float sine = std::sin(yawRadians);
    const Vec3 offset{
        -cosine * pose.sideOffset - sine * pose.forwardOffset,
        pose.yOffset,
        -sine * pose.sideOffset + cosine * pose.forwardOffset,
    };

    const Vec2 rotation{saved.rotation.x + pose.pitchOffsetDeg,
                        saved.rotation.y + pose.yawOffsetDeg};
    const Vec3 position{saved.position.x + offset.x, saved.position.y + offset.y,
                        saved.position.z + offset.z};
    const Vec3 previous{saved.previousPosition.x + offset.x,
                        saved.previousPosition.y + offset.y,
                        saved.previousPosition.z + offset.z};

    g_savedVisuals[g_savedVisualCount++] = saved;
    const bool rotationWritten = mem::write(saved.rotationComponent, 0, rotation);
    const bool positionWritten = mem::write(saved.stateComponent, off::StateVectorComponent::mPosition,
                                            position);
    const bool previousWritten = mem::write(
        saved.stateComponent, off::StateVectorComponent::mPreviousPosition, previous);
    if (!rotationWritten || !positionWritten || !previousWritten) {
        // Do not leave a partial visual transform behind when one of the
        // version-specific writes fails.
        (void)restoreVisual(g_savedVisuals[g_savedVisualCount - 1]);
        removeSavedVisual(g_savedVisualCount - 1);
    }
}

void DanceModule::registerButton(const char* id, const char* displayName, const char* label,
                                 bool active, std::function<void(DanceModule&)> callback) {
    if (moduleId.empty()) return;
    const float scale = overlaytoggle::clampScale(buttonScale);
    const float opacity = overlaystyle::clampedOpacity(buttonOpacity);
    const std::string icon = overlaystyle::opacitySvg(buttonIcon(active).c_str(), opacity);
    const std::string activeIcon = overlaystyle::opacitySvg(buttonIcon(true).c_str(), opacity);

    pl::modmenu::ButtonBuilder builder(id, displayName);
    builder.moduleId(moduleId)
        .label(label)
        .behavior(pl::modmenu::ButtonBehavior::Click)
        .defaultVisible(true)
        .stylePreset(pl::modmenu::ButtonStylePreset::Accent)
        .styleColors(0x00000001u, 0x00000001u, 0x00000001u)
        .svgIcon(icon.c_str(), false)
        .activeSvgIcon(activeIcon.c_str())
        .textColor(overlaystyle::alphaColor(active ? 0x55FF55u : 0xFFFFFFu, opacity))
        .activeTextColor(overlaystyle::alphaColor(0x55FF55u, opacity))
        .sizeScale(scale, scale)
        .onEvent([this, callback](std::string_view, pl::modmenu::ButtonEvent event, float) {
            if (event == pl::modmenu::ButtonEvent::Click) callback(*this);
        });
    (void)builder.registerButton();
}

void DanceModule::syncOverlayButtons() {
    unregisterButtons();
    if (moduleId.empty() || !showScreenButton) {
        bedrocktools::launcher::refreshExternalButtonsForModule(moduleId);
        return;
    }

    registerButton(kMenuButtonId, "Dances", "Dances",
                   menuOpen() || activeDance() != bedrocktools::dance::DanceId::None,
                   [](DanceModule& module) { module.toggleMenu(); });

    if (menuOpen()) {
        for (const auto& dance : bedrocktools::dance::kDances) {
            const std::string id = danceButtonId(dance.id);
            registerButton(id.c_str(), dance.label, dance.label, activeDance() == dance.id,
                           [dance](DanceModule& module) { module.startDance(dance.id); });
        }
        registerButton(kStopButtonId, "Stop Dance", "Stop", false,
                       [](DanceModule& module) { module.stopDance(); });
    }

    bedrocktools::launcher::refreshExternalButtonsForModule(moduleId);
}

bool DanceModule::onMenuConfigChanged(std::string_view key, std::string_view value) {
    if (key == "showScreenButton") {
        showScreenButton = parseBool(value, showScreenButton);
        syncOverlayButtons();
        return true;
    }
    if (key == "buttonScale") {
        buttonScale = overlaytoggle::clampScale(parseFloat(value, buttonScale));
        syncOverlayButtons();
        return true;
    }
    if (key == "buttonOpacity") {
        buttonOpacity = overlaystyle::clampedOpacity(parseFloat(value, buttonOpacity));
        syncOverlayButtons();
        return true;
    }
    if (key == "danceSpeed") {
        danceSpeed = std::clamp(parseFloat(value, danceSpeed), 0.25f, 3.0f);
        publishSettings();
        return true;
    }
    return false;
}

void DanceModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    showScreenButton = j.value("showScreenButton", showScreenButton);
    buttonScale = overlaytoggle::clampScale(j.value("buttonScale", buttonScale));
    buttonOpacity = overlaystyle::clampedOpacity(j.value("buttonOpacity", buttonOpacity));
    danceSpeed = std::clamp(j.value("danceSpeed", danceSpeed), 0.25f, 3.0f);
    publishSettings();
    syncOverlayButtons();
}

void DanceModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    j["showScreenButton"] = showScreenButton;
    j["buttonScale"] = buttonScale;
    j["buttonOpacity"] = buttonOpacity;
    j["danceSpeed"] = danceSpeed;
}
