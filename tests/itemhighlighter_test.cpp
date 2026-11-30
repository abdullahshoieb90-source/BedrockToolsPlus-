// Host end-to-end unit tests for ItemHighlighterModule (production itemhighlighter.cpp
// + itemhighlighter_logic.hpp).
// Build and run via ./scripts/run_tests.sh.

#include "modules/visual/itemhighlighter.cpp"

#include <bedrocktools/events/ContainerSlotSelectedEvent.hpp>
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/events/LocalPlayerTickEvent.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>

#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Host stubs for bedrocktools::hooks, bedrocktools::memory, and gamehooks
// ---------------------------------------------------------------------------
namespace {

void* g_fakeClientInstance = nullptr;
std::string g_nextRawNameId = "minecraft:diamond";
bool g_nextEnchanted = false;

std::string fakeGetRawNameId(void*) {
    return g_nextRawNameId;
}

void* fakeNbtTreeFind(void* treeRoot, const NbtTreeKey* key) {
    if (!g_nextEnchanted || !treeRoot || !key || !key->data) return nullptr;
    const std::string_view k(key->data, key->len);
    if (k == "ench") {
        // Return any non-end valid sentinel pointer.
        static std::uint64_t dummyNode = 0x12345678ULL;
        return &dummyNode;
    }
    return nullptr;
}

} // namespace

namespace bedrocktools::core::gamehooks {
void* clientInstance() { return g_fakeClientInstance; }
} // namespace bedrocktools::core::gamehooks

namespace bedrocktools::memory {
std::uintptr_t resolve(SignatureId id) {
    if (id == SignatureId::ItemStackBaseGetRawNameId) {
        return reinterpret_cast<std::uintptr_t>(&fakeGetRawNameId);
    }
    if (id == SignatureId::NbtTreeFind) {
        return reinterpret_cast<std::uintptr_t>(&fakeNbtTreeFind);
    }
    return 0;
}
} // namespace bedrocktools::memory

namespace {

bool near(float a, float b, float eps = 1e-3f) {
    return std::fabs(a - b) <= eps;
}

// ---------------------------------------------------------------------------
// Fake Minecraft memory structures matching verified 1.26.60.X offsets
// ---------------------------------------------------------------------------
struct FakeItem {
    int id = 0;
};

struct FakeSharedCounter {
    void* item = nullptr;
};

struct alignas(8) FakeItemStack {
    std::byte bytes[offsets::Inventory::ItemStackSize]{};

    void clear() {
        std::memset(bytes, 0, sizeof(bytes));
    }

    void set(FakeSharedCounter* counter, std::uint8_t count, void* userData = nullptr) {
        clear();
        std::memcpy(bytes + offsets::Inventory::ItemStackItemCounter, &counter, sizeof(counter));
        std::memcpy(bytes + offsets::ShulkerPreview::ItemStackBaseUserData, &userData, sizeof(userData));
        bytes[offsets::Inventory::ItemStackCount] = static_cast<std::byte>(count);
        bytes[offsets::Inventory::ItemStackValid] = std::byte{1};
    }
};
static_assert(sizeof(FakeItemStack) == offsets::Inventory::ItemStackSize);

struct FakeFillingContainer {
    std::byte pad[offsets::Inventory::FillingContainerItems]{};
    std::uintptr_t begin = 0;
    std::uintptr_t end = 0;
};
static_assert(offsetof(FakeFillingContainer, begin) == offsets::Inventory::FillingContainerItems);

struct FakePlayerInventory {
    std::byte pad0[offsets::Inventory::PlayerInventorySelectedSlot]{};
    int selectedSlot = 0;
    std::byte pad1[offsets::Inventory::PlayerInventoryContainer - offsets::Inventory::PlayerInventorySelectedSlot - sizeof(int)]{};
    void* container = nullptr;
};
static_assert(offsetof(FakePlayerInventory, selectedSlot) == offsets::Inventory::PlayerInventorySelectedSlot);
static_assert(offsetof(FakePlayerInventory, container) == offsets::Inventory::PlayerInventoryContainer);

struct FakeLocalPlayer {
    std::byte bytes[offsets::Inventory::PlayerInventory + sizeof(void*)]{};

    void setLevel(void* level) {
        std::memcpy(bytes + offsets::Actor::mLevel, &level, sizeof(level));
    }
    void setInventory(void* inv) {
        std::memcpy(bytes + offsets::Inventory::PlayerInventory, &inv, sizeof(inv));
    }
};

struct FakeShaderColor {
    float rgba[4]{0.25f, 0.5f, 0.75f, 0.9f};
    std::uint8_t dirty = 0;
};
static_assert(offsetof(FakeShaderColor, dirty) == offsets::ShaderColor::mDirty);

struct FakeScreenContext {
    std::byte pad[offsets::ScreenContext::mColorHolder]{};
    FakeShaderColor* colorHolder = nullptr;
};
static_assert(offsetof(FakeScreenContext, colorHolder) == offsets::ScreenContext::mColorHolder);

struct RecordedDraw {
    RectangleArea area{};
    UiColor color{};
    float alpha = 0.0f;
};

struct FakeUiRenderContext {
    void** vtable = nullptr;
    std::byte pad0[offsets::MinecraftUIRenderContext::mClient - sizeof(void*)]{};
    void* client = nullptr;
    std::byte pad1[offsets::ShulkerPreview::MinecraftUIRenderContextScreenContext -
                   offsets::MinecraftUIRenderContext::mClient - sizeof(void*)]{};
    void* screenContext = nullptr;

    // Test telemetry beyond native fields:
    RectangleArea clipRect{0.0f, 400.0f, 0.0f, 240.0f};
    std::vector<RecordedDraw> draws;
    int flushCount = 0;
};
static_assert(offsetof(FakeUiRenderContext, client) == offsets::MinecraftUIRenderContext::mClient);
static_assert(offsetof(FakeUiRenderContext, screenContext) == offsets::ShulkerPreview::MinecraftUIRenderContextScreenContext);

std::array<void*, 40> g_uiContextVtable{};

RectangleArea fakeGetFullClippingRectangle(void* ctx) {
    return static_cast<FakeUiRenderContext*>(ctx)->clipRect;
}

void fakeFillRectangle(void* ctx, const RectangleArea& area, const UiColor& color, float alpha) {
    auto* fake = static_cast<FakeUiRenderContext*>(ctx);
    // Verify ScopedShaderColor reset the holder to opaque white during drawing.
    auto* sc = static_cast<FakeScreenContext*>(fake->screenContext);
    assert(sc && sc->colorHolder);
    assert(near(sc->colorHolder->rgba[0], 1.0f));
    assert(near(sc->colorHolder->rgba[1], 1.0f));
    assert(near(sc->colorHolder->rgba[2], 1.0f));
    assert(near(sc->colorHolder->rgba[3], 1.0f));
    assert(sc->colorHolder->dirty == 1);
    fake->draws.push_back({area, color, alpha});
}

void fakeFlushImages(void* ctx, const UiColor&, float, const FlushHashedString&) {
    static_cast<FakeUiRenderContext*>(ctx)->flushCount++;
}

// Fake Json::Value / PropertyBag for testing Tier 1 PropertyBag binding!
struct FakeJsonValue {
    enum Kind { Null, Object, String, Int } kind = Null;
    std::string strVal;
    int intVal = 0;
    std::map<std::string, FakeJsonValue> members;
};

struct FakePropertyBag {
    std::uint64_t header = 0;
    FakeJsonValue root;
};

struct FakeUIControl {
    std::byte pad0[offsets::UIControl::mPosition]{};
    float pos[2]{0.0f, 0.0f};
    std::byte pad1[offsets::UIControl::mSize - offsets::UIControl::mPosition - sizeof(float) * 2]{};
    float size[2]{16.0f, 16.0f};
    std::byte pad2[offsets::UIControl::mPropertyBag - offsets::UIControl::mSize - sizeof(float) * 2]{};
    void* propertyBag = nullptr;
};
static_assert(offsetof(FakeUIControl, pos) == offsets::UIControl::mPosition);
static_assert(offsetof(FakeUIControl, size) == offsets::UIControl::mSize);
static_assert(offsetof(FakeUIControl, propertyBag) == offsets::UIControl::mPropertyBag);

struct FakeInventoryItemRenderer {
    std::byte bytes[offsets::InventoryItemRenderer::mItemStack + offsets::Inventory::ItemStackSize]{};

    void set(FakeSharedCounter* counter, std::uint8_t count, bool hidden = false) {
        std::memset(bytes, 0, sizeof(bytes));
        bytes[offsets::InventoryItemRenderer::mHidden] =
            static_cast<std::byte>(hidden ? 1 : 0);
        std::memcpy(bytes + offsets::InventoryItemRenderer::mItemCounter, &counter, sizeof(counter));
        bytes[offsets::InventoryItemRenderer::mItemStack + offsets::Inventory::ItemStackCount] =
            static_cast<std::byte>(count);
        bytes[offsets::InventoryItemRenderer::mItemStack + offsets::Inventory::ItemStackValid] = std::byte{1};
    }
};

struct FakeHoverRenderer {
    std::byte pad[offsets::ShulkerPreview::HoverRendererCursorX]{};
    float cursorX = 0.0f;
    float cursorY = 0.0f;
};
static_assert(offsetof(FakeHoverRenderer, cursorX) == offsets::ShulkerPreview::HoverRendererCursorX);
static_assert(offsetof(FakeHoverRenderer, cursorY) == offsets::ShulkerPreview::HoverRendererCursorY);

bool fakeJsonIsNull(const void* v) {
    return !v || static_cast<const FakeJsonValue*>(v)->kind == FakeJsonValue::Null;
}
bool fakeJsonIsObject(const void* v) {
    return v && static_cast<const FakeJsonValue*>(v)->kind == FakeJsonValue::Object;
}
const void* fakeJsonMember(const void* v, const char* key) {
    static FakeJsonValue kNull{FakeJsonValue::Null, {}, 0, {}};
    if (!v || !key) return &kNull;
    const auto* obj = static_cast<const FakeJsonValue*>(v);
    if (obj->kind != FakeJsonValue::Object) return &kNull;
    auto it = obj->members.find(key);
    return it != obj->members.end() ? &it->second : &kNull;
}
bool fakeJsonIsString(const void* v) {
    return v && static_cast<const FakeJsonValue*>(v)->kind == FakeJsonValue::String;
}
const char* fakeJsonAsCString(const void* v) {
    return v ? static_cast<const FakeJsonValue*>(v)->strVal.c_str() : "";
}
bool fakeJsonIsInt(const void* v) {
    return v && static_cast<const FakeJsonValue*>(v)->kind == FakeJsonValue::Int;
}
bool fakeJsonIsUInt(const void*) { return false; }
int fakeJsonAsInt(const void* v, int def) {
    if (!v) return def;
    const auto* val = static_cast<const FakeJsonValue*>(v);
    return val->kind == FakeJsonValue::Int ? val->intVal : def;
}

void installFakeJsonApi() {
    g_jsonApi.isNull = &fakeJsonIsNull;
    g_jsonApi.isObject = &fakeJsonIsObject;
    g_jsonApi.member = &fakeJsonMember;
    g_jsonApi.isString = &fakeJsonIsString;
    g_jsonApi.asCString = &fakeJsonAsCString;
    g_jsonApi.isInt = &fakeJsonIsInt;
    g_jsonApi.isUInt = &fakeJsonIsUInt;
    g_jsonApi.asInt = &fakeJsonAsInt;
    g_jsonApi.resolved = true;
}

// ---------------------------------------------------------------------------
// 1. Pure Logic Tests (itemhighlighter_logic.hpp)
// ---------------------------------------------------------------------------
void testCollectionMapping() {
    assert(ih::mapCollectionSlot("hotbar_items", 0) == 0);
    assert(ih::mapCollectionSlot("hotbar_items", 8) == 8);
    assert(ih::mapCollectionSlot("hotbar_items", 9) == -1);
    assert(ih::mapCollectionSlot("hotbar_items", -1) == -1);

    assert(ih::mapCollectionSlot("inventory_items", 0) == 9);
    assert(ih::mapCollectionSlot("inventory_items", 26) == 35);
    assert(ih::mapCollectionSlot("inventory_items", 27) == -1);

    assert(ih::mapCollectionSlot("combined_hotbar_and_inventory_items", 0) == 0);
    assert(ih::mapCollectionSlot("combined_hotbar_and_inventory_items", 35) == 35);
    assert(ih::mapCollectionSlot("combined_hotbar_and_inventory_items", 36) == -1);

    // Non-player collections must NEVER map to player slots!
    assert(ih::mapCollectionSlot("container_items", 0) == -1);
    assert(ih::mapCollectionSlot("chest_items", 0) == -1);
    assert(ih::mapCollectionSlot("armor_items", 0) == -1);
    assert(ih::mapCollectionSlot("offhand_items", 0) == -1);
    assert(ih::mapCollectionSlot("creative_items", 0) == -1);
    assert(ih::mapCollectionSlot("crafting_input_items", 0) == -1);
}

void testInventoryMarkTrackerLifecycle() {
    ih::InventoryMarkTracker tracker;
    ih::Config cfg{};

    std::array<ih::SlotSnapshot, ih::TotalInventorySlots> inv{};
    inv[0] = {0x1001, 1, true}; // existing sword in hotbar slot 0

    // Baseline tick creates zero marks.
    tracker.onTick(inv, 0, false, cfg);
    assert(tracker.initialized());
    assert(!tracker.anyMarked());

    // Pick up diamonds into hotbar slot 2 and emeralds into main slot 14.
    inv[2] = {0x2002, 3, true};
    inv[14] = {0x3003, 1, true};
    tracker.onTick(inv, 0, false, cfg);
    assert(tracker.isMarked(2));
    assert(tracker.isMarked(14));
    assert(!tracker.isMarked(0));
    assert(tracker.markedCount() == 2);

    // Stack growth on existing slot 0 while selected -> clearOnSelect keeps slot 0 unmarked.
    inv[0].count = 2;
    tracker.onTick(inv, 0, false, cfg);
    assert(!tracker.isMarked(0));

    // Selecting hotbar slot 2 clears its mark immediately when clearOnSelect is true.
    tracker.onTick(inv, 2, false, cfg);
    assert(!tracker.isMarked(2));
    assert(tracker.isMarked(14));

    // Picking up another diamond into slot 1 while clearOnSelect=false leaves selected slot marked.
    ih::Config noClearSelect = cfg;
    noClearSelect.clearOnSelect = false;
    inv[1] = {0x2002, 1, true};
    tracker.onTick(inv, 1, false, noClearSelect);
    assert(tracker.isMarked(1));

    // Open container: moving item into slot 20 must NOT mark slot 20.
    inv[20] = {0x4004, 16, true};
    tracker.onTick(inv, 1, true, cfg);
    assert(!tracker.isMarked(20));
    assert(tracker.isMarked(14));

    // Hovering slot 14 clears it when clearOnHover=true, leaves it when false.
    ih::Config noHover = cfg;
    noHover.clearOnHover = false;
    tracker.onSlotHovered("inventory_items", 5, noHover); // 9 + 5 = 14
    assert(tracker.isMarked(14));
    tracker.onSlotHovered("inventory_items", 5, cfg);
    assert(!tracker.isMarked(14));

    // Clicking a slot clears it unconditionally (including combined Pocket collection).
    tracker.onSlotClicked("combined_hotbar_and_inventory_items", 1);
    assert(!tracker.isMarked(1));

    // Add a new mark, test clearOnClose = false vs true.
    inv[10] = {0x5005, 4, true};
    tracker.onTick(inv, 0, false, cfg);
    assert(tracker.isMarked(10));

    ih::Config keepOnClose = cfg;
    keepOnClose.clearOnClose = false;
    tracker.onContainerClosed(keepOnClose);
    assert(tracker.isMarked(10));

    tracker.onContainerClosed(cfg);
    assert(!tracker.anyMarked());
}

void testStarSpriteAndBobAnimation() {
    // Bobbing animation stays strictly in [0, 1], hits 1.0 at t=0ms/2000ms and 0.0 at t=1000ms.
    assert(near(ih::bobOffsetNormalized(0), 1.0f));
    assert(near(ih::bobOffsetNormalized(500), 0.5f));
    assert(near(ih::bobOffsetNormalized(1000), 0.0f));
    assert(near(ih::bobOffsetNormalized(1500), 0.5f));
    assert(near(ih::bobOffsetNormalized(2000), 1.0f));

    // Gold mode vs item-name tint mode across all 4 corner positions.
    const auto ul = ih::buildStarRects(100.0f, 200.0f, 16.0f, 16.0f, ih::IconUpperLeft, 1000, false, 0xFFFFFFu);
    const auto ur = ih::buildStarRects(100.0f, 200.0f, 16.0f, 16.0f, ih::IconUpperRight, 1000, false, 0xFFFFFFu);
    const auto ll = ih::buildStarRects(100.0f, 200.0f, 16.0f, 16.0f, ih::IconLowerLeft, 1000, false, 0xFFFFFFu);
    const auto lr = ih::buildStarRects(100.0f, 200.0f, 16.0f, 16.0f, ih::IconLowerRight, 1000, false, 0xFFFFFFu);

    // Top-most pixel (3,2) in 8x8 tile at UpperLeft with bob=0 -> (103, 202)..(104, 203).
    assert(near(ul[0].x0, 103.0f) && near(ul[0].y0, 202.0f));
    assert(near(ul[0].x1, 104.0f) && near(ul[0].y1, 203.0f));
    assert(near(ur[0].x0, 111.0f) && near(ur[0].y0, 202.0f));
    assert(near(ll[0].x0, 103.0f) && near(ll[0].y0, 210.0f));
    assert(near(lr[0].x0, 111.0f) && near(lr[0].y0, 210.0f));

    // At t=0ms, bob = 1.0 UI pixel upward (-1.0).
    const auto ulPeak = ih::buildStarRects(100.0f, 200.0f, 16.0f, 16.0f, ih::IconUpperLeft, 0, false, 0xFFFFFFu);
    assert(near(ulPeak[0].y0, 201.0f));

    // Gold highlight color (#FFEE55) on pixel (3,2).
    assert(near(ul[0].r, 1.0f) && near(ul[0].g, 0xEE / 255.0f) && near(ul[0].b, 0x55 / 255.0f));

    // Tinted mode with pure cyan (#55FFFF) scales by grayscale shade (255 -> full, 168 -> shaded).
    const auto tinted = ih::buildStarRects(0.0f, 0.0f, 16.0f, 16.0f, ih::IconUpperLeft, 1000, true, 0x55FFFFu);
    assert(near(tinted[0].r, 0x55 / 255.0f) && near(tinted[0].g, 1.0f) && near(tinted[0].b, 1.0f));
    // Span index 7 is (4,4) with shade 168.
    assert(near(tinted[7].g, 168.0f / 255.0f));
}

void testItemNameColorAndRarity() {
    // Plain vanilla rarities
    assert(ih::itemNameColorRgb("minecraft:diamond", false) == 0xFFFFFFu);
    assert(ih::itemNameColorRgb("minecraft:experience_bottle", false) == 0xFFFF55u);
    assert(ih::itemNameColorRgb("minecraft:totem_of_undying", false) == 0x55FFFFu);
    assert(ih::itemNameColorRgb("minecraft:mace", false) == 0xFF55FFu);
    assert(ih::itemNameColorRgb("minecraft:coast_armor_trim_smithing_template", false) == 0xFFFF55u);
    assert(ih::itemNameColorRgb("minecraft:silence_armor_trim_smithing_template", false) == 0xFF55FFu);

    // Enchantment upgrades rarity tier
    assert(ih::itemNameColorRgb("minecraft:diamond_sword", true) == 0x55FFFFu); // Common -> Rare
    assert(ih::itemNameColorRgb("minecraft:goat_horn", true) == 0x55FFFFu);     // Uncommon -> Rare
    assert(ih::itemNameColorRgb("minecraft:trident", true) == 0xFF55FFu);       // Rare -> Epic
    assert(ih::itemNameColorRgb("minecraft:elytra", true) == 0xFF55FFu);        // Epic -> Epic

    // Custom § color codes take top priority (including after style codes like §l)
    assert(ih::itemNameColorRgb("minecraft:diamond_sword", true, "\xC2\xA7" "cRuby Blade") == 0xFF5555u);
    assert(ih::itemNameColorRgb("minecraft:stick", false, "\xC2\xA7" "l\xC2\xA7" "6Golden Stick") == 0xFFAA00u);
    assert(ih::itemNameColorRgb("minecraft:stick", false, "\xC2\xA7" "gMinecoin") == 0xDDD605u);
    // Plain custom name without § falls back to rarity
    assert(ih::itemNameColorRgb("minecraft:diamond_sword", true, "My Sword") == 0x55FFFFu);
}

void testGeometryAndFallbackSlotResolver() {
    const ih::UiRect hotbar{110.0f, 218.0f, 180.0f, 20.0f}; // 9 slots * 20px
    for (int s = 0; s < 9; ++s) {
        const ih::UiRect icon = ih::hotbarSlotIconRect(hotbar, s);
        assert(icon.valid());
        assert(ih::resolveHotbarSlotFromBounds(hotbar, icon) == s);
        assert(near(icon.w, 16.0f) && near(icon.h, 16.0f));
    }
    // Item way above the hotbar must NOT match.
    assert(ih::resolveHotbarSlotFromBounds(hotbar, {120.0f, 50.0f, 16.0f, 16.0f}) == -1);

    // Tier-3 container grid fallback (no #collection_index on child PropertyBag):
    std::array<ih::SlotSnapshot, ih::TotalInventorySlots> inv{};
    inv[9] = {0xAAAA, 1, true};   // row 0, col 0 (unique -> anchor!)
    inv[11] = {0xBBBB, 64, true}; // row 0, col 2 (duplicate cobble)
    inv[20] = {0xBBBB, 64, true}; // row 1, col 2 (duplicate cobble)

    std::vector<ih::UnresolvedSlotCandidate> candidates{
        {{100.0f, 100.0f, 16.0f, 16.0f}, ih::CollectionKind::Inventory, 0xAAAA, 1, -1},
        {{136.0f, 100.0f, 16.0f, 16.0f}, ih::CollectionKind::Inventory, 0xBBBB, 64, -1}, // +2 cols = +36px
        {{136.0f, 118.0f, 16.0f, 16.0f}, ih::CollectionKind::Inventory, 0xBBBB, 64, -1}, // +2 cols, +1 row
    };
    ih::resolveCollectionFallbackSlots(candidates, inv);
    assert(candidates[0].resolvedSlot == 9);
    assert(candidates[1].resolvedSlot == 11);
    assert(candidates[2].resolvedSlot == 20);
}

void testArm64BlDecoder() {
    // Assemble BL +0x100 (imm26 = +64 -> 0x94000040) and BL -0x20 (imm26 = -8 -> 0x97FFFFF8).
    alignas(4) std::uint32_t insns[3]{0x94000040u, 0x97FFFFF8u, 0xD503201Fu /* NOP */};
    const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(&insns[0]);
    assert(decodeArm64BlTarget(base) == base + 0x100u);
    assert(decodeArm64BlTarget(base + 4u) == (base + 4u) - 0x20u);
    assert(decodeArm64BlTarget(base + 8u) == 0);
}

// ---------------------------------------------------------------------------
// 2. End-to-End Production Module Tests (itemhighlighter.cpp)
// ---------------------------------------------------------------------------
void testEndToEndProductionRenderAndEvents() {
    g_uiContextVtable.fill(nullptr);
    g_uiContextVtable[offsets::VTable::MinecraftUIRenderContextFlushImages] =
        reinterpret_cast<void*>(&fakeFlushImages);
    g_uiContextVtable[offsets::VTable::MinecraftUIRenderContextFillRectangle] =
        reinterpret_cast<void*>(&fakeFillRectangle);
    g_uiContextVtable[offsets::VTable::MinecraftUIRenderContextGetFullClippingRectangle] =
        reinterpret_cast<void*>(&fakeGetFullClippingRectangle);

    installFakeJsonApi();
    int fakeClientToken = 1;
    g_fakeClientInstance = &fakeClientToken;

    FakeItem swordItem{1}, diamondItem{2}, tridentItem{3};
    FakeSharedCounter swordCounter{&swordItem}, diamondCounter{&diamondItem}, tridentCounter{&tridentItem};
    std::array<FakeItemStack, ih::TotalInventorySlots> stacks{};
    for (auto& s : stacks) s.clear();
    stacks[0].set(&swordCounter, 1);

    FakeFillingContainer container{};
    container.begin = reinterpret_cast<std::uintptr_t>(stacks.data());
    container.end = container.begin + stacks.size() * offsets::Inventory::ItemStackSize;

    FakePlayerInventory playerInv{};
    playerInv.selectedSlot = 0;
    playerInv.container = &container;

    int fakeLevelA = 10, fakeLevelB = 20;
    FakeLocalPlayer player{};
    player.setLevel(&fakeLevelA);
    player.setInventory(&playerInv);

    FakeShaderColor shaderColor{};
    FakeScreenContext screenContext{};
    screenContext.colorHolder = &shaderColor;

    FakeUiRenderContext uiCtx{};
    uiCtx.vtable = g_uiContextVtable.data();
    uiCtx.client = g_fakeClientInstance;
    uiCtx.screenContext = &screenContext;

    ItemHighlighterModule mod;
    mod.enabled = true;
    mod.onInit();

    // Tick 1: baseline snapshot -> zero marks.
    mod.onPlayerTick(&player);
    assert(!mod.hasMarkedSlots());

    // Tick 2: pick up diamond in hotbar slot 3 and enchanted trident in inventory slot 14 (index 5).
    int fakeUserData = 42;
    g_nextRawNameId = "minecraft:trident";
    g_nextEnchanted = true;
    stacks[3].set(&diamondCounter, 5);
    stacks[14].set(&tridentCounter, 1, &fakeUserData);
    mod.onPlayerTick(&player);
    assert(mod.hasMarkedSlots());

    // HUD hotbar pass via HotBarSlotsRenderer::render -> draws 10 spans for slot 3 + 1 flush!
    FakeUIControl hotbarCtrl{};
    hotbarCtrl.pos[0] = 110.0f;
    hotbarCtrl.pos[1] = 218.0f;
    hotbarCtrl.size[0] = 180.0f;
    hotbarCtrl.size[1] = 20.0f;

    hotBarSlotsRendererDetour(nullptr, &uiCtx, g_fakeClientInstance, &hotbarCtrl, 0);
    uiRenderContextFinishDetour(&uiCtx);
    assert(uiCtx.draws.size() == ih::kStarSpans.size());
    assert(uiCtx.flushCount == 1);
    // ScopedShaderColor must restore original shader color!
    assert(near(shaderColor.rgba[0], 0.25f) && near(shaderColor.rgba[1], 0.5f));

    // Turning showOnHotbar = false suppresses HUD hotbar stars.
    uiCtx.draws.clear();
    uiCtx.flushCount = 0;
    mod.showOnHotbar = false;
    hotBarSlotsRendererDetour(nullptr, &uiCtx, g_fakeClientInstance, &hotbarCtrl, 0);
    uiRenderContextFinishDetour(&uiCtx);
    assert(uiCtx.draws.empty());
    assert(uiCtx.flushCount == 0);

    // Open inventory screen -> InventoryItemRenderer renders slot 14 ("inventory_items", index 5)
    // WITH useItemNameColor = true -> must tint with Epic (#FF55FF) because enchanted trident!
    int fakeController = 99;
    mod.onContainerScreenState(true, &fakeController);
    mod.useItemNameColor = true;

    FakePropertyBag propBag{};
    propBag.root.kind = FakeJsonValue::Object;
    propBag.root.members["#collection_name"] = FakeJsonValue{FakeJsonValue::String, "inventory_items", 0, {}};
    propBag.root.members["#collection_index"] = FakeJsonValue{FakeJsonValue::Int, {}, 5, {}};

    FakeUIControl slotCtrl{};
    slotCtrl.pos[0] = 150.0f;
    slotCtrl.pos[1] = 120.0f;
    slotCtrl.size[0] = 16.0f;
    slotCtrl.size[1] = 16.0f;
    slotCtrl.propertyBag = &propBag;

    FakeInventoryItemRenderer itemRenderer{};
    itemRenderer.set(&tridentCounter, 1, false);

    inventoryItemRendererDetour(&itemRenderer, &uiCtx, g_fakeClientInstance, &slotCtrl, 0);
    uiRenderContextFinishDetour(&uiCtx);
    assert(uiCtx.draws.size() == ih::kStarSpans.size());
    assert(uiCtx.flushCount == 1);
    // Pixel 0 (shade 255) tinted by Epic #FF55FF -> r=1.0, g=0x55/255, b=1.0!
    assert(near(uiCtx.draws[0].color.r, 1.0f));
    assert(near(uiCtx.draws[0].color.g, 0x55 / 255.0f));
    assert(near(uiCtx.draws[0].color.b, 1.0f));

    // HoverTextRenderer cursor inside slot 14 clears slot 14 when clearOnHover=true!
    uiCtx.draws.clear();
    uiCtx.flushCount = 0;
    FakeHoverRenderer hoverRenderer{};
    hoverRenderer.cursorX = 158.0f;
    hoverRenderer.cursorY = 128.0f;
    inventoryItemRendererDetour(&itemRenderer, &uiCtx, g_fakeClientInstance, &slotCtrl, 0);
    renderHoverBoxDetour(&hoverRenderer, &uiCtx, g_fakeClientInstance, nullptr, 1.0f);
    uiRenderContextFinishDetour(&uiCtx);
    assert(uiCtx.draws.empty()); // cleared before drawing!
    assert(mod.hasMarkedSlots()); // slot 3 is still marked!

    // Clicking hotbar slot 3 via handleSelectSlot clears the last mark!
    handleSelectSlotDetour(&fakeController, "hotbar_items", 3);
    assert(!mod.hasMarkedSlots());

    // Pick up again after closing container:
    // - Within the 450ms post-close grace window, cursor-return items must NOT be marked.
    // - After the grace window expires, real pickups ARE marked.
    std::uint64_t virtualClock = 10000ULL;
    static std::uint64_t* s_clockPtr = nullptr;
    s_clockPtr = &virtualClock;
    g_clockOverrideMs = []() noexcept -> std::uint64_t { return *s_clockPtr; };

    mod.onContainerScreenState(false, &fakeController);
    virtualClock += 100ULL; // inside 450ms grace
    stacks[4].set(&diamondCounter, 1);
    mod.onPlayerTick(&player);
    assert(!mod.hasMarkedSlots());

    virtualClock += 500ULL; // past 450ms grace
    stacks[5].set(&diamondCounter, 2);
    mod.onPlayerTick(&player);
    assert(mod.hasMarkedSlots());

    player.setLevel(&fakeLevelB);
    mod.onPlayerTick(&player);
    assert(!mod.hasMarkedSlots());
    g_clockOverrideMs = nullptr;
}

void testContainerActivityStateMachine() {
    assert(!ih::isContainerOnlyCollection(""));
    assert(!ih::isContainerOnlyCollection("hotbar_items"));
    assert(!ih::isContainerOnlyCollection("offhand_items"));
    assert(ih::isContainerOnlyCollection("inventory_items"));
    assert(ih::isContainerOnlyCollection("combined_hotbar_and_inventory_items"));
    assert(ih::isContainerOnlyCollection("container_items"));
    assert(ih::isContainerOnlyCollection("creative_items"));

    ih::ContainerActivityState state;
    assert(!state.isOpen(1000));
    assert(!state.shouldSuppressNewMarks(1000));

    // Alternating HUD + Container UI frames stay open even across a 2-second lag spike.
    state.onContainerUiFrame(1000);
    assert(state.isOpen(1016));
    assert(!state.onHudOnlyFrame(3500)); // single HUD frame after lag spike -> count=1 (<6)
    state.onContainerUiFrame(3501);      // container frame resets HUD counter back to 0!
    assert(state.isOpen(3510));

    // Once container UI stops rendering, 6 consecutive HUD-only frames after >250ms close it.
    bool closed = false;
    for (int i = 0; i < ih::kHudOnlyFramesBeforeUiClose; ++i) {
        closed = state.onHudOnlyFrame(3800 + static_cast<std::uint64_t>(i) * 16ULL);
    }
    assert(closed);
    assert(!state.isOpen(3900));
    // Post-close grace window suppresses cursor-return mutations for 450ms.
    assert(state.shouldSuppressNewMarks(4100));
    assert(!state.shouldSuppressNewMarks(4400));

    // Controller-only open (no UI frames) stays open indefinitely until Dtor!
    state.onControllerObserved(5000);
    for (int i = 0; i < 20; ++i) {
        assert(!state.onHudOnlyFrame(8000 + static_cast<std::uint64_t>(i) * 16ULL));
    }
    assert(state.isOpen(9000));
    assert(state.shouldSuppressNewMarks(9000));
    assert(state.onControllerClosed(9100));
    assert(!state.isOpen(9100));
    assert(state.shouldSuppressNewMarks(9400));
    assert(!state.shouldSuppressNewMarks(9600));
}

void testMovingItemsInInventoryNeverCreatesStars() {
    g_uiContextVtable.fill(nullptr);
    g_uiContextVtable[offsets::VTable::MinecraftUIRenderContextFlushImages] =
        reinterpret_cast<void*>(&fakeFlushImages);
    g_uiContextVtable[offsets::VTable::MinecraftUIRenderContextFillRectangle] =
        reinterpret_cast<void*>(&fakeFillRectangle);
    g_uiContextVtable[offsets::VTable::MinecraftUIRenderContextGetFullClippingRectangle] =
        reinterpret_cast<void*>(&fakeGetFullClippingRectangle);

    installFakeJsonApi();
    int fakeClientToken = 7;
    g_fakeClientInstance = &fakeClientToken;

    std::uint64_t nowMs = 20000ULL;
    static std::uint64_t* s_moveClockPtr = nullptr;
    s_moveClockPtr = &nowMs;
    g_clockOverrideMs = []() noexcept -> std::uint64_t { return *s_moveClockPtr; };

    FakeItem swordItem{1}, cobbleItem{2};
    FakeSharedCounter swordCounter{&swordItem}, cobbleCounter{&cobbleItem};
    std::array<FakeItemStack, ih::TotalInventorySlots> stacks{};
    for (auto& s : stacks) s.clear();
    stacks[0].set(&swordCounter, 1);
    stacks[1].set(&cobbleCounter, 32);

    FakeFillingContainer container{};
    container.begin = reinterpret_cast<std::uintptr_t>(stacks.data());
    container.end = container.begin + stacks.size() * offsets::Inventory::ItemStackSize;

    FakePlayerInventory playerInv{};
    playerInv.selectedSlot = 0;
    playerInv.container = &container;

    int fakeLevel = 77;
    FakeLocalPlayer player{};
    player.setLevel(&fakeLevel);
    player.setInventory(&playerInv);

    FakeShaderColor shaderColor{};
    FakeScreenContext screenContext{};
    screenContext.colorHolder = &shaderColor;

    FakeUiRenderContext invCtx{};
    invCtx.vtable = g_uiContextVtable.data();
    invCtx.client = g_fakeClientInstance;
    invCtx.screenContext = &screenContext;

    FakeUiRenderContext hudCtx{};
    hudCtx.vtable = g_uiContextVtable.data();
    hudCtx.client = g_fakeClientInstance;
    hudCtx.screenContext = &screenContext;

    ItemHighlighterModule mod;
    mod.enabled = true;
    mod.onInit();

    // Tick 1: baseline snapshot.
    mod.onPlayerTick(&player);
    assert(!mod.hasMarkedSlots());

    // Simulate opening Survival Inventory where ContainerScreenControllerOpen
    // NEVER fires! Even on an EMPTY slot control in Pocket UI, InventoryItemRenderer
    // detects "#collection_name" = "combined_hotbar_and_inventory_items".
    FakePropertyBag pocketBag{};
    pocketBag.root.kind = FakeJsonValue::Object;
    pocketBag.root.members["#collection_name"] =
        FakeJsonValue{FakeJsonValue::String, "combined_hotbar_and_inventory_items", 0, {}};

    FakeUIControl emptyInvSlotCtrl{};
    emptyInvSlotCtrl.pos[0] = 100.0f;
    emptyInvSlotCtrl.pos[1] = 100.0f;
    emptyInvSlotCtrl.size[0] = 16.0f;
    emptyInvSlotCtrl.size[1] = 16.0f;
    emptyInvSlotCtrl.propertyBag = &pocketBag;

    FakeInventoryItemRenderer emptyItemRenderer{}; // mItemCounter == nullptr!
    inventoryItemRendererDetour(&emptyItemRenderer, &invCtx, g_fakeClientInstance, &emptyInvSlotCtrl, 0);
    uiRenderContextFinishDetour(&invCtx);
    assert(mod.isContainerOpen());

    // Move cobble from slot 1 -> slot 15 and split half into slot 16 while inventory is open.
    nowMs += 50ULL;
    stacks[1].clear();
    stacks[15].set(&cobbleCounter, 16);
    stacks[16].set(&cobbleCounter, 16);
    mod.onPlayerTick(&player);
    assert(!mod.hasMarkedSlots()); // ZERO stars on moved/split items!

    // Also test controller-driven shift-click (handleAutoPlace) and getSelectedSlotInfo
    // without ScreenStateEvent(Opened): moving sword from slot 0 -> slot 20 must NOT mark!
    int fakeInvController = 123;
    handleAutoPlaceDetour(&fakeInvController, 64, "hotbar_items", 0);
    nowMs += 50ULL;
    stacks[0].clear();
    stacks[20].set(&swordCounter, 1);
    mod.onPlayerTick(&player);
    assert(!mod.hasMarkedSlots());

    // Close inventory via HUD-only frames fallback (simulating Dtor never firing either!).
    FakeUIControl hotbarCtrl{};
    hotbarCtrl.pos[0] = 110.0f;
    hotbarCtrl.pos[1] = 218.0f;
    hotbarCtrl.size[0] = 180.0f;
    hotbarCtrl.size[1] = 20.0f;

    nowMs += 300ULL;
    for (int f = 0; f < ih::kHudOnlyFramesBeforeUiClose; ++f) {
        hotBarSlotsRendererDetour(nullptr, &hudCtx, g_fakeClientInstance, &hotbarCtrl, 0);
        uiRenderContextFinishDetour(&hudCtx);
        nowMs += 16ULL;
    }
    assert(!mod.isContainerOpen());

    // After grace window expires, a real ground pickup into slot 2 DOES get marked!
    nowMs += ih::kContainerEditGraceMs + 50ULL;
    stacks[2].set(&cobbleCounter, 4);
    mod.onPlayerTick(&player);
    assert(mod.hasMarkedSlots());

    g_clockOverrideMs = nullptr;
}

void testConfigRoundTrip() {
    ItemHighlighterModule mod;
    nlohmann::json defaults;
    mod.saveConfig(defaults);
    assert(defaults["clearOnClose"].get<bool>() == true);
    assert(defaults["clearOnHover"].get<bool>() == true);
    assert(defaults["clearOnSelect"].get<bool>() == true);
    assert(defaults["showOnHotbar"].get<bool>() == true);
    assert(defaults["useItemNameColor"].get<bool>() == false);
    assert(defaults["iconPosition"].get<std::string>() ==
           "0,Upper Left,Upper Right,Lower Left,Lower Right");

    // LeviLauncher Radio callback sends bare numeric index ("2").
    nlohmann::json fromMenu = defaults;
    fromMenu["clearOnClose"] = false;
    fromMenu["clearOnHover"] = false;
    fromMenu["clearOnSelect"] = false;
    fromMenu["showOnHotbar"] = false;
    fromMenu["useItemNameColor"] = true;
    fromMenu["iconPosition"] = std::string("2");
    mod.loadConfig(fromMenu);

    const auto cfg = mod.snapshotConfig();
    assert(cfg.clearOnClose == false);
    assert(cfg.clearOnHover == false);
    assert(cfg.clearOnSelect == false);
    assert(cfg.showOnHotbar == false);
    assert(cfg.useItemNameColor == true);
    assert(cfg.iconPosition == ih::IconLowerLeft);

    nlohmann::json resaved;
    mod.saveConfig(resaved);
    assert(resaved["iconPosition"].get<std::string>() ==
           "2,Upper Left,Upper Right,Lower Left,Lower Right");

    // Legacy string labels also parse cleanly.
    nlohmann::json legacy;
    legacy["iconPosition"] = std::string("Upper Right");
    mod.loadConfig(legacy);
    assert(mod.snapshotConfig().iconPosition == ih::IconUpperRight);
}

} // namespace

int main() {
    testCollectionMapping();
    testInventoryMarkTrackerLifecycle();
    testStarSpriteAndBobAnimation();
    testItemNameColorAndRarity();
    testGeometryAndFallbackSlotResolver();
    testArm64BlDecoder();
    testEndToEndProductionRenderAndEvents();
    testContainerActivityStateMachine();
    testMovingItemsInInventoryNeverCreatesStars();
    testConfigRoundTrip();
    std::cout << "itemhighlighter_test passed\n";
    return 0;
}
