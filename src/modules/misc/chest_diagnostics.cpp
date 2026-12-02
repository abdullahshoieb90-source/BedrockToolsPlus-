#include "chest_diagnostics.hpp"
#include <bedrocktools/events/ContainerSlotSelectedEvent.hpp>
#include <bedrocktools/events/ScreenStateEvent.hpp>
#include <pl/ModMenu.hpp>
#include <limits>
#include <span>
#include <string>
#include <vector>

using namespace bedrocktools::events;

void ChestDiagnosticsModule::State::append(char event) noexcept {
    auto increment = [](std::uint32_t& count) {
        if (count != std::numeric_limits<std::uint32_t>::max()) ++count;
    };
    if (event == 'O') increment(opens);
    else if (event == 'C') increment(closes);
    else if (event == 'S') increment(selections);
    if (length < sizeof(events) - 1) {
        events[length++] = event;
        events[length] = '\0';
    } else {
        overflow = true;
    }
}

ChestDiagnosticsModule::ChestDiagnosticsModule()
    : Module("Chest Diagnostics", "Read-only UI events; does not move items or read server responses."),
      mState(std::make_shared<State>()) {}

ChestDiagnosticsModule::~ChestDiagnosticsModule() {
    // Callbacks hold weak references only. Do not touch the process-static
    // event bus during shutdown: its destruction order may precede the module.
    onDisable();
}

void ChestDiagnosticsModule::onInit() {
    if (mInitialized) return;
    mInitialized = true;
    const std::weak_ptr<State> weak = mState;
    bus().subscribe<ScreenStateEvent>([weak](ScreenStateEvent& e) {
        if (e.screen != ScreenKind::Container) return;
        if (auto s = weak.lock()) {
            std::lock_guard lock(s->mutex);
            if (!s->active) return;
            if (e.phase == ScreenPhase::Opened) s->append('O');
            else if (e.phase == ScreenPhase::Closed) s->append('C');
        }
    });
    bus().subscribe<ContainerSlotSelectedEvent>([weak](ContainerSlotSelectedEvent& e) {
        // The event is published before and after selection. Count only before;
        // it may be cancelled and is NOT proof that an item was moved.
        if (e.afterSelection) return;
        if (auto s = weak.lock()) {
            std::lock_guard lock(s->mutex);
            if (s->active) s->append('S');
        }
    });
}

void ChestDiagnosticsModule::onEnable() {
    std::lock_guard lock(mState->mutex);
    mState->active = true;
    mState->opens = mState->closes = mState->selections = 0;
    mState->events[0] = '\0';
    mState->length = 0;
    mState->overflow = false;
}

void ChestDiagnosticsModule::onDisable() {
    {
        std::lock_guard lock(mState->mutex);
        mState->active = false;
    }
    pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>{});
}

void ChestDiagnosticsModule::onFrame() {
    std::uint32_t opens, closes, selections;
    std::string sequence;
    bool overflow;
    {
        std::lock_guard lock(mState->mutex);
        if (!mState->active) return;
        opens = mState->opens; closes = mState->closes; selections = mState->selections;
        sequence.assign(mState->events, mState->length);
        overflow = mState->overflow;
    }
    std::vector<pl::modmenu::DrawCommand> commands;
    auto text = [&](float y, std::string line) {
        pl::modmenu::DrawCommand cmd{};
        cmd.type = pl::modmenu::DrawCommandType::Text;
        cmd.x = 12.0f; cmd.y = y; cmd.size = 18.0f; cmd.color = 0xffffffff;
        cmd.text = std::move(line);
        commands.push_back(std::move(cmd));
    };
    text(20.0f, "Chest diagnostics: UI events only");
    text(42.0f, "O=" + std::to_string(opens) + " C=" + std::to_string(closes) +
                " S=" + std::to_string(selections));
    text(64.0f, "Events: " + (sequence.empty() ? std::string("-") : sequence) + (overflow ? "..." : ""));
    text(86.0f, "No server confirmation; no auto transfer");
    pl::modmenu::submitDrawCommands(moduleId, std::span<const pl::modmenu::DrawCommand>(commands));
}
