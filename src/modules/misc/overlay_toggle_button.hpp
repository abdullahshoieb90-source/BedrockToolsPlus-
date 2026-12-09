#pragma once

// Shared on-screen toggle button for the automation modules (Auto Armor,
// Chest Stealer, Auto Bow). They have no overlay of their own, so without a
// button the only way to switch them off mid-game is to leave the world and
// open the mod menu. This gives each one a floating keycap, built the same way
// Better F3's one is.
//
// Why the state travels in the *primary* icon and colors
// -----------------------------------------------------
// The launcher's ExternalButtonOverlay keeps a Java-side `active` flag that it
// only ever raises for a Hold or Toggle button; for a Click button it stays
// false for the lifetime of the overlay. Everything the launcher draws from
// the "active" half of a button definition -- activeIconData, activeBgColor,
// activeTextColor -- is therefore dead for a Click button. A module that wants
// its button to show whether it is on has to put that state in the *normal*
// icon and the *normal* colors, and re-register the definition when it
// changes. ExternalButtonRefresh then swaps the launcher's snapshot in place
// and calls applyConfigurationChanges(), which re-reads the icon and the
// colors, so the keycap updates without a hide/show flicker.
//
// Why not ButtonBehavior::Toggle, which would seem to be the obvious fit:
//   * the launcher owns that flag and offers no way to push a state into it,
//     so flipping the module from the mod menu (or a keybind) would leave the
//     keycap lying about what is on;
//   * ExternalButtonOverlay.hide() dispatches StateChanged(0) for an active
//     Toggle button, so merely hiding the overlay would switch the module off.
// A Click button has neither problem: the module stays the single owner of its
// own enabled state.
//
// Re-registering from inside the click handler is safe: the preloader's
// dispatcher copies the callback out of its registry under the lock and
// invokes the copy after releasing it, so neither the std::function being
// replaced nor the registry mutex is live while the handler runs.

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include <pl/ModMenu.hpp>

#include "../../launcher/ExternalButtonRefresh.hpp"
#include "overlay_button_style.hpp"

namespace overlaytoggle {

// The launcher clamps a button's scale into these ranges (width 0.6..4.0,
// height 0.6..2.0). Clamping here as well keeps what a module stores, what a
// test asserts and what the launcher draws in agreement, and keeps the tighter
// of the two bounds so a square keycap stays square.
constexpr float kMinScale = 0.6f;
constexpr float kMaxScale = 2.0f;

// Registering a duplicate button id is rejected by the preloader, so every
// definition change has to unregister first.
inline float clampScale(float scale) {
    if (!(scale > 0.0f)) return 1.0f;  // also catches NaN
    return std::clamp(scale, kMinScale, kMaxScale);
}

// What should be on screen for a given module state. Pure, so the choice is
// testable without a launcher.
struct ButtonPlan {
    bool visible = false;
    std::string icon;                  // the SVG actually handed over
    std::uint32_t textColor = 0;       // ARGB, opacity baked into the alpha
    float widthScale = 1.0f;
    float heightScale = 1.0f;
};

// Label text shown under/over the keycap; the launcher caps it at 32 chars.
constexpr std::size_t kMaxLabelLength = 32;

inline std::string clampLabel(std::string_view label) {
    std::string out(label);
    if (out.size() > kMaxLabelLength) out.resize(kMaxLabelLength);
    return out;
}

// Idle artwork is used while the module is off, active artwork while it is on.
// An empty active icon falls back to the idle one rather than drawing nothing.
inline ButtonPlan planButton(bool showButton,
                             bool moduleOn,
                             const std::string& idleSvg,
                             const std::string& activeSvg,
                             float opacity,
                             float scale) {
    ButtonPlan plan;
    plan.visible = showButton;
    if (!plan.visible) return plan;

    const std::string& chosen = (moduleOn && !activeSvg.empty()) ? activeSvg : idleSvg;
    plan.icon = overlaystyle::opacitySvg(chosen.c_str(), opacity);

    // White while off, the launcher's accent green while on, so the state
    // still reads on a build whose icon rasterizer fails and leaves the label.
    plan.textColor = overlaystyle::alphaColor(moduleOn ? 0x55FF55u : 0xFFFFFFu, opacity);

    const float clamped = clampScale(scale);
    plan.widthScale = clamped;
    plan.heightScale = clamped;
    return plan;
}

// Applies a plan: unregisters whatever is there, registers the new definition
// when the button is wanted, then asks the launcher to re-apply it to a
// visible overlay. Returns whether a button is registered afterwards.
template <class OnClick>
inline bool applyButton(const std::string& buttonId,
                        const std::string& moduleId,
                        std::string_view displayName,
                        std::string_view label,
                        const ButtonPlan& plan,
                        OnClick&& onClick) {
    pl::modmenu::unregisterButton(buttonId);
    if (moduleId.empty() || !plan.visible) {
        // Still refresh: the overlay for a button that just went away has to
        // be torn down too.
        bedrocktools::launcher::refreshExternalButtonsForModule(moduleId);
        return false;
    }

    const std::string labelText = clampLabel(label);
    pl::modmenu::ButtonBuilder builder(buttonId, std::string(displayName));
    builder.moduleId(moduleId)
        .label(labelText)
        .behavior(pl::modmenu::ButtonBehavior::Click)
        .defaultVisible(true)
        .stylePreset(pl::modmenu::ButtonStylePreset::Accent)
        // A zero color means "use the preset", so the launcher's own accent
        // background is kept; 0x00000001 is the transparent-but-not-zero value
        // Better F3 uses to say "draw no background of your own".
        .styleColors(0x00000001u, 0x00000001u, 0x00000001u)
        .svgIcon(plan.icon.c_str(), /*hideLabelWhenPresent=*/false)
        .textColor(plan.textColor)
        .sizeScale(plan.widthScale, plan.heightScale)
        .onEvent([cb = std::forward<OnClick>(onClick)](std::string_view,
                                                       pl::modmenu::ButtonEvent ev,
                                                       float) {
            if (ev == pl::modmenu::ButtonEvent::Click) cb();
        });
    const bool registered = builder.registerButton();
    bedrocktools::launcher::refreshExternalButtonsForModule(moduleId);
    return registered;
}

// ---------------------------------------------------------------------------
// Artwork
// ---------------------------------------------------------------------------
// One 54x54 Minecraft-style keycap per state, with a per-module glyph drawn
// inside it. Kept as printf-free string literals so the icons are byte
// identical between calls -- the launcher caches a rasterized icon per
// definition, and an identical definition costs nothing to re-register.

constexpr const char* kKeycapOpen =
    "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 54 54\">"
    "<rect x=\"1\" y=\"1\" width=\"52\" height=\"52\" rx=\"4\" fill=\"#262626\" "
    "fill-opacity=\"0.82\" stroke=\"#8A8A8A\" stroke-width=\"2\"/>"
    "<rect x=\"4\" y=\"4\" width=\"46\" height=\"46\" rx=\"2\" fill=\"none\" "
    "stroke=\"#4A4A4A\" stroke-width=\"1.5\"/>";

constexpr const char* kKeycapOpenActive =
    "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 54 54\">"
    "<rect x=\"1\" y=\"1\" width=\"52\" height=\"52\" rx=\"4\" fill=\"#1B3B24\" "
    "fill-opacity=\"0.88\" stroke=\"#55FF55\" stroke-width=\"2\"/>"
    "<rect x=\"4\" y=\"4\" width=\"46\" height=\"46\" rx=\"2\" fill=\"none\" "
    "stroke=\"#2D7A3E\" stroke-width=\"1.5\"/>";

constexpr const char* kKeycapClose = "</svg>";

// Each glyph is drawn in one flat color so the whole keycap can switch
// between the off and on look by swapping that color. lunasvg has no CSS
// cascade, so the color is written into every element instead of inherited.

// Chestplate: collar, body and two shoulder tabs.
inline std::string armorGlyph(const char* color) {
    const std::string c(color);
    return "<path d=\"M22 15 h10 v2 l-5 4 -5-4 z\" fill=\"" + c + "\"/>"
           "<rect x=\"21\" y=\"19\" width=\"12\" height=\"20\" rx=\"1\" fill=\"" + c + "\"/>"
           "<rect x=\"13\" y=\"19\" width=\"7\" height=\"11\" rx=\"1\" fill=\"" + c + "\"/>"
           "<rect x=\"34\" y=\"19\" width=\"7\" height=\"11\" rx=\"1\" fill=\"" + c + "\"/>";
}

// Chest: lid, base and the latch between them.
inline std::string chestGlyph(const char* color) {
    const std::string c(color);
    return "<rect x=\"13\" y=\"16\" width=\"28\" height=\"10\" rx=\"1\" fill=\"" + c + "\"/>"
           "<rect x=\"13\" y=\"27\" width=\"28\" height=\"13\" rx=\"1\" fill=\"" + c + "\"/>"
           "<rect x=\"24\" y=\"23\" width=\"6\" height=\"8\" rx=\"1\" fill=\"#1A1A1A\"/>"
           "<rect x=\"26\" y=\"25\" width=\"2\" height=\"4\" rx=\"1\" fill=\"" + c + "\"/>";
}

// Bow: curved limbs, straight string, nocked arrow.
inline std::string bowGlyph(const char* color) {
    const std::string c(color);
    return "<path d=\"M23 13 C35 20 35 34 23 41\" fill=\"none\" stroke=\"" + c +
           "\" stroke-width=\"3\" stroke-linecap=\"round\"/>"
           "<path d=\"M23 13 L23 41\" fill=\"none\" stroke=\"" + c + "\" stroke-width=\"1.5\"/>"
           "<path d=\"M14 27 H36\" fill=\"none\" stroke=\"" + c +
           "\" stroke-width=\"2.5\" stroke-linecap=\"round\"/>"
           "<path d=\"M42 27 L34 22 V32 Z\" fill=\"" + c + "\"/>";
}

// Crosshair: ring, four ticks, and a center dot (Aim Assist).
inline std::string aimGlyph(const char* color) {
    const std::string c(color);
    return "<circle cx=\"27\" cy=\"27\" r=\"11\" fill=\"none\" stroke=\"" + c +
           "\" stroke-width=\"3\"/>"
           "<path d=\"M27 8 V18 M27 36 V46 M8 27 H18 M36 27 H46\" fill=\"none\" stroke=\"" +
           c + "\" stroke-width=\"3\" stroke-linecap=\"round\"/>"
           "<circle cx=\"27\" cy=\"27\" r=\"2.5\" fill=\"" +
           c + "\"/>";
}

// Grey while off, green while on -- the same two-tone pair Better F3 uses.
constexpr const char* kIdleGlyphColor = "#D0D0D0";
constexpr const char* kActiveGlyphColor = "#7CFF7C";

// Wraps a glyph in the keycap frame for the requested state.
template <class GlyphFn>
inline std::string keycapIcon(GlyphFn&& glyph, bool active) {
    std::string svg(active ? kKeycapOpenActive : kKeycapOpen);
    svg += glyph(active ? kActiveGlyphColor : kIdleGlyphColor);
    svg += kKeycapClose;
    return svg;
}

} // namespace overlaytoggle
