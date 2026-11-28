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
#include <span>
#include <string>
#include <string_view>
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

// Snap flags accepted by HudEditorElement::snapFlags.
enum HudSnapFlags : std::uint32_t {
    HudSnapNone = 0,
    HudSnapGrid = 1u << 0,
    HudSnapElements = 1u << 1,
    HudSnapScreenCenter = 1u << 2,
};

// Mirrors the real header (span-based) so the ModuleRegistry.hpp wrapper —
// which is an exact-match overload for std::vector — stays unambiguous.
//
// The submissions are recorded so host tests can assert on what a module
// asked the launcher to draw without having to re-declare these functions.
inline std::vector<DrawCommand>& lastDrawCommands() {
    static std::vector<DrawCommand> commands;
    return commands;
}

inline void submitDrawCommands(std::string_view, std::span<const DrawCommand> commands) {
    lastDrawCommands().assign(commands.begin(), commands.end());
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

inline std::vector<HudEditorElement>& lastHudEditorElements() {
    static std::vector<HudEditorElement> elements;
    return elements;
}

inline void submitHudEditorElements(std::string_view, std::span<const HudEditorElement> elements) {
    lastHudEditorElements().assign(elements.begin(), elements.end());
}

inline bool registerImage(std::string_view, std::span<const unsigned char>,
                          int, int) {
    return true;
}

// Records the last registered font id so tests can assert that the bundled
// pixel font was registered (and under which name).
inline std::string& lastRegisteredFontId() {
    static std::string id;
    return id;
}

inline bool registerFont(std::string_view fontId, std::span<const unsigned char> bytes) {
    lastRegisteredFontId().assign(fontId);
    return !bytes.empty();
}

// Overlay button API, mirroring the builder calls the real header accepts
// (see the Zoom / Command Hotkey modules for the production usage).
enum class ButtonBehavior {
    Click,
    Toggle,
};

enum class ButtonEvent {
    Click,
    StateChanged,
};

enum class ButtonStylePreset {
    Accent,
};

class ButtonBuilder {
public:
    ButtonBuilder(std::string_view id, std::string_view label)
        : mId(id), mLabel(label) {}

    ButtonBuilder& moduleId(std::string_view id) { mModuleId = id; return *this; }
    ButtonBuilder& label(std::string_view label) { mLabel = label; return *this; }
    ButtonBuilder& behavior(ButtonBehavior behavior) { mBehavior = behavior; return *this; }
    ButtonBuilder& stylePreset(ButtonStylePreset preset) { mPreset = preset; return *this; }
    ButtonBuilder& styleColors(std::uint32_t, std::uint32_t, std::uint32_t) { return *this; }
    ButtonBuilder& svgIcon(const char*, bool = true) { return *this; }
    ButtonBuilder& activeSvgIcon(const char*) { return *this; }
    ButtonBuilder& textColor(std::uint32_t) { return *this; }
    ButtonBuilder& activeTextColor(std::uint32_t) { return *this; }
    ButtonBuilder& sizeScale(float, float) { return *this; }
    ButtonBuilder& defaultVisible(bool) { return *this; }

    template <class Handler>
    ButtonBuilder& onEvent(Handler&&) { return *this; }

    bool registerButton() { return true; }

private:
    std::string_view mId;
    std::string_view mLabel;
    std::string_view mModuleId;
    ButtonBehavior mBehavior = ButtonBehavior::Click;
    ButtonStylePreset mPreset = ButtonStylePreset::Accent;
};

inline void unregisterButton(std::string_view) {}

} // namespace pl::modmenu
