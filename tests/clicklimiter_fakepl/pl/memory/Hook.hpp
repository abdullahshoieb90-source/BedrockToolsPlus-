#pragma once
// Host-side fake of the preloader hook API for clicklimiter_test.
//
// Same contract as tests/fakepl/pl/memory/Hook.hpp - report success and hand
// back a null trampoline, because the "target" addresses a test passes are
// made-up constants - but it also counts installs per target address. That is
// what lets the test assert the guard in
// ClickLimiterModule::installHoldBreakHooks(): SurvivalMode may inherit
// GameMode's destroy repeat instead of overriding it, in which case both
// SignatureIds resolve to ONE address, and hooking that address twice would
// chain two detours over the same instructions.
#include <cstdint>
#include <map>

namespace clicklimiterhook {

inline std::map<void*, int>& installs() {
    static std::map<void*, int> counts;
    return counts;
}

inline void reset() { installs().clear(); }

} // namespace clicklimiterhook

namespace pl::memory {

inline int hook(void* target, void* detour, void** original) {
    if (original) *original = nullptr;
    (void)detour;
    ++clicklimiterhook::installs()[target];
    return 0;
}

inline int unhook(void* target, void* detour) {
    (void)target;
    (void)detour;
    return 0;
}

} // namespace pl::memory
