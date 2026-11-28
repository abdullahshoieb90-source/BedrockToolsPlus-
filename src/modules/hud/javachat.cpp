#include "javachat.hpp"

#include "javachat_layout.hpp"
#include "core/memory/Hooks.hpp"
#include "core/Runtime.hpp"
#include "modules/ModuleRegistry.hpp"

#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <bedrocktools/sdk/offsets/UI.hpp>
#include <pl/ModMenu.hpp>

#include <algorithm>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace layout = bedrocktools::javachat;

constexpr const char* ChatElementId = "bedrocktools.javachat.block";
constexpr const char* FontId = "minecraft";

// GuiData::addMessage(GuiData&, GuiMessage&&, int) — the same entry point the
// upstream Chat Timestamps module hooks, verified against the target build.
using GuiDataAddMessageFn = void (*)(void*, void*, std::int32_t);

JavaChatModule* g_javaChat = nullptr;
GuiDataAddMessageFn g_addMessageOriginal = nullptr;
bedrocktools::hooks::State* g_addMessageHook = nullptr;

bool isDisplayMessageType(std::int32_t type) {
    // GuiMessage types 1..8 are the visible lines (chat, client, system,
    // whisper, announcement, text objects). 0 is the internal raw entry.
    return type >= 1 && type <= 8;
}

std::string readString(const std::uint8_t* base, std::size_t offset) {
    const auto* value = reinterpret_cast<const std::string*>(base + offset);
    return *value;
}

// "#RRGGBB" / "RRGGBB" / "#AARRGGBB" -> 0xAARRGGBB. Kept local so the module
// does not have to pull in the item-renderer plumbing of huditems.cpp.
std::uint32_t parseHexColor(const std::string& value, std::uint32_t fallback) {
    if (value.empty()) return fallback;
    const std::string hex = value.front() == '#' ? value.substr(1) : value;
    try {
        if (hex.size() == 6) return 0xFF000000u | static_cast<std::uint32_t>(std::stoul(hex, nullptr, 16));
        if (hex.size() == 8) return static_cast<std::uint32_t>(std::stoul(hex, nullptr, 16));
    } catch (...) {
    }
    return fallback;
}

std::uint32_t withAlpha(std::uint32_t color, float alpha) {
    const auto byte = static_cast<std::uint32_t>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);
    return (byte << 24) | (color & 0x00FFFFFFu);
}

} // namespace

JavaChatModule::JavaChatModule()
    : Module("Java Chat",
             "Draws chat in Java Edition style: bottom-anchored lines on black strips "
             "that fade out after a few seconds, while the vanilla Bedrock lines are hidden.") {
    g_javaChat = this;
}

JavaChatModule::~JavaChatModule() {
    if (g_javaChat == this) g_javaChat = nullptr;
    if (g_addMessageHook) bedrocktools::hooks::remove(g_addMessageHook);
    g_addMessageHook = nullptr;
    g_addMessageOriginal = nullptr;
}

float JavaChatModule::nowSeconds() const {
    using namespace std::chrono;
    static const steady_clock::time_point start = steady_clock::now();
    return duration<double>(steady_clock::now() - start).count();
}

void JavaChatModule::onInit() {
    installHooks();
    bedrocktools::events::bus().subscribe<bedrocktools::events::ScreenStateEvent>(
        [this](const bedrocktools::events::ScreenStateEvent& event) {
            if (event.screen != bedrocktools::events::ScreenKind::Chat) return;
            setChatScreenOpen(event.phase == bedrocktools::events::ScreenPhase::Opened);
        });
}

// Registers the bundled pixel font as "minecraft", the font id the draw
// commands below use, exactly like Effect Display does for its labels.
void JavaChatModule::registerResources() {
    if (m_fontRegistered) return;
    m_fontRegistered = true;

    const auto fontPath = bedrocktools::core::Runtime::get().resourceDirectory() / "minecraft.ttf";
    std::ifstream fontFile(fontPath, std::ios::binary);
    if (!fontFile) return;
    std::vector<unsigned char> font((std::istreambuf_iterator<char>(fontFile)),
                                    std::istreambuf_iterator<char>());
    if (!font.empty()) pl::modmenu::registerFont(FontId, font);
}

void JavaChatModule::installHooks() {
    if (m_hooked.load(std::memory_order_acquire)) return;
    const auto address = bedrocktools::memory::resolve(bedrocktools::memory::SignatureId::GuiDataAddMessage);
    if (!address) return;
    g_addMessageHook = bedrocktools::hooks::install(
        reinterpret_cast<void*>(address),
        reinterpret_cast<void*>(&JavaChatModule::onGuiMessage),
        reinterpret_cast<void**>(&g_addMessageOriginal));
    if (g_addMessageHook) m_hooked.store(true, std::memory_order_release);
}

void JavaChatModule::onDisable() {
    // Remove the overlay immediately: onFrame stops running while disabled.
    pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>{});
    pl::modmenu::submitHudEditorElements(moduleId, std::span<const pl::modmenu::HudEditorElement>{});
    clearMessages();
}

// ---------------------------------------------------------------------------
// Vanilla line hiding
// ---------------------------------------------------------------------------

void JavaChatModule::setChatScreenOpen(bool open) {
    m_chatScreenOpen.store(open, std::memory_order_release);
}

bool JavaChatModule::chatScreenOpen() const {
    return m_chatScreenOpen.load(std::memory_order_acquire);
}

// ---------------------------------------------------------------------------
// Message store
// ---------------------------------------------------------------------------

void JavaChatModule::addMessage(std::string text, double nowSecondsValue) {
    if (text.empty()) return;
    if (text.size() > MaxMessageLength) text.resize(MaxMessageLength);
    std::lock_guard lock(m_messagesMutex);
    m_messages.push_back(StoredMessage{std::move(text), nowSecondsValue});
    while (m_messages.size() > MaxStoredMessages) m_messages.pop_front();
}

void JavaChatModule::pruneMessages(double nowSecondsValue) {
    const double lifetime = std::max(static_cast<double>(m_lifetime), 0.0);
    const double fade = std::max(static_cast<double>(m_fade), 0.0);
    std::lock_guard lock(m_messagesMutex);
    while (!m_messages.empty() && nowSecondsValue - m_messages.front().addedAt > lifetime + fade) {
        m_messages.pop_front();
    }
}

void JavaChatModule::clearMessages() {
    std::lock_guard lock(m_messagesMutex);
    m_messages.clear();
}

std::size_t JavaChatModule::messageCount() const {
    std::lock_guard lock(m_messagesMutex);
    return m_messages.size();
}

std::vector<JavaChatModule::VisibleLine> JavaChatModule::visibleLines(double nowSecondsValue) const {
    std::vector<VisibleLine> result;
    const double lifetime = std::max(static_cast<double>(m_lifetime), 0.0);
    const double fade = std::max(static_cast<double>(m_fade), 0.0);
    std::lock_guard lock(m_messagesMutex);
    for (const auto& message : m_messages) {
        const float alpha = layout::fadeAlpha(nowSecondsValue - message.addedAt, lifetime, fade);
        if (alpha <= 0.0f) continue;
        result.push_back(VisibleLine{message.text, alpha});
    }
    return result;
}

// ---------------------------------------------------------------------------
// Game callbacks
// ---------------------------------------------------------------------------

void JavaChatModule::onGuiMessage(void* guiData, void* message, std::int32_t argumentType) {
    if (!g_javaChat) return;
    if (!guiData || !message) {
        if (g_addMessageOriginal) g_addMessageOriginal(guiData, message, argumentType);
        return;
    }

    // The offsets live in include/bedrocktools/sdk/offsets/UI.hpp and were
    // re-verified against the target build's GuiData::addMessage: type at 0x0,
    // Message at 0x8, FullString at 0x70 and FilteredFullString at 0x88 with
    // the presence flag at 0xA0 (0xD8-byte entries).
    const auto* base = static_cast<const std::uint8_t*>(message);
    const auto type = *reinterpret_cast<const std::int32_t*>(
        base + bedrocktools::sdk::offsets::GuiMessage::Type);
    const bool hasFiltered = *reinterpret_cast<const std::uint8_t*>(
        base + bedrocktools::sdk::offsets::GuiMessage::FilteredFullStringPresent) != 0;

    // The game's chat HUD draws from the store addMessage feeds, so not
    // forwarding the call is exactly what hides the vanilla line. Anything we
    // failed to capture is forwarded, so no message is lost between the two.
    const bool forward = g_javaChat->absorbMessage(
        type,
        readString(base, bedrocktools::sdk::offsets::GuiMessage::FullString),
        readString(base, bedrocktools::sdk::offsets::GuiMessage::Message),
        hasFiltered ? readString(base, bedrocktools::sdk::offsets::GuiMessage::FilteredFullString)
                    : std::string{});

    if (forward && g_addMessageOriginal) {
        g_addMessageOriginal(guiData, message, argumentType);
    }
}

bool JavaChatModule::absorbMessage(std::int32_t type,
                                   std::string_view fullString,
                                   std::string_view message,
                                   std::string_view filteredFullString) {
    // Capture first: the hide decision must not depend on whether the line was
    // already handed to the game, and an uncaptured line has to be forwarded or
    // it would be invisible in both chats.
    const bool stored = ingestMessage(type, fullString, message, filteredFullString);
    if (!stored) return true;
    return shouldForwardToVanilla(type);
}

bool JavaChatModule::shouldForwardToVanilla(std::int32_t type) const {
    return !shouldHideVanillaEntry(type);
}

bool JavaChatModule::shouldHideVanillaEntry(std::int32_t type) const {
    if (!m_hideVanilla) return false;
    if (m_chatScreenOpen.load(std::memory_order_acquire)) return false;
    if (!enabled || !masterEnabled) return false;
    return isDisplayMessageType(type);
}

// The part of the capture path that does not touch game memory, so the host
// tests can drive it without a real GuiMessage.
bool JavaChatModule::ingestMessage(std::int32_t type,
                                   std::string_view fullString,
                                   std::string_view message,
                                   std::string_view filteredFullString) {
    // Nothing is collected while the module is off, so the vanilla chat and
    // the overlay can never disagree about what is on screen.
    if (!enabled || !masterEnabled) return false;
    if (!isDisplayMessageType(type)) return false;

    // FullString carries the decorated line (with the author), Message the
    // bare body; the decorated form is what the vanilla HUD draws. A profanity
    // filtered variant wins when the game produced one.
    std::string_view text = fullString;
    if (!filteredFullString.empty()) text = filteredFullString;
    if (text.empty()) text = message;
    if (text.empty()) return false;

    std::string clean = layout::stripColorCodes(text);
    // Trim a trailing newline some servers append to the last line.
    while (!clean.empty() && (clean.back() == '\n' || clean.back() == '\r')) clean.pop_back();
    if (clean.empty()) return false;

    // A message can hold several lines; each line ages on its own, but they
    // arrive together, so they share one timestamp.
    const double now = nowSeconds();
    bool stored = false;
    for (auto& line : layout::splitLines(clean)) {
        while (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        addMessage(line, now);
        stored = true;
    }
    return stored;
}

// ---------------------------------------------------------------------------
// Frame
// ---------------------------------------------------------------------------

void JavaChatModule::onFrame() {
    if (!enabled) return;

    const double now = nowSeconds();
    pruneMessages(now);

    const std::vector<VisibleLine> visible = visibleLines(now);

    // Wrap every line to the configured width and flatten into one newest-last
    // list, keeping each line's fade together with it.
    const float textSize = std::clamp(m_textSize <= 0.0f ? 10.0f : m_textSize * std::max(m_scale, 0.25f), 4.0f, 64.0f);
    const float maxWidth = m_wrap ? std::max(m_maxWidth, 32.0f) : 0.0f;

    std::vector<std::string> lines;
    std::vector<float> alphas;
    for (const auto& entry : visible) {
        const auto wrapped = layout::wrapLine(entry.text, maxWidth, textSize);
        for (const auto& piece : wrapped) {
            lines.push_back(piece);
            alphas.push_back(entry.alpha);
        }
    }

    layout::LayoutOptions options;
    options.x = hudPosX;
    options.bottomY = hudPosY;
    options.textSize = textSize;
    options.lineSpacing = std::clamp(m_lineSpacing, 0.0f, 12.0f);
    options.maxWidth = maxWidth;
    options.rightAligned = m_rightAligned;
    options.maxLines = static_cast<std::size_t>(std::clamp(m_maxLines, 1, 30));

    const layout::Placement placement = layout::placeLines(lines, alphas, options);

    // HUD editor box covers the whole visible block, so it can be dragged even
    // while no message is on screen.
    {
        pl::modmenu::HudEditorElement element;
        element.elementId = ChatElementId;
        element.displayName = "Java Chat";
        element.positionKeyX = "hudPosX";
        element.positionKeyY = "hudPosY";
        element.x = std::max(placement.left, 0.0f);
        element.y = std::max(placement.top, 0.0f);
        element.width = std::max(placement.width + 8.0f, 60.0f);
        element.height = std::max(placement.height, textSize + 4.0f);
        element.gridSize = 8.0f;
        element.snapThreshold = 12.0f;
        element.gridGap = 4.0f;
        element.snapFlags = pl::modmenu::HudSnapGrid | pl::modmenu::HudSnapElements |
                            pl::modmenu::HudSnapScreenCenter;
        pl::modmenu::submitHudEditorElements(moduleId, std::span<const pl::modmenu::HudEditorElement>(&element, 1));
    }

    std::vector<pl::modmenu::DrawCommand> commands;
    const std::uint32_t textColor = parseHexColor(m_textColor, 0xFFFFFFFFu) & 0x00FFFFFFu;
    const std::uint32_t bgColor = parseHexColor(m_bgColor, 0xFF000000u) & 0x00FFFFFFu;

    for (const auto& line : placement.lines) {
        if (line.alpha <= 0.01f) continue;

        // Java Edition's chat strip is 100% black and sits exactly behind the
        // text, one pixel taller on each side.
        if (m_background) {
            pl::modmenu::DrawCommand background;
            background.type = pl::modmenu::DrawCommandType::RectFilled;
            background.x = line.x - 2.0f;
            background.y = line.y - 1.0f;
            background.w = std::max(line.width + 4.0f, 8.0f);
            background.h = line.height + 1.0f;
            background.color = withAlpha(bgColor, std::clamp(m_bgOpacity, 0.0f, 1.0f) * line.alpha);
            commands.push_back(std::move(background));
        }

        pl::modmenu::DrawCommand text;
        text.type = pl::modmenu::DrawCommandType::Text;
        text.x = line.x;
        text.y = line.y;
        text.w = std::max(line.width + 4.0f, 8.0f);
        text.h = line.height;
        text.size = line.textSize;
        text.color = withAlpha(textColor, line.alpha);
        // The bundled pixel font has no glyphs for Arabic, CJK and friends;
        // claim "" (launcher default) for those lines, which the launcher maps
        // to the system font that also shapes RTL correctly.
        text.fontId = layout::needsSystemFont(line.text) ? "" : FontId;
        text.text = line.text;
        commands.push_back(std::move(text));
    }

    submitDrawCommands(moduleId, commands);
}

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------

void JavaChatModule::loadConfig(const nlohmann::json& j) {
    Module::loadConfig(j);
    if (j.contains("hudPosX")) hudPosX = std::clamp(j["hudPosX"].get<float>(), 0.0f, 4000.0f);
    if (j.contains("hudPosY")) hudPosY = std::clamp(j["hudPosY"].get<float>(), 0.0f, 4000.0f);
    if (j.contains("m_scale")) m_scale = std::clamp(j["m_scale"].get<float>(), 0.25f, 3.0f);
    if (j.contains("m_maxLines")) m_maxLines = std::clamp(j["m_maxLines"].get<int>(), 1, 30);
    if (j.contains("m_lifetime")) m_lifetime = std::clamp(j["m_lifetime"].get<float>(), 1.0f, 120.0f);
    if (j.contains("m_fade")) m_fade = std::clamp(j["m_fade"].get<float>(), 0.0f, 20.0f);
    if (j.contains("m_lineSpacing")) m_lineSpacing = std::clamp(j["m_lineSpacing"].get<float>(), 0.0f, 12.0f);
    if (j.contains("m_maxWidth")) m_maxWidth = std::clamp(j["m_maxWidth"].get<float>(), 40.0f, 1200.0f);
    if (j.contains("m_wrap")) m_wrap = j["m_wrap"].get<bool>();
    if (j.contains("m_background")) m_background = j["m_background"].get<bool>();
    if (j.contains("m_bgOpacity")) m_bgOpacity = std::clamp(j["m_bgOpacity"].get<float>(), 0.0f, 1.0f);
    if (j.contains("m_bgColor")) m_bgColor = j["m_bgColor"].get<std::string>();
    if (j.contains("m_textColor")) m_textColor = j["m_textColor"].get<std::string>();
    if (j.contains("m_textSize")) m_textSize = std::clamp(j["m_textSize"].get<float>(), 4.0f, 64.0f);
    if (j.contains("m_hideVanilla")) m_hideVanilla = j["m_hideVanilla"].get<bool>();
    if (j.contains("m_rightAligned")) m_rightAligned = j["m_rightAligned"].get<bool>();
}

void JavaChatModule::saveConfig(nlohmann::json& j) {
    Module::saveConfig(j);
    j["hudPosX"] = hudPosX;
    j["hudPosY"] = hudPosY;
    j["m_scale"] = m_scale;
    j["m_maxLines"] = m_maxLines;
    j["m_lifetime"] = m_lifetime;
    j["m_fade"] = m_fade;
    j["m_lineSpacing"] = m_lineSpacing;
    j["m_maxWidth"] = m_maxWidth;
    j["m_wrap"] = m_wrap;
    j["m_background"] = m_background;
    j["m_bgOpacity"] = m_bgOpacity;
    j["m_bgColor"] = m_bgColor;
    j["m_textColor"] = m_textColor;
    j["m_textSize"] = m_textSize;
    j["m_hideVanilla"] = m_hideVanilla;
    j["m_rightAligned"] = m_rightAligned;
}

void JavaChatModule::onMenuRegistered() {
    registerResources();
}
