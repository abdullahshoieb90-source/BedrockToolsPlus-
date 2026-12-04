// Host tests for the shared on-screen toggle keycap used by Auto Armor,
// Chest Stealer and Auto Bow.
//
// Build:
//   g++ -std=c++20 -Wall -Wextra -I src -I include -I tests/fakepl
//       -I tests/fakejson tests/overlaytoggle_test.cpp
//       src/launcher/ExternalButtonRefresh.cpp -o /tmp/overlaytoggle_test
//
// The launcher itself is not here, so what is asserted is the definition a
// module hands over: whether a button exists at all, which artwork and colors
// it carries, and that a tap reaches the module. tests/fakepl's ModMenu stub
// records those definitions the way the preloader's registry would.

#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>

#include "modules/misc/overlay_toggle_button.hpp"

namespace {

bool contains(const std::string& haystack, const char* needle) {
    return haystack.find(needle) != std::string::npos;
}

// Rough count of how many times a color shows up, to tell the off artwork
// from the on artwork without pinning exact path data.
int occurrences(const std::string& haystack, const char* needle) {
    int count = 0;
    for (std::size_t at = haystack.find(needle); at != std::string::npos;
         at = haystack.find(needle, at + std::strlen(needle))) {
        ++count;
    }
    return count;
}

// ---------------------------------------------------------------------------

void testPlanVisibilityAndArtwork() {
    const std::string idle = overlaytoggle::keycapIcon(overlaytoggle::armorGlyph, false);
    const std::string active = overlaytoggle::keycapIcon(overlaytoggle::armorGlyph, true);

    // The two states have to be visibly different, otherwise the keycap can
    // never say whether the module is on.
    assert(idle != active);
    assert(contains(idle, "#D0D0D0"));
    assert(!contains(idle, "#7CFF7C"));
    assert(contains(active, "#7CFF7C"));
    assert(!contains(active, "#D0D0D0"));
    // The frame changes with the state too, not just the glyph.
    assert(contains(idle, "#8A8A8A"));
    assert(contains(active, "#55FF55"));
    // Every glyph element is colored explicitly: lunasvg has no CSS cascade,
    // so an inherited fill would come out black.
    assert(occurrences(active, "#7CFF7C") >= 4);

    // Hidden means no definition at all, whatever the module state.
    for (bool moduleOn : {false, true}) {
        const auto hidden = overlaytoggle::planButton(false, moduleOn, idle, active, 1.0f, 1.0f);
        assert(!hidden.visible);
        assert(hidden.icon.empty());
    }

    // Visible: the artwork follows the module state.
    const auto off = overlaytoggle::planButton(true, false, idle, active, 1.0f, 1.0f);
    assert(off.visible);
    assert(contains(off.icon, "#D0D0D0"));
    const auto on = overlaytoggle::planButton(true, true, idle, active, 1.0f, 1.0f);
    assert(on.visible);
    assert(contains(on.icon, "#7CFF7C"));
    assert(off.icon != on.icon);

    // The label color carries the state as well, so the state still reads on
    // a build whose SVG rasterizer gives up and leaves only the text.
    assert(off.textColor == 0xFFFFFFFFu);
    assert(on.textColor == 0xFF55FF55u);

    // An empty active icon falls back to the idle artwork instead of asking
    // the launcher to draw nothing.
    const auto fallback = overlaytoggle::planButton(true, true, idle, std::string(), 1.0f, 1.0f);
    assert(fallback.visible);
    assert(fallback.icon == off.icon);

    std::cout << "[PASS] plan visibility, two-state artwork and label color\n";
}

void testPlanOpacityAndScaleClamp() {
    const std::string idle = overlaytoggle::keycapIcon(overlaytoggle::chestGlyph, false);
    const std::string active = overlaytoggle::keycapIcon(overlaytoggle::chestGlyph, true);

    // Fully opaque keeps the SVG byte-identical, so the launcher's rasterized
    // icon cache is not invalidated for nothing.
    const auto opaque = overlaytoggle::planButton(true, false, idle, active, 1.0f, 1.0f);
    assert(opaque.icon == idle);
    assert((opaque.textColor >> 24) == 0xFFu);

    // A faded button carries its opacity inside the definition: the launcher
    // hosts the view, so a module cannot fade it from outside.
    const auto faded = overlaytoggle::planButton(true, false, idle, active, 0.5f, 1.0f);
    assert(contains(faded.icon, "opacity=\"0.500\""));
    assert((faded.textColor >> 24) == 128u);

    // Opacity is clamped so a button can never become invisible and
    // untappable.
    const auto floored = overlaytoggle::planButton(true, false, idle, active, 0.0f, 1.0f);
    assert((floored.textColor >> 24) >= 12u);

    // Scale is clamped into the launcher's own range, and stays square.
    const auto tiny = overlaytoggle::planButton(true, false, idle, active, 1.0f, 0.01f);
    assert(tiny.widthScale == overlaytoggle::kMinScale);
    assert(tiny.heightScale == overlaytoggle::kMinScale);
    const auto huge = overlaytoggle::planButton(true, false, idle, active, 1.0f, 99.0f);
    assert(huge.widthScale == overlaytoggle::kMaxScale);
    assert(huge.heightScale == overlaytoggle::kMaxScale);
    // Nonsense (0, negative, NaN) falls back to 1.0 rather than to the floor.
    for (float bad : {0.0f, -3.0f, std::nanf("")}) {
        const auto sane = overlaytoggle::planButton(true, false, idle, active, 1.0f, bad);
        assert(sane.widthScale == 1.0f);
        assert(sane.heightScale == 1.0f);
    }

    std::cout << "[PASS] opacity baked into icon and text, scale clamped\n";
}

void testApplyRegistersUnregistersAndDispatches() {
    auto& registry = pl::modmenu::fakeButtons();
    registry.reset();

    const std::string idle = overlaytoggle::keycapIcon(overlaytoggle::bowGlyph, false);
    const std::string active = overlaytoggle::keycapIcon(overlaytoggle::bowGlyph, true);
    const std::string id = "demo_toggle";
    const std::string moduleId = "demo.Module";

    int taps = 0;
    auto tap = [&taps] { ++taps; };

    // Hidden: nothing is registered, and the id is left clean.
    const auto hidden = overlaytoggle::planButton(false, false, idle, active, 1.0f, 1.0f);
    assert(!overlaytoggle::applyButton(id, moduleId, "Demo", "D", hidden, tap));
    assert(!registry.has(id));

    // Visible: registered with the off artwork.
    const auto off = overlaytoggle::planButton(true, false, idle, active, 1.0f, 1.0f);
    assert(overlaytoggle::applyButton(id, moduleId, "Demo", "D", off, tap));
    const auto* button = registry.find(id);
    assert(button != nullptr);
    assert(button->moduleId == moduleId);
    assert(button->displayName == "Demo");
    assert(button->label == "D");
    assert(contains(button->icon, "#D0D0D0"));
    // Click, not Toggle: the launcher never raises its own active flag for a
    // Click button, which is exactly why the state lives in the icon above.
    // A Toggle button would also dispatch StateChanged(0) from hide(), which
    // would switch the module off whenever the overlay is hidden.
    assert(button->behavior == pl::modmenu::ButtonBehavior::Click);
    // The label is kept next to the icon rather than suppressed by it.
    assert(!button->hideLabelWhenIconPresent);

    // A tap reaches the module.
    assert(registry.fire(id));
    assert(taps == 1);
    // Only a Click is a toggle; a stray Down/Up/StateChanged must not be one,
    // or hiding an overlay would silently switch the module off.
    assert(registry.fire(id, pl::modmenu::ButtonEvent::StateChanged, 0.0f));
    assert(taps == 1);

    // Re-applying with the on artwork replaces the definition in place: the
    // preloader rejects a duplicate id, so applyButton has to unregister
    // first, and the test asserts that it does.
    const auto on = overlaytoggle::planButton(true, true, idle, active, 1.0f, 1.0f);
    assert(overlaytoggle::applyButton(id, moduleId, "Demo", "D", on, tap));
    assert(registry.registerCount[id] == 2);
    assert(registry.unregisterCount[id] == 1);
    button = registry.find(id);
    assert(button != nullptr);
    assert(contains(button->icon, "#7CFF7C"));

    // Going back to hidden tears the button down again.
    assert(!overlaytoggle::applyButton(id, moduleId, "Demo", "D", hidden, tap));
    assert(!registry.has(id));
    assert(registry.unregisterCount[id] == 2);

    std::cout << "[PASS] apply registers, replaces in place, tears down and dispatches\n";
}

void testApplyRefusesAnUnnamedModule() {
    auto& registry = pl::modmenu::fakeButtons();
    registry.reset();

    const std::string idle = overlaytoggle::keycapIcon(overlaytoggle::armorGlyph, false);
    const auto plan = overlaytoggle::planButton(true, false, idle, idle, 1.0f, 1.0f);

    // Before the launcher has registered the module there is no module id to
    // attach a button to; the preloader would reject it, so do not even ask.
    assert(!overlaytoggle::applyButton("orphan_toggle", std::string(), "Demo", "D", plan, [] {}));
    assert(!registry.has("orphan_toggle"));

    // A label longer than the launcher's 32-char cap is trimmed here, so what
    // a test sees and what the launcher stores agree.
    const std::string longLabel(80, 'x');
    assert(overlaytoggle::applyButton("long_toggle", "demo.Module", "Demo", longLabel, plan, [] {}));
    const auto* button = registry.find("long_toggle");
    assert(button != nullptr);
    assert(button->label.size() == overlaytoggle::kMaxLabelLength);

    std::cout << "[PASS] no module id means no button; long labels are trimmed\n";
}

void testHandlerMayRebuildItsOwnButton() {
    auto& registry = pl::modmenu::fakeButtons();
    registry.reset();

    const std::string idle = overlaytoggle::keycapIcon(overlaytoggle::chestGlyph, false);
    const std::string active = overlaytoggle::keycapIcon(overlaytoggle::chestGlyph, true);
    const std::string id = "selfrebuild_toggle";

    // This is the pattern every module uses: the click handler flips the
    // module and immediately re-registers the button with the other artwork.
    // It is safe because the dispatcher invokes a copy of the callback with
    // its registry lock released -- the fake replays that exact behaviour.
    bool moduleOn = false;
    std::function<void()> rebuild;
    rebuild = [&] {
        moduleOn = !moduleOn;
        const auto plan = overlaytoggle::planButton(true, moduleOn, idle, active, 1.0f, 1.0f);
        overlaytoggle::applyButton(id, "demo.Module", "Demo", "D", plan, rebuild);
    };

    const auto first = overlaytoggle::planButton(true, moduleOn, idle, active, 1.0f, 1.0f);
    assert(overlaytoggle::applyButton(id, "demo.Module", "Demo", "D", first, rebuild));
    assert(contains(registry.find(id)->icon, "#D0D0D0"));

    assert(registry.fire(id));
    assert(moduleOn);
    assert(registry.has(id));
    assert(contains(registry.find(id)->icon, "#7CFF7C"));

    assert(registry.fire(id));
    assert(!moduleOn);
    assert(contains(registry.find(id)->icon, "#D0D0D0"));

    std::cout << "[PASS] a click handler may unregister and rebuild its own button\n";
}

void testEachModuleHasItsOwnGlyph() {
    // Three packs can be installed side by side, so the keycaps have to be
    // told apart at a glance.
    const std::string armor = overlaytoggle::keycapIcon(overlaytoggle::armorGlyph, false);
    const std::string chest = overlaytoggle::keycapIcon(overlaytoggle::chestGlyph, false);
    const std::string bow = overlaytoggle::keycapIcon(overlaytoggle::bowGlyph, false);
    assert(armor != chest);
    assert(chest != bow);
    assert(armor != bow);

    // All three are well-formed single-root SVGs the launcher can rasterize.
    for (const auto* svg : {&armor, &chest, &bow}) {
        assert(svg->rfind("<svg", 0) == 0);
        assert(contains(*svg, "viewBox=\"0 0 54 54\""));
        assert(svg->size() > std::strlen("</svg>"));
        assert(svg->compare(svg->size() - 6, 6, "</svg>") == 0);
        assert(occurrences(*svg, "<svg") == 1);
    }

    std::cout << "[PASS] each module gets its own well-formed keycap\n";
}

} // namespace

int main() {
    testPlanVisibilityAndArtwork();
    testPlanOpacityAndScaleClamp();
    testApplyRegistersUnregistersAndDispatches();
    testApplyRefusesAnUnnamedModule();
    testHandlerMayRebuildItsOwnButton();
    testEachModuleHasItsOwnGlyph();
    std::cout << "ALL OVERLAY TOGGLE BUTTON TESTS PASSED\n";
    return 0;
}
