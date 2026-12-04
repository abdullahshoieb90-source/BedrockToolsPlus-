#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace pl::memory {

// Host stand-in for the preloader's RTTI-based vtable lookup.
//
// Tests register the implementation a class's own vtable carries for a slot;
// anything not registered resolves to g_fakeVtableFunction (0 by default,
// which is how the real lookup reports "symbol unavailable").
inline std::uintptr_t g_fakeVtableFunction = 0;

inline std::vector<std::pair<std::string, std::uintptr_t>>& fakeVtableEntries() {
    static std::vector<std::pair<std::string, std::uintptr_t>> entries;
    return entries;
}

inline std::string fakeVtableKey(const char* mangledClassName, std::size_t slot) {
    return std::string(mangledClassName ? mangledClassName : "") + "#" + std::to_string(slot);
}

inline void setFakeVtableFunction(const char* mangledClassName, std::size_t slot,
                                  std::uintptr_t address) {
    const std::string key = fakeVtableKey(mangledClassName, slot);
    for (auto& entry : fakeVtableEntries()) {
        if (entry.first == key) {
            entry.second = address;
            return;
        }
    }
    fakeVtableEntries().emplace_back(key, address);
}

inline void clearFakeVtableFunctions() {
    fakeVtableEntries().clear();
    g_fakeVtableFunction = 0;
}

inline std::uintptr_t resolveVtableFunction(const char* mangledClassName, std::size_t slot,
                                            const char*) {
    const std::string key = fakeVtableKey(mangledClassName, slot);
    for (const auto& entry : fakeVtableEntries()) {
        if (entry.first == key) return entry.second;
    }
    return g_fakeVtableFunction;
}

} // namespace pl::memory
