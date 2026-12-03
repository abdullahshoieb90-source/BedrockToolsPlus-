#pragma once

#include "../Module.hpp"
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

    // Actors the dispatcher hook skipped / let through in the last frame
    // that finished rendering. Useful to confirm the module is doing
    // something; they are not shown in the menu.
    std::uint32_t culledLastFrame() const;
    std::uint32_t drawnLastFrame() const;

private:
    // Copies the settings into the atomics the render-thread hook reads.
    void publishSettings();

    bool m_hooksInstalled = false;
};
