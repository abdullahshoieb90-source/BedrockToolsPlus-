#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "betterf3_logic.hpp"
#include "../ModuleRegistry.hpp"

class BetterF3Module : public Module {
public:
    // General settings (exposed to LeviLauncher ModMenu).
    bool autoStart = true;
    bool showF3Button = true;
    int nativeCoordsMode = bedrocktools::betterf3::kNativeCoordsAlwaysHide;
    bool shadowText = true;
    bool whiteText = false;
    bool spaceModules = true;
    bool enableAnimations = true;
    float animationSpeed = 1.0f;
    float fontScale = 1.0f;
    std::string backgroundColor = "#505050";
    float backgroundOpacity = bedrocktools::betterf3::kDefaultBgOpacity;
    bool hideInContainer = true;
    bool memoryColorToggle = true;

    // Individual BetterF3 module toggles.
    bool showMinecraft = true;
    bool showFps = true;
    bool showCoords = true;
    bool showLocation = true;
    bool showEntities = true;
    bool showServer = true;
    bool showGraphics = true;
    bool showSystem = true;
    bool showTarget = true;

    BetterF3Module();
    ~BetterF3Module() override;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;
    void onFrame() override;
    bool onKeyEvent(int keyCode, bool down) override;
    void onMenuRegistered() override;
    bool onMenuConfigChanged(std::string_view key, std::string_view value) override;

    void saveConfig(nlohmann::json& j) override;
    void loadConfig(const nlohmann::json& j) override;

    // Toggle / query debug HUD visibility (independent from module enable so
    // keyboard F3 or the floating F3 button can toggle smoothly with animation).
    void toggleOverlay();
    void setOverlayOpen(bool open);
    bool isOverlayOpen() const noexcept;
    bool shouldCollectWorldTelemetry() const noexcept;

    // Native Bedrock coordinates suppression (hides forced server coordinates).
    void setNativeCoordsMode(int mode);
    bool shouldSuppressNativeCoords() const noexcept;

    // Pure snapshot helper used both at runtime and in host tests.
    bedrocktools::betterf3::Config buildConfig() const;
    bedrocktools::betterf3::DebugSnapshot currentSnapshot() const;

    // Update world telemetry from the game tick thread (preserving live FPS/system stats).
    void updateWorldSnapshot(const bedrocktools::betterf3::DebugSnapshot& worldSnapshot);

    // Test injection hook for feeding a fully deterministic snapshot on host tests.
    void setSnapshotForTest(const bedrocktools::betterf3::DebugSnapshot& snapshot);

private:
    void installNativeHooks();
    void registerMinecraftFont();
    void registerOverlayButton();
    void clearOverlay();
    void refreshSystemStatsLocked(bedrocktools::betterf3::DebugSnapshot& snap);

    std::atomic<bool> mOverlayOpen{true};
    std::atomic<bool> mContainerOpen{false};
    std::atomic<int> mNativeCoordsMode{bedrocktools::betterf3::kNativeCoordsAlwaysHide};
    bool mFontRegistered = false;
    bool mButtonRegistered = false;
    bool mOverlayDrawn = false;
    bool mHooksInstalled = false;

    std::chrono::steady_clock::time_point mLastFrameTime{};
    std::chrono::steady_clock::time_point mLastSystemRefresh{};
    bedrocktools::betterf3::FpsTracker mFpsTracker{};
    bedrocktools::betterf3::SlideAnimator mAnimator{};

    mutable std::mutex mSnapshotMutex;
    bedrocktools::betterf3::DebugSnapshot mSnapshot{};
    bool mUseInjectedSnapshot = false;
};

extern BetterF3Module* g_betterF3Mod;
