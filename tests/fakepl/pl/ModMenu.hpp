// Host-side fake of the Preloader <pl/ModMenu.hpp> header for tests that
// include ModuleRegistry.hpp without the game. The struct layout mirrors
// the real preloader header (the one that ships in libpreloader.so on
// Android), so production code that targets the real header compiles
// unchanged against this stub. The DrawCommand layout and the image/texture
// registration API mirror the real preloader (LiteLDev/preloader-android
// include/pl/ModMenu.hpp) so module UI code can be built and
// unit-tested on the host. Nothing here is meant to be called — the
// only purpose is to let modules parse when compiled on a host without
// the LeviLauncher preloader.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pl::modmenu {

enum class ConfigType {
    Toggle,
    SliderInt,
    SliderFloat,
    Radio,
    Color,
    Keybind,
    Text,
    Button,
};

enum class DrawCommandType {
    Text,
    Rect,
    Line,
    RectFilled,
    CircleFilled,
    TriangleFilled,
    Image,
};

struct DrawCommand {
    DrawCommandType type{};
    float x{};
    float y{};
    float w{};
    float h{};
    float x3{}; // corner radius for Rect/RectFilled
    float y3{}; // extra Y coordinate (e.g. pointer/wing tip)
    std::uint32_t color{};
    float size{}; // line thickness or text size
    std::string text;
    std::string fontId;
    std::string imageId;
};

struct HudSurfaceSize {
    float width{};
    float height{};
};

inline HudSurfaceSize g_fakeHudSurfaceSize{1920.0f, 1080.0f};
inline HudSurfaceSize getHudSurfaceSize() { return g_fakeHudSurfaceSize; }

inline std::vector<DrawCommand> g_fakeSubmittedCommands;
inline std::string g_fakeSubmittedModuleId;

// Mirrors the real header (span-based) so the ModuleRegistry.hpp wrapper —
// which is an exact-match overload for std::vector — stays unambiguous.
inline void submitDrawCommands(std::string_view moduleId, std::span<const DrawCommand> cmds) {
    g_fakeSubmittedModuleId = std::string(moduleId);
    g_fakeSubmittedCommands.assign(cmds.begin(), cmds.end());
}

struct HudEditorElement {
    std::string elementId;
    std::string displayName;
    std::string positionKeyX;
    std::string positionKeyY;
    float x{};
    float y{};
    float width{};
    float height{};
    float gridSize{16.0f};
    float snapThreshold{12.0f};
    float gridGap{4.0f};
    std::uint32_t snapFlags{0};
};

inline void submitHudEditorElements(std::string_view, std::span<const HudEditorElement>) {}

inline bool registerImage(std::string_view, std::span<const unsigned char>,
                          int, int) {
    return true;
}

inline bool registerFont(std::string_view, std::span<const unsigned char>) {
    return true;
}

// Overlay button API, mirroring the builder calls the real header accepts
// (see the Zoom / Command Hotkey modules for the production usage).
enum class ButtonBehavior {
    Click,
    Hold,
    Toggle,
};

enum class ButtonEvent {
    Click,
    Down,
    Up,
    StateChanged,
    Scroll,
};

enum class ButtonStylePreset {
    Accent,
};

// The real launcher keeps every registered definition and draws from it, so
// the fake keeps one too. Host tests read it to assert what a module actually
// asked the launcher to show, and call fire() to replay a tap.
struct FakeButton {
    std::string id;
    std::string displayName;
    std::string moduleId;
    std::string label;
    std::string icon;
    std::string activeIcon;
    ButtonBehavior behavior = ButtonBehavior::Click;
    ButtonStylePreset preset = ButtonStylePreset::Accent;
    std::uint32_t textColor = 0;
    std::uint32_t activeTextColor = 0;
    float widthScale = 0.0f;
    float heightScale = 0.0f;
    bool defaultVisible = true;
    bool hideLabelWhenIconPresent = true;
    std::function<void(std::string_view, ButtonEvent, float)> onEvent;
};

struct FakeButtonRegistry {
    std::map<std::string, FakeButton> buttons;
    std::map<std::string, int> registerCount;
    std::map<std::string, int> unregisterCount;

    void reset() {
        buttons.clear();
        registerCount.clear();
        unregisterCount.clear();
    }
    bool has(std::string_view id) const {
        return buttons.find(std::string(id)) != buttons.end();
    }
    const FakeButton* find(std::string_view id) const {
        auto it = buttons.find(std::string(id));
        return it == buttons.end() ? nullptr : &it->second;
    }
    // Replays a launcher tap, which dispatches to a copy of the callback the
    // way the preloader's own dispatcher does -- so a handler is free to
    // unregister and re-register its own button.
    bool fire(std::string_view id, ButtonEvent ev = ButtonEvent::Click, float value = 1.0f) {
        const FakeButton* button = find(id);
        if (!button || !button->onEvent) return false;
        auto callback = button->onEvent;
        callback(id, ev, value);
        return true;
    }
};

inline FakeButtonRegistry& fakeButtons() {
    static FakeButtonRegistry registry;
    return registry;
}

class ButtonBuilder {
public:
    ButtonBuilder(std::string_view id, std::string_view displayName) {
        mInfo.id = std::string(id);
        mInfo.displayName = std::string(displayName);
    }

    ButtonBuilder& moduleId(std::string_view id) { mInfo.moduleId = std::string(id); return *this; }
    ButtonBuilder& label(std::string_view label) { mInfo.label = std::string(label); return *this; }
    ButtonBuilder& behavior(ButtonBehavior behavior) { mInfo.behavior = behavior; return *this; }
    ButtonBuilder& stylePreset(ButtonStylePreset preset) { mInfo.preset = preset; return *this; }
    ButtonBuilder& styleColors(std::uint32_t, std::uint32_t, std::uint32_t) { return *this; }
    ButtonBuilder& svgIcon(const char* svg, bool hideLabel = true) {
        mInfo.icon = svg ? svg : "";
        mInfo.hideLabelWhenIconPresent = hideLabel;
        return *this;
    }
    ButtonBuilder& activeSvgIcon(const char* svg) { mInfo.activeIcon = svg ? svg : ""; return *this; }
    ButtonBuilder& textColor(std::uint32_t color) { mInfo.textColor = color; return *this; }
    ButtonBuilder& activeTextColor(std::uint32_t color) { mInfo.activeTextColor = color; return *this; }
    ButtonBuilder& sizeScale(float w, float h) {
        mInfo.widthScale = w;
        mInfo.heightScale = h;
        return *this;
    }
    ButtonBuilder& defaultVisible(bool visible) { mInfo.defaultVisible = visible; return *this; }

    template <class Handler>
    ButtonBuilder& onEvent(Handler&& handler) {
        mInfo.onEvent = std::forward<Handler>(handler);
        return *this;
    }

    // The preloader rejects a duplicate id, so the fake does too.
    bool registerButton() const {
        auto& registry = fakeButtons();
        if (mInfo.id.empty() || mInfo.moduleId.empty()) return false;
        if (registry.has(mInfo.id)) return false;
        registry.buttons[mInfo.id] = mInfo;
        ++registry.registerCount[mInfo.id];
        return true;
    }

private:
    FakeButton mInfo;
};

inline void unregisterButton(std::string_view id) {
    auto& registry = fakeButtons();
    const std::string key(id);
    if (registry.buttons.erase(key) > 0) ++registry.unregisterCount[key];
}

} // namespace pl::modmenu
