#pragma once

#include "../Module.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

// Java Chat
//
// Rebuilds the chat the way Java Edition draws it:
//
//  * Every incoming chat / client / system line is collected from
//    `GuiData::addMessage` (the same verified path the upstream Chat Timestamps
//    module uses) into a small ring buffer.
//  * The HUD overlay then draws those lines bottom-up, newest last, each one on
//    its own 100% black strip with a tiny gap, using the Minecraft font. A line
//    stays at full opacity for `m_lifetime` seconds and then fades out over
//    `m_fade` seconds, exactly like vanilla Java chat.
//  * The detour replaces `GuiData::addMessage`, the one place every visible
//    chat / client / system line enters the game's message store, which is what
//    the HUD draws from. While the module is enabled it captures the line and
//    deliberately does not forward it, so Bedrock's own chat never shows. It
//    forwards whenever capture failed, "Hide Vanilla" is off, the module is
//    disabled, or the chat screen is open - so a line can never vanish from
//    both chats and the chat screen's history and typing keep working.
//
// Everything that decides what a line looks like is pure C++ in
// javachat_layout.hpp so it can be unit-tested on the host.
class JavaChatModule final : public Module {
public:
    JavaChatModule();
    ~JavaChatModule() override;

    void onInit() override;
    void onDisable() override;
    void onFrame() override;
    void onMenuRegistered() override;
    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

    // ---- Message store (thread-safe) ---------------------------------------
    // Adds one already-clean line; `nowSeconds` is the steady-clock timestamp
    // used for ageing (tests pass it explicitly).
    void addMessage(std::string text, double nowSeconds);
    // Drops lines that are past lifetime + fade.
    void pruneMessages(double nowSeconds);
    void clearMessages();
    std::size_t messageCount() const;
    // Snapshot of the newest `maxLines` lines (oldest first) with their alpha
    // for the given time.
    struct VisibleLine {
        std::string text;
        float alpha = 1.0f;
    };
    std::vector<VisibleLine> visibleLines(double nowSeconds) const;

    // True when the entry about to be appended to the vanilla chat list should
    // be hidden because this module draws the same line itself.
    bool shouldHideVanillaEntry(std::int32_t type) const;
    // Inverse of the above: whether the detour forwards the line to the game's
    // own message store. Decided before capture, since forwarding a line we
    // already stored is what would draw it twice.
    bool shouldForwardToVanilla(std::int32_t type) const;

    // The GuiData::addMessage detour. `guiData` and `message` are the game's
    // own pointers, forwarded unchanged to the original when the line is not
    // being hidden; `type` is addMessage's message-type argument.
    static void onGuiMessage(void* guiData, void* message, std::int32_t type);
    // The game-memory-free half of the detour: filters the message type,
    // strips colour codes and stores one entry per line.
    // Returns true when at least one line was stored.
    bool ingestMessage(std::int32_t type,
                       std::string_view fullString,
                       std::string_view message,
                       std::string_view filteredFullString);
    // The whole decision the detour makes, without touching game memory:
    // captures the line and answers whether it should still be forwarded to
    // the game's own message store. True means "call the original".
    bool absorbMessage(std::int32_t type,
                       std::string_view fullString,
                       std::string_view message,
                       std::string_view filteredFullString);
    // Chat screen open/close, so hiding never touches the chat screen.
    void setChatScreenOpen(bool open);
    bool chatScreenOpen() const;

    float nowSeconds() const;

    static constexpr std::size_t MaxStoredMessages = 128;
    static constexpr std::size_t MaxMessageLength = 512;

private:
    struct StoredMessage {
        std::string text;
        double addedAt = 0.0;
    };

    void installHooks();
    void registerResources();

    mutable std::mutex m_messagesMutex;
    std::deque<StoredMessage> m_messages;

    std::atomic_bool m_chatScreenOpen{false};
    std::atomic_bool m_hooked{false};
    bool m_fontRegistered = false;

    // ---- Config ------------------------------------------------------------
    float hudPosX = 6.0f;
    float hudPosY = 210.0f;
    float m_scale = 1.0f;
    int m_maxLines = 10;
    float m_lifetime = 10.0f;
    float m_fade = 2.0f;
    float m_lineSpacing = 1.0f;
    float m_maxWidth = 320.0f;
    bool m_wrap = true;
    bool m_background = true;
    float m_bgOpacity = 0.5f;
    std::string m_bgColor = "#000000";
    std::string m_textColor = "#FFFFFF";
    float m_textSize = 10.0f;
    bool m_hideVanilla = true;
    bool m_rightAligned = false;
};
