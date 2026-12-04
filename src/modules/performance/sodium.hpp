#pragma once

#include "../Module.hpp"
#include "sodium_adaptive.hpp"
#include "sodium_particles.hpp"
#include <chrono>
#include <cstdint>

// Sodium
//
// A native performance module for the Bedrock client. It does not replace
// the renderer (that is not something a client-side module can do on
// Bedrock); it removes draw calls the game would waste on actors nobody can
// see, and can lift the V-Sync cap.
//
// The module hooks ActorRenderDispatcher::render - the single entry every
// entity and block-entity model (chests, signs, conduits, chalkboards) is
// drawn through - and skips the call when the actor is
//
//   * completely outside the view frustum,
//   * farther away than the configured limit, or
//   * (opt-in) hidden behind solid blocks.
//
// On top of that the module can
//
//   * cap how many actors one frame may draw (Entity Culling Budget),
//   * watch the frame rate and draw less while it stays low (Auto
//     Performance), and
//   * cap the frame rate itself (FPS Cap), which keeps a phone from
//     throttling in the first place, and
//   * draw only a share of the particles (Particle Density).
//
// Everything is fail-open: a camera or box that cannot be read, an actor
// close to the camera, and the local player are always drawn, so a wrong
// offset or a missing signature can only ever cost performance, never
// entities. Each test has its own switch in the menu.
class SodiumModule : public Module {
public:
    SodiumModule();
    ~SodiumModule() override;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;
    void onFrame() override;
    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

    // Settings, mirrored into the mod menu (see saveConfig). The menu nests a
    // setting under the toggle whose key is a prefix of its own, so the
    // entity-culling options deliberately share the "entityCulling" prefix.
    bool entityCulling = true;
    bool entityCullingFrustum = true;
    int entityCullingDistance = 128; // blocks
    // Also apply distance and occlusion culling to other players. Off by
    // default: a player behind a wall still has a name tag that shows
    // through it, so hiding only the body would look wrong.
    bool entityCullingPlayers = false;
    // Wall occlusion. Off by default: it costs ray traversal, and point
    // sampling can miss an actor that is only visible through a small gap.
    bool occlusionCulling = false;
    // Removes the V-Sync cap for the game surface (more frames, more heat).
    bool disableVSync = false;

    // Actors one frame may draw. Once a frame has drawn this many, anything
    // farther than 24 blocks is skipped until the next frame. 0 = no limit.
    int entityCullingBudget = 0;
    // Watches the frame rate and shortens the entity distance (and, at the
    // lowest levels, applies an entity budget) while it stays under
    // autoFpsThreshold; the settings above are restored as it recovers.
    bool autoPerformance = false;
    int autoFpsThreshold = 40; // FPS
    // Frame-rate cap for the game surface. 0 = off.
    int fpsCap = 0;
    // Share of the particles that is drawn, in percent. 100 = all of them,
    // 0 = none. The same particles are kept every frame, so nothing flickers.
    int particleDensity = 100;

    // Actors the dispatcher hook skipped / let through in the last frame
    // that finished rendering. Useful to confirm the module is doing
    // something; they are not shown in the menu.
    std::uint32_t culledLastFrame() const;
    std::uint32_t drawnLastFrame() const;

private:
    // Copies the settings into the atomics the render-thread hook reads.
    void publishSettings();
    // Applies the frame cap and feeds one frame into the frame-rate window.
    void paceFrame(std::chrono::steady_clock::time_point now);
    // Evaluates the frame-rate window once a second and moves the adaptive
    // quality level. Returns the frame rate the window measured (0 = no
    // measurement yet).
    double updateFrameRate(std::chrono::steady_clock::time_point now);

    bool m_hooksInstalled = false;

    // Frame pacing and the adaptive controller. Only touched from onFrame,
    // which the frame event calls on the render thread.
    sodium::AutoController m_auto;
    std::chrono::steady_clock::time_point m_lastFrame{};
    std::chrono::steady_clock::time_point m_windowStart{};
    double m_windowSlept = 0.0;
    unsigned m_windowFrames = 0;
    bool m_hasLastFrame = false;
    bool m_hasWindow = false;
};
