// A stand-in for ContainerManagerController, built for AArch64 so the
// verification script can be tested without a 342 MB game library.
//
// The point is the layout, not the behaviour: 29 virtual members in the order
// the LeviLamina header declares them, a doubly-decorated vtable (_ZTV +
// typeinfo) like the one the game ships, and a handleDrop that really does read
// its third argument by reference -- the tag word at +4 included, because that
// is the evidence scripts/verify_handle_drop.py looks for.
//
// Build (any toolchain that targets AArch64 works):
//   clang++ --target=aarch64-linux-gnu -shared -fPIC -O2 -o fake.so fake.cpp
//   zig c++ -target aarch64-linux-gnu -shared -fPIC -O2 -o fake.so fake.cpp

#include <cstdint>

struct SlotData {
    std::uint32_t collection;  // stand-in for the game's collection name + index
    std::int32_t index;
};

// The game's ItemTransferAmount: two 4-byte words and a bool, 12 bytes, with
// the tag at offset 4. It also declares a destructor and a copy constructor,
// exactly as LeviLamina's header does, because that is what makes the type
// non-trivial for the purpose of calls -- and therefore passed by invisible
// reference rather than in registers. Leaving those out would make the fixture
// describe a different ABI than the game's.
struct ItemTransferAmount {
    std::int32_t value = 0;
    std::int32_t tag = 0;
    std::uint8_t hasLimit = 0;

    ItemTransferAmount();
    ItemTransferAmount(ItemTransferAmount const&);
    ~ItemTransferAmount();
};

ItemTransferAmount::ItemTransferAmount() = default;
ItemTransferAmount::ItemTransferAmount(ItemTransferAmount const&) = default;
ItemTransferAmount::~ItemTransferAmount() = default;

extern "C" std::uint8_t g_sink;  // keeps the reads from being optimised away

class ContainerManagerController {
public:
    virtual ~ContainerManagerController();
    virtual void postInit();
    virtual void registerContainerCallbacks();
    virtual void setPreviewItemName();
    virtual void setItemName();
    virtual const char* getPreviewItemName();
    virtual const char* getItemName();
    virtual void updatePreviewItem();
    virtual const void* getTakeableItemStackBase(const SlotData& src) const;
    virtual bool handleTakeAmount(const SlotData&, int amount, const SlotData&);
    virtual bool handleTakeAll(const SlotData&, const SlotData&);
    virtual bool handlePlaceAll(const SlotData&, const SlotData&);
    virtual bool handleTakeHalf(const SlotData&, const SlotData&);
    virtual bool handlePlaceOne(const SlotData&, const SlotData&);
    virtual bool handlePlaceAmount(const SlotData&, int, const SlotData&);
    virtual bool handleAutoPlace(const SlotData&);
    virtual bool handleAutoPlaceStack(const SlotData&);
    virtual bool handleSplitSingle(const SlotData&);
    virtual bool handleSplitMultiple(const SlotData&);
    virtual bool handleSplitMultiple(const SlotData&, int);
    virtual bool handleCoalesce(const SlotData&);
    virtual bool handleSwap(const SlotData&, const SlotData&);
    // By value, as LeviLamina's generated header declares it:
    //   handleDrop(SlotData const& srcSlot, ItemTransferAmount const transferAmount)
    virtual bool handleDrop(const SlotData& src, ItemTransferAmount amount);
    virtual bool handleDestroy(const SlotData&, ItemTransferAmount);
    virtual bool handleDestroy(const SlotData&);
    virtual bool handleConsume(const SlotData&, ItemTransferAmount);
    virtual bool handleAddToStack(const SlotData&);
    virtual void closeContainers();
};

ContainerManagerController::~ContainerManagerController() = default;
void ContainerManagerController::postInit() {}
void ContainerManagerController::registerContainerCallbacks() {}
void ContainerManagerController::setPreviewItemName() {}
void ContainerManagerController::setItemName() {}
const char* ContainerManagerController::getPreviewItemName() { return nullptr; }
const char* ContainerManagerController::getItemName() { return nullptr; }
void ContainerManagerController::updatePreviewItem() {}
const void* ContainerManagerController::getTakeableItemStackBase(const SlotData&) const { return nullptr; }

bool ContainerManagerController::handleTakeAmount(const SlotData&, int, const SlotData&) { return true; }
bool ContainerManagerController::handleTakeAll(const SlotData&, const SlotData&) { return true; }
// A sibling that mints a 12-byte ItemTransferAmount on its frame and hands the
// address to a helper -- the pattern the real library's siblings show. This is
// what the layout scanner in the verification script is looking for, so the
// fixture has to actually produce it or the scanner is never exercised.
__attribute__((noinline))
static bool consume_box(ItemTransferAmount const* amount) {
    return amount->tag == 0 && amount->value > 0 && amount->hasLimit == 0;
}

bool ContainerManagerController::handlePlaceAll(const SlotData&, const SlotData& src) {
    ItemTransferAmount amount;
    amount.value = src.index;
    amount.tag = 0;
    amount.hasLimit = 0;
    return consume_box(&amount);
}
bool ContainerManagerController::handleTakeHalf(const SlotData&, const SlotData&) { return true; }
bool ContainerManagerController::handlePlaceOne(const SlotData&, const SlotData&) { return true; }
bool ContainerManagerController::handlePlaceAmount(const SlotData&, int, const SlotData&) { return true; }
bool ContainerManagerController::handleAutoPlace(const SlotData&) { return true; }
bool ContainerManagerController::handleAutoPlaceStack(const SlotData&) { return true; }
bool ContainerManagerController::handleSplitSingle(const SlotData&) { return true; }
bool ContainerManagerController::handleSplitMultiple(const SlotData&) { return true; }
bool ContainerManagerController::handleSplitMultiple(const SlotData&, int) { return true; }
bool ContainerManagerController::handleCoalesce(const SlotData&) { return true; }
bool ContainerManagerController::handleSwap(const SlotData&, const SlotData&) { return true; }

// The function under test: reads the request amount and, crucially, the tag.
bool ContainerManagerController::handleDrop(const SlotData& src, ItemTransferAmount amount) {
    g_sink = static_cast<std::uint8_t>(amount.tag == 0 ? 1 : 0);
    return src.index >= 0 && amount.value > 0;
}

bool ContainerManagerController::handleDestroy(const SlotData&, ItemTransferAmount) { return true; }
bool ContainerManagerController::handleDestroy(const SlotData&) { return true; }
bool ContainerManagerController::handleConsume(const SlotData&, ItemTransferAmount amount) {
    g_sink = static_cast<std::uint8_t>(amount.tag);
    return true;
}
bool ContainerManagerController::handleAddToStack(const SlotData&) { return true; }
void ContainerManagerController::closeContainers() {}

std::uint8_t g_sink = 0;
