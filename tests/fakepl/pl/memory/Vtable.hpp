#pragma once

#include <cstddef>
#include <cstdint>

namespace pl::memory {

// Host tests may set this to emulate a resolved base vtable entry. The default
// keeps every existing fixture's previous "symbol unavailable" behavior.
inline std::uintptr_t g_fakeVtableFunction = 0;

inline std::uintptr_t resolveVtableFunction(const char*, std::size_t, const char*) {
    return g_fakeVtableFunction;
}

}
