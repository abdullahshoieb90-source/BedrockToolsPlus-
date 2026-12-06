#pragma once

// Reads and code-pointer checks that survive a game build whose layout differs
// from the one an offset was derived from.
//
// Every offset in <bedrocktools/sdk/offsets/...> belongs to one Minecraft
// build. On a different build the same offset still points *somewhere*, and
// the two failure modes are not equally bad:
//
//   * reading through a wrong offset gives a wrong value, or faults;
//   * CALLING through a wrong vtable slot jumps into whatever happens to sit
//     there, which is how a container screen takes the whole game down.
//
// `safeRead` turns the first case into a false return instead of a SIGSEGV
// (process_vm_readv validates the address in the kernel rather than faulting
// the caller). `isGameCode` refuses the second case for any address that is
// not inside an executable mapping of the game library. Neither makes a wrong
// offset correct - they only keep a wrong offset from crashing the process.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#if defined(__linux__) || defined(__ANDROID__)
#include <cstdio>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>
#endif

namespace bedrocktools::sdk::safemem {

// ARM64 top-byte-ignore / MTE tag bits are not part of the address.
inline constexpr std::uintptr_t kAddressTagMask = 0x00FFFFFFFFFFFFFFULL;
inline constexpr const char* kGameLibrary = "libminecraftpe.so";

inline std::uintptr_t untag(const void* pointer) noexcept {
    return reinterpret_cast<std::uintptr_t>(pointer) & kAddressTagMask;
}

inline bool plausibleAddress(const void* pointer, std::size_t alignment = 1) noexcept {
    const std::uintptr_t address = untag(pointer);
    return address >= 0x10000ULL && alignment != 0 && (address % alignment) == 0;
}

// Copies `size` bytes out of this process without faulting on a bad source.
inline bool readBytes(const void* source, void* destination, std::size_t size) noexcept {
    if (size == 0) return true;
    if (!plausibleAddress(source) || !destination) return false;
#if defined(__linux__) || defined(__ANDROID__)
    iovec local{destination, size};
    iovec remote{const_cast<void*>(source), size};
    const long result = ::syscall(__NR_process_vm_readv, ::getpid(), &local, 1, &remote, 1, 0L);
    return result == static_cast<long>(size);
#else
    std::memcpy(destination, source, size);
    return true;
#endif
}

// Copies into this process without faulting the caller on a bad destination.
// Visual-only modules use this for short render-scoped changes: a wrong
// version-specific offset fails the write instead of crashing the game.
inline bool writeBytes(void* destination, const void* source, std::size_t size) noexcept {
    if (size == 0) return true;
    if (!plausibleAddress(destination) || !source) return false;
#if defined(__linux__) || defined(__ANDROID__)
    iovec local{const_cast<void*>(source), size};
    iovec remote{destination, size};
    const long result = ::syscall(__NR_process_vm_writev, ::getpid(), &local, 1, &remote, 1, 0L);
    return result == static_cast<long>(size);
#else
    std::memcpy(destination, source, size);
    return true;
#endif
}

template <class T>
bool read(const void* base, std::size_t offset, T& out) noexcept {
    if (!plausibleAddress(base, alignof(T))) return false;
    const auto* address = reinterpret_cast<const std::byte*>(base) + offset;
#if defined(__linux__) || defined(__ANDROID__)
    return readBytes(address, &out, sizeof(T));
#else
    if (!plausibleAddress(address, alignof(T))) return false;
    std::memcpy(&out, address, sizeof(T));
    return true;
#endif
}

template <class T>
bool write(void* base, std::size_t offset, const T& value) noexcept {
    if (!plausibleAddress(base, alignof(T))) return false;
    auto* address = reinterpret_cast<std::byte*>(base) + offset;
#if defined(__linux__) || defined(__ANDROID__)
    return writeBytes(address, &value, sizeof(T));
#else
    if (!plausibleAddress(address, alignof(T))) return false;
    std::memcpy(address, &value, sizeof(T));
    return true;
#endif
}

// --- Executable mappings ----------------------------------------------------

struct CodeRange {
    std::uintptr_t begin = 0;
    std::uintptr_t end = 0;
    bool game = false; // belongs to the Minecraft library
};

inline constexpr std::size_t kMaxCodeRanges = 256;

struct CodeMap {
    CodeRange ranges[kMaxCodeRanges]{};
    std::size_t count = 0;
    bool hasGameLibrary = false;
    bool loaded = false;
};

// Reads the executable mappings of this process. Exposed for tests; callers
// use isGameCode().
inline void loadCodeMap(CodeMap& map, const char* mapsPath = "/proc/self/maps",
                        const char* libraryName = kGameLibrary) {
    map.count = 0;
    map.hasGameLibrary = false;
    map.loaded = true;
#if defined(__linux__) || defined(__ANDROID__)
    std::FILE* maps = std::fopen(mapsPath, "re");
    if (!maps) return;
    char line[512];
    while (std::fgets(line, sizeof(line), maps)) {
        unsigned long long begin = 0;
        unsigned long long end = 0;
        char permissions[8]{};
        int pathOffset = 0;
        if (std::sscanf(line, "%llx-%llx %7s %*s %*s %*s %n", &begin, &end, permissions,
                        &pathOffset) < 3) {
            continue;
        }
        if (std::strchr(permissions, 'x') == nullptr) continue;
        if (map.count >= kMaxCodeRanges) break;

        const char* path = (pathOffset > 0 && pathOffset < static_cast<int>(sizeof(line)))
                               ? line + pathOffset
                               : "";
        const bool game = libraryName != nullptr && *libraryName != '\0' &&
                          std::strstr(path, libraryName) != nullptr;
        map.ranges[map.count++] =
            CodeRange{static_cast<std::uintptr_t>(begin), static_cast<std::uintptr_t>(end), game};
        map.hasGameLibrary = map.hasGameLibrary || game;
    }
    std::fclose(maps);
#else
    (void)mapsPath;
    (void)libraryName;
#endif
}

inline bool codeMapContains(const CodeMap& map, const void* address) noexcept {
    const std::uintptr_t value = untag(address);
    if (value == 0) return false;
    for (std::size_t index = 0; index < map.count; ++index) {
        const CodeRange& range = map.ranges[index];
        if (value < range.begin || value >= range.end) continue;
        // Inside the game library the check is strict: an executable page of
        // some other library is not a Minecraft vtable entry. When the game
        // library is not mapped at all (host tests, standalone tools) any
        // executable mapping of this process is accepted.
        return range.game || !map.hasGameLibrary;
    }
    return false;
}

namespace detail {
inline CodeMap& codeMap() {
    static CodeMap map;
    return map;
}
} // namespace detail

// Is `address` an executable address of the game? A deduced code pointer is
// only ever called after this returned true.
inline bool isGameCode(const void* address) noexcept {
    if (!plausibleAddress(address)) return false;
    CodeMap& map = detail::codeMap();
    if (!map.loaded) loadCodeMap(map);
    if (codeMapContains(map, address)) return true;
    // Libraries can be mapped after the first lookup; refresh once and retry.
    loadCodeMap(map);
    return codeMapContains(map, address);
}

// Drops the cached mappings (used by tests and after a library is unloaded).
inline void forgetCodeMap() noexcept { detail::codeMap() = CodeMap{}; }

// --- Strings ---------------------------------------------------------------

inline constexpr std::size_t kMaxSafeStringLength = 128;

// Decodes a libc++ std::string (24 bytes, SSO flag in the first byte) owned by
// the game, without allocating in the game or trusting its length blindly.
// Only printable ASCII is accepted, which is what every identifier this SDK
// compares consists of.
inline bool readStdString(const void* address, std::string& out,
                          std::size_t maxLength = kMaxSafeStringLength) {
    out.clear();
    if (maxLength == 0 || maxLength > kMaxSafeStringLength) maxLength = kMaxSafeStringLength;

    std::uint8_t raw[24]{};
    if (!readBytes(address, raw, sizeof(raw))) return false;

    char buffer[kMaxSafeStringLength]{};
    const char* data = nullptr;
    std::size_t length = 0;
    if ((raw[0] & 1u) == 0u) {
        length = static_cast<std::size_t>(raw[0] >> 1);
        if (length > 22 || length > maxLength) return false;
        data = reinterpret_cast<const char*>(raw + 1);
    } else {
        std::uint64_t longLength = 0;
        std::uint64_t pointer = 0;
        std::memcpy(&longLength, raw + 8, sizeof(longLength));
        std::memcpy(&pointer, raw + 16, sizeof(pointer));
        if (longLength == 0 || longLength > maxLength) return false;
        if (!readBytes(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(pointer)), buffer,
                       static_cast<std::size_t>(longLength))) {
            return false;
        }
        length = static_cast<std::size_t>(longLength);
        data = buffer;
    }

    for (std::size_t index = 0; index < length; ++index) {
        const auto character = static_cast<unsigned char>(data[index]);
        if (character < 0x20u || character >= 0x7Fu) return false;
    }
    out.assign(data, length);
    return true;
}

} // namespace bedrocktools::sdk::safemem
