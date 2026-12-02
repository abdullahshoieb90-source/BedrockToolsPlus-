#include "modules/misc/chest_diagnostics.cpp"
#include <bedrocktools/events/EventBus.hpp>
#include <cassert>
#include <iostream>
#include <string>

using namespace bedrocktools::events;

static std::string overlay() {
    std::string result;
    for (const auto& c : pl::modmenu::g_fakeSubmittedCommands) result += c.text + "\n";
    return result;
}

int main() {
    bus().clear();
    {
        ChestDiagnosticsModule mod;
        mod.onInit(); mod.onInit(); // no duplicate subscribers
        ScreenStateEvent opened{ScreenKind::Container, ScreenPhase::Opened, nullptr};
        bus().publish(opened); // disabled, no collection
        mod.setMasterEnabled(true);
        bus().publish(opened);
        ScreenStateEvent chat{ScreenKind::Chat, ScreenPhase::Opened, nullptr};
        bus().publish(chat);
        std::string privateName = "sensitive_collection_name";
        ContainerSlotSelectedEvent selected{nullptr, privateName, 123};
        bus().publish(selected);
        selected.afterSelection = true;
        bus().publish(selected); // after event is not a second selection
        ScreenStateEvent closed{ScreenKind::Container, ScreenPhase::Closed, nullptr};
        bus().publish(closed);
        mod.onFrame();
        auto text = overlay();
        assert(text.find("O=1 C=1 S=1") != std::string::npos);
        assert(text.find("Events: OSC") != std::string::npos);
        assert(text.find("No server confirmation") != std::string::npos);
        assert(text.find(privateName) == std::string::npos);
        assert(text.find("123") == std::string::npos);
        for (int i = 0; i < 40; ++i) bus().publish(opened);
        mod.onFrame(); text = overlay();
        assert(text.find("O=41 C=1 S=1") != std::string::npos);
        assert(text.find("...") != std::string::npos);
        mod.setMasterEnabled(false);
        assert(pl::modmenu::g_fakeSubmittedCommands.empty());
        bus().publish(opened);
        mod.setMasterEnabled(true); // reset when explicitly restarted
        mod.onFrame();
        assert(overlay().find("O=0 C=0 S=0") != std::string::npos);
    }
    // Previously registered callbacks have expired weak references.
    ScreenStateEvent opened{ScreenKind::Container, ScreenPhase::Opened, nullptr};
    bus().publish(opened);
    bus().clear();
    std::cout << "Chest diagnostics UI-event tests passed\n";
}
