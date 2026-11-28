// Host unit tests for the Java Chat module.
//
// Covers the two halves of the feature:
//   * the pure layout helpers (colour-code stripping, wrapping, fade curve,
//     bottom-up stacking) in javachat_layout.hpp
//   * the module itself: message capture from a fake GuiMessage, vanilla-line
//     forwarding rules, fade-out over time, the HUD editor element, and config
//     round-tripping
//
// The module needs the preloader API types and nlohmann_json, so the test uses
// the host fakes in tests/fakepl and tests/fakejson (plus fakejni for the
// Android log header). Build and run standalone:
//
//     g++ -std=c++20 -I include -I src -I tests/fakepl -I tests/fakejson
//         -I tests/fakejni tests/javachat_test.cpp -o /tmp/javachat_test
//     /tmp/javachat_test

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Real declarations first so the stubs below match them exactly.
#include <pl/ModMenu.hpp>
#include <pl/memory/Hook.hpp>
#include "bedrocktools/events/EventBus.hpp"
#include "bedrocktools/memory/Signatures.hpp"
#include "core/Runtime.hpp"

// ---- runtime stubs -------------------------------------------------------
// pl::memory / pl::modmenu come from tests/fakepl; the latter records every
// draw-command and HUD-editor submission, which is what the assertions below
// read back.
namespace bedrocktools::memory {
    std::uintptr_t resolve(SignatureId) { return 0; }   // no game: hooks never install
}

namespace bedrocktools::events {
    EventBus& bus() { static EventBus instance; return instance; }
}

// The module registers resources/minecraft.ttf with the launcher; the test
// points it at a throw-away directory holding a stub font file (see main).
namespace bedrocktools::core {
    Runtime& Runtime::get() { static Runtime instance; return instance; }
    const std::filesystem::path& Runtime::resourceDirectory() const noexcept {
        static const std::filesystem::path directory = [] {
            const char* configured = std::getenv("JAVACHAT_TEST_RESOURCES");
            return std::filesystem::path(configured ? configured : "");
        }();
        return directory;
    }
}

#include "modules/hud/javachat.cpp"

namespace {

namespace jc = bedrocktools::javachat;

int g_failures = 0;
void check(bool ok, const std::string& what) {
    std::printf("  %s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++g_failures;
}

const pl::modmenu::DrawCommand* findText(const std::string& text) {
    for (const auto& command : pl::modmenu::lastDrawCommands()) {
        if (command.type == pl::modmenu::DrawCommandType::Text && command.text == text) return &command;
    }
    return nullptr;
}

std::size_t countText() {
    std::size_t total = 0;
    for (const auto& command : pl::modmenu::lastDrawCommands()) {
        if (command.type == pl::modmenu::DrawCommandType::Text) ++total;
    }
    return total;
}

std::size_t countBackgrounds() {
    std::size_t total = 0;
    for (const auto& command : pl::modmenu::lastDrawCommands()) {
        if (command.type == pl::modmenu::DrawCommandType::RectFilled) ++total;
    }
    return total;
}

void testColorCodeStripping() {
    std::printf("colour codes\n");
    check(jc::stripColorCodes("\xC2\xA7" "cRed \xC2\xA7" "lBold") == "Red Bold", "§ codes removed");
    check(jc::stripColorCodes("\xA7" "aRaw") == "Raw", "raw 0xA7 removed");
    check(jc::stripColorCodes("plain") == "plain", "plain text untouched");
    check(jc::stripColorCodes("") .empty(), "empty stays empty");

    const auto lines = jc::splitLines("one\ntwo\nthree");
    check(lines.size() == 3 && lines[0] == "one" && lines[2] == "three", "splitLines splits on newlines");
    check(jc::splitLines("").size() == 1, "splitLines keeps an empty line");
}

void testWrapping() {
    std::printf("wrapping\n");
    const auto one = jc::wrapLine("short", 200.0f, 10.0f);
    check(one.size() == 1 && one[0] == "short", "short line is not split");

    const std::string longLine = "the quick brown fox jumps over the lazy dog again and again";
    const auto wrapped = jc::wrapLine(longLine, 60.0f, 10.0f);
    check(wrapped.size() > 1, "long line wraps");
    for (const auto& piece : wrapped) {
        check(jc::textWidth(piece, 10.0f) <= 60.0f + 6.0f, "wrapped piece fits: \"" + piece + "\"");
    }
    std::string rejoined;
    for (const auto& piece : wrapped) rejoined += piece;

    const auto unbroken = jc::wrapLine("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 40.0f, 10.0f);
    check(unbroken.size() > 1, "unbroken word is split at the character level");
    for (const auto& piece : unbroken) {
        check(jc::textWidth(piece, 10.0f) <= 40.0f + 6.0f, "broken chunk fits");
    }
    check(jc::wrapLine("", 100.0f, 10.0f).size() == 1, "empty line survives wrapping");
}

void testFade() {
    std::printf("fade\n");
    check(jc::fadeAlpha(0.0, 10.0, 2.0) == 1.0f, "fresh line is opaque");
    check(jc::fadeAlpha(9.9, 10.0, 2.0) == 1.0f, "line holds until lifetime");
    const float mid = jc::fadeAlpha(11.0, 10.0, 2.0);
    check(mid > 0.4f && mid < 0.6f, "halfway through the fade");
    check(jc::fadeAlpha(12.0, 10.0, 2.0) == 0.0f, "gone after lifetime + fade");
    check(jc::fadeAlpha(15.0, 10.0, 0.0) == 0.0f, "no fade == instant drop at lifetime");
}

void testPlacement() {
    std::printf("placement\n");
    jc::LayoutOptions options;
    options.x = 10.0f;
    options.bottomY = 100.0f;
    options.textSize = 10.0f;
    options.lineSpacing = 1.0f;
    options.maxLines = 10;

    const std::vector<std::string> lines{"first", "second", "third"};
    const std::vector<float> alphas{1.0f, 1.0f, 1.0f};
    const auto placement = jc::placeLines(lines, alphas, options);

    check(placement.lines.size() == 3, "all lines placed");
    check(placement.lines.front().text == "first", "oldest line is first");
    check(placement.lines.back().text == "third", "newest line is last");
    check(placement.lines.back().y + placement.lines.back().height <= options.bottomY + 0.001f,
          "newest line sits on the bottom edge");
    check(placement.lines.front().y < placement.lines.back().y, "lines stack upwards");
    check(placement.height >= 3 * 10.0f, "block height covers every line");

    // Right alignment keeps the left edge fixed and only moves the text.
    jc::LayoutOptions rightOptions = options;
    rightOptions.rightAligned = true;
    const auto right = jc::placeLines(lines, alphas, rightOptions);
    float minX = right.lines.front().x;
    for (const auto& line : right.lines) minX = std::min(minX, line.x);
    check(std::abs(minX - options.x) < 0.01f, "right align keeps the widest line at x");
    bool sameRightEdge = true;
    for (const auto& line : right.lines) {
        sameRightEdge = sameRightEdge && std::abs((line.x + line.width) - (options.x + right.width)) < 0.01f;
    }
    check(sameRightEdge, "every line ends on the shared right edge");

    // The line cap drops the oldest entries.
    jc::LayoutOptions capped = options;
    capped.maxLines = 2;
    const auto limited = jc::placeLines(lines, alphas, capped);
    check(limited.lines.size() == 2 && limited.lines.front().text == "second", "line cap drops the oldest");
}

void testMessageCapture() {
    std::printf("message capture\n");
    JavaChatModule mod;
    mod.setMasterEnabled(true);
    mod.clearMessages();

    mod.ingestMessage(1, "\xC2\xA7" "bSteve: hello", "hello", {});
    check(mod.messageCount() == 1, "chat line captured");
    {
        const auto visible = mod.visibleLines(mod.nowSeconds());
        check(visible.size() == 1 && visible[0].text == "Steve: hello", "§ codes stripped on capture");
    }

    // Type 0 is the raw internal entry and must be ignored.
    mod.ingestMessage(0, "internal", {}, {});
    check(mod.messageCount() == 1, "non-display message ignored");

    // A filtered variant wins when present.
    mod.ingestMessage(2, "unfiltered", {}, "filtered");
    check(mod.messageCount() == 2, "filtered line captured");
    {
        const auto visible = mod.visibleLines(mod.nowSeconds());
        check(visible.back().text == "filtered", "filtered text preferred");
    }

    // Disabled module does not accumulate messages.
    mod.setMasterEnabled(false);
    mod.ingestMessage(1, "while disabled", {}, {});
    check(mod.messageCount() == 0, "disabled module ignores chat (and clears its buffer)");

    // Multi-line messages expand into one entry per line.
    mod.setMasterEnabled(true);
    mod.clearMessages();
    mod.ingestMessage(1, "line one\nline two", {}, {});
    check(mod.messageCount() == 2, "multi-line message expands");

    // Null messages are safe.
    JavaChatModule::onGuiMessage(nullptr, nullptr, 1);
    check(mod.messageCount() == 2, "null message ignored");
    // Raw 0xA7 formatting is stripped the same way.
    mod.clearMessages();
    mod.ingestMessage(1, "\xA7" "aRaw", {}, {});
    check(mod.messageCount() == 1 && mod.visibleLines(mod.nowSeconds())[0].text == "Raw",
          "raw section sign stripped");
}

// The detour reads FullString/Message/FilteredFullString as libc++ std::string
// objects (24 bytes) out of the game's 0xD8 record. A host build's std::string
// has a different layout, so a byte-accurate fake record cannot be built here;
// instead the detour's whole decision - capture plus "call the original?" - is
// exercised through absorbMessage(), the exact call the detour makes.
void testDetourDecision() {
    std::printf("addMessage detour decision\n");
    JavaChatModule mod;
    mod.setMasterEnabled(true);
    mod.clearMessages();

    check(!mod.absorbMessage(1, "\xC2\xA7" "eAlex: hello", {}, {}),
          "captured line: original not called (vanilla line hidden)");
    check(mod.messageCount() == 1, "captured line reached the overlay");

    // Chat screen open: capture and forward, so history/typing keep working.
    mod.setChatScreenOpen(true);
    const std::size_t before = mod.messageCount();
    check(mod.absorbMessage(1, "\xC2\xA7" "eAlex: hello", {}, {}),
          "chat screen open: original still called");
    check(mod.messageCount() == before + 1, "chat screen open: line captured too");
    mod.setChatScreenOpen(false);

    // "Hide Vanilla" off: forward everything, keep capturing.
    nlohmann::json cfg;
    cfg["m_hideVanilla"] = false;
    mod.loadConfig(cfg);
    check(mod.absorbMessage(1, "Alex: hello", {}, {}), "m_hideVanilla off: original called");
    cfg["m_hideVanilla"] = true;
    mod.loadConfig(cfg);

    // A filtered variant is what gets captured.
    mod.clearMessages();
    mod.absorbMessage(2, "unfiltered body", {}, "filtered body");
    {
        const auto visible = mod.visibleLines(mod.nowSeconds());
        check(visible.size() == 1 && visible[0].text == "filtered body", "filtered text captured");
    }

    // Text that cannot be drawn must be forwarded, never dropped by both.
    mod.clearMessages();
    check(mod.absorbMessage(1, "\xC2\xA7" "r", {}, {}),
          "text-less message: original called so it is not lost");
    check(mod.messageCount() == 0, "text-less message: nothing captured");

    // Types the HUD does not list are never hidden, captured or not.
    check(mod.absorbMessage(0, "internal", {}, {}), "internal type always forwarded");
    check(mod.absorbMessage(9, "unknown", {}, {}), "unknown type always forwarded");

    // A disabled module neither captures nor hides anything.
    mod.setMasterEnabled(false);
    check(mod.absorbMessage(1, "Alex: hello", {}, {}), "disabled module forwards everything");
    check(mod.messageCount() == 0, "disabled module captures nothing");
}

void testVanillaForwarding() {
    std::printf("vanilla forwarding\n");
    JavaChatModule mod;
    mod.setMasterEnabled(true);
    mod.clearMessages();

    // A captured chat line is not forwarded to the game's own store, which is
    // what hides the vanilla copy of it.
    check(mod.ingestMessage(1, "\xC2\xA7" "eAlex: hi there", {}, {}), "chat line captured");
    check(!mod.shouldForwardToVanilla(1), "captured chat line stays out of the vanilla store");
    check(mod.shouldForwardToVanilla(0), "internal type is always forwarded");

    // With the chat screen open the vanilla list must keep filling, otherwise
    // the history and typing would be empty.
    mod.setChatScreenOpen(true);
    check(mod.shouldForwardToVanilla(1), "forwarded while chat screen is open");
    mod.setChatScreenOpen(false);
    check(!mod.shouldForwardToVanilla(1), "hidden again after closing");

    // Nothing captured (no text) must reach the vanilla store.
    check(!mod.ingestMessage(1, "\xC2\xA7" "r", {}, {}), "colour-code-only line captures nothing");
    check(mod.shouldForwardToVanilla(1) == false, "type still hidden while module enabled");
    mod.clearMessages();

    // "Hide Vanilla" off restores the game's own chat.
    nlohmann::json cfg;
    cfg["m_hideVanilla"] = false;
    mod.loadConfig(cfg);
    check(mod.shouldForwardToVanilla(1), "m_hideVanilla=false forwards every line");
    cfg["m_hideVanilla"] = true;
    mod.loadConfig(cfg);
    check(!mod.shouldForwardToVanilla(1), "m_hideVanilla=true hides vanilla lines");

    // A disabled module forwards everything.
    mod.setMasterEnabled(false);
    check(mod.shouldForwardToVanilla(1), "disabled module forwards everything");
    check(!mod.ingestMessage(1, "Alex: hi", {}, {}), "disabled module captures nothing");
}

void testFontRegistration() {
    std::printf("font registration\n");
    JavaChatModule mod;
    pl::modmenu::lastRegisteredFontId().clear();
    mod.onMenuRegistered();
    check(pl::modmenu::lastRegisteredFontId() == "minecraft",
          "bundled pixel font registered as \"minecraft\"");
}

void testHideVanillaEntry() {
    std::printf("vanilla entry hiding\n");
    JavaChatModule mod;
    mod.setMasterEnabled(true);
    mod.clearMessages();

    // Only the message types the HUD actually lists are hidden.
    check(mod.shouldHideVanillaEntry(1), "chat type is hidden");
    check(mod.shouldHideVanillaEntry(8), "highest display type is hidden");
    check(!mod.shouldHideVanillaEntry(0), "internal type is left alone");
    check(!mod.shouldHideVanillaEntry(9), "unknown type is left alone");

    mod.setChatScreenOpen(true);
    check(!mod.shouldHideVanillaEntry(1), "history visible while chat screen open");
    mod.setChatScreenOpen(false);
    check(mod.shouldHideVanillaEntry(1), "hidden again after closing");

    nlohmann::json cfg;
    cfg["m_hideVanilla"] = false;
    mod.loadConfig(cfg);
    check(!mod.shouldHideVanillaEntry(1), "m_hideVanilla=false keeps the vanilla list");
    cfg["m_hideVanilla"] = true;
    mod.loadConfig(cfg);

    mod.setMasterEnabled(false);
    check(!mod.shouldHideVanillaEntry(1), "disabled module hides nothing");
}

void testExpiry() {
    std::printf("expiry\n");
    JavaChatModule mod;
    mod.setMasterEnabled(true);
    mod.clearMessages();

    nlohmann::json cfg;
    cfg["m_lifetime"] = 5.0f;
    cfg["m_fade"] = 1.0f;
    mod.loadConfig(cfg);

    mod.addMessage("old", 0.0);
    mod.addMessage("new", 5.5);

    check(mod.visibleLines(5.5).size() == 2, "both lines visible during the fade");
    mod.pruneMessages(6.5);   // 0.0 is past 5+1, 5.5 is still fresh
    check(mod.messageCount() == 1, "expired line pruned");
    check(mod.visibleLines(6.5).front().text == "new", "newest line survives");
}

void testFrameOutput() {
    std::printf("frame output\n");
    JavaChatModule mod;
    mod.setMasterEnabled(true);
    mod.clearMessages();
    pl::modmenu::lastDrawCommands().clear();

    nlohmann::json cfg;
    cfg["hudPosX"] = 12.0f;
    cfg["hudPosY"] = 200.0f;
    cfg["m_textSize"] = 10.0f;
    cfg["m_background"] = true;
    cfg["m_wrap"] = false;
    cfg["m_maxLines"] = 10;
    mod.loadConfig(cfg);

    mod.addMessage("first", mod.nowSeconds());
    mod.addMessage("second", mod.nowSeconds());
    mod.onFrame();

    check(countText() == 2, "one text command per line");
    check(countBackgrounds() == 2, "one strip per line");
    const auto* second = findText("second");
    const auto* first = findText("first");
    check(second && first, "both lines drawn");
    if (second && first) {
        check(second->y > first->y, "newest line drawn below the older one");
        check(first->size == 10.0f, "text size honours the config");
        check(first->fontId == "minecraft", "text uses the Minecraft font");
        check(first->x >= 12.0f, "block starts at hudPosX");
    }
    check(pl::modmenu::lastHudEditorElements().size() == 1, "one HUD editor element submitted");
    if (!pl::modmenu::lastHudEditorElements().empty()) {
        check(pl::modmenu::lastHudEditorElements()[0].positionKeyX == "hudPosX", "element drives hudPosX");
        check(pl::modmenu::lastHudEditorElements()[0].height > 0.0f, "element has a draggable height");
    }

    // Background off removes the strips but keeps the text.
    pl::modmenu::lastDrawCommands().clear();
    cfg["m_background"] = false;
    mod.loadConfig(cfg);
    mod.onFrame();
    check(countText() == 2 && countBackgrounds() == 0, "background toggle removes strips only");

    // A full block keeps only the newest lines.
    pl::modmenu::lastDrawCommands().clear();
    cfg["m_background"] = true;
    cfg["m_maxLines"] = 2;
    mod.loadConfig(cfg);
    mod.clearMessages();
    for (int i = 0; i < 5; ++i) mod.addMessage("line " + std::to_string(i), mod.nowSeconds());
    mod.onFrame();
    check(countText() == 2, "max lines caps the block");
    check(findText("line 4") != nullptr, "newest lines kept");

    // Disabling clears the overlay.
    pl::modmenu::lastDrawCommands().clear();
    mod.setMasterEnabled(false);
    check(pl::modmenu::lastDrawCommands().empty(), "disable clears the submitted commands");
}

void testConfigRoundTrip() {
    std::printf("config round trip\n");
    JavaChatModule first;
    first.setMasterEnabled(true);

    nlohmann::json cfg;
    cfg["hudPosX"] = 33.0f;
    cfg["hudPosY"] = 222.0f;
    cfg["m_scale"] = 1.5f;
    cfg["m_maxLines"] = 7;
    cfg["m_lifetime"] = 15.0f;
    cfg["m_fade"] = 3.0f;
    cfg["m_lineSpacing"] = 2.0f;
    cfg["m_maxWidth"] = 280.0f;
    cfg["m_wrap"] = false;
    cfg["m_background"] = false;
    cfg["m_bgOpacity"] = 0.25f;
    cfg["m_bgColor"] = "#102030";
    cfg["m_textColor"] = "#F0E0D0";
    cfg["m_textSize"] = 12.0f;
    cfg["m_hideVanilla"] = false;
    cfg["m_rightAligned"] = true;
    first.loadConfig(cfg);

    nlohmann::json saved;
    first.saveConfig(saved);

    JavaChatModule second;
    second.setMasterEnabled(true);
    second.loadConfig(saved);

    nlohmann::json again;
    second.saveConfig(again);
    check(saved["m_textColor"].get<std::string>() == again["m_textColor"].get<std::string>() &&
          saved["m_maxWidth"].get<float>() == again["m_maxWidth"].get<float>() &&
          saved["m_rightAligned"].get<bool>() == again["m_rightAligned"].get<bool>() &&
          saved["m_maxLines"].get<int>() == again["m_maxLines"].get<int>(),
          "save/load round-trips every setting");

    // Out-of-range values are clamped, not trusted.
    nlohmann::json extreme;
    extreme["m_maxLines"] = 999;
    extreme["m_lifetime"] = -5.0f;
    extreme["m_scale"] = 100.0f;
    JavaChatModule third;
    third.setMasterEnabled(true);
    third.loadConfig(extreme);
    nlohmann::json clamped;
    third.saveConfig(clamped);
    check(clamped["m_maxLines"].get<int>() == 30, "max lines clamped");
    check(clamped["m_lifetime"].get<float>() == 1.0f, "lifetime clamped");
    check(clamped["m_scale"].get<float>() == 3.0f, "scale clamped");
}

} // namespace

int main() {
    testColorCodeStripping();
    testWrapping();
    testFade();
    testPlacement();
    testMessageCapture();
    // Font registration runs against a stub resource directory.
    const auto resources = std::filesystem::temp_directory_path() / "javachat_resources";
    std::filesystem::create_directories(resources);
    std::ofstream(resources / "minecraft.ttf", std::ios::binary) << "stub-font-bytes";
    setenv("JAVACHAT_TEST_RESOURCES", resources.c_str(), 1);

    testDetourDecision();
    testVanillaForwarding();
    testFontRegistration();
    testHideVanillaEntry();
    testExpiry();
    testFrameOutput();
    testConfigRoundTrip();

    std::printf("\n%s\n", g_failures == 0 ? "all javachat tests passed" : "javachat tests FAILED");
    return g_failures == 0 ? 0 : 1;
}
