#pragma once

#include "../Module.hpp"
#include "itemhighlighter_logic.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string_view>

// Port of Grend's Item Highlighter mod (https://modrinth.com/mod/item-highlighter)
// for Minecraft Bedrock 1.26.60.X.
//
// Marks newly acquired items across all 36 player inventory slots (hotbar 0..8
// and main inventory 9..35) with an animated star icon rendered natively in UI
// space via MinecraftUIRenderContext, with options for hotbar visibility,
// corner placement, item-name rarity tinting, and clear-on-hover/select/close.
class ItemHighlighterModule final : public Module {
public:
    bool clearOnClose = true;
    bool clearOnHover = true;
    bool clearOnSelect = true;
    bool showOnHotbar = true;
    bool useItemNameColor = false;
    int iconPosition = bedrocktools::itemhighlighter::IconUpperLeft;

    ItemHighlighterModule();
    ~ItemHighlighterModule() override;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;

    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

    bedrocktools::itemhighlighter::Config snapshotConfig() const;
    bool hasMarkedSlots() const noexcept;
    void setHasMarked(bool value) noexcept;
    bool isContainerOpen() const noexcept;

    // Direct entry points invoked by event hooks and host unit tests.
    void onPlayerTick(void* localPlayer);
    void onContainerScreenState(bool opened, void* controller);
    void onSlotSelected(std::string_view collectionName, int index, void* controller = nullptr);
    void observeContainerController(void* controller);
    void clearRuntimeState();

private:
    mutable std::mutex m_configMutex;
    std::atomic_bool m_hasMarked{false};
    std::atomic_bool m_containerOpen{false};
    bool m_initialized = false;
};
