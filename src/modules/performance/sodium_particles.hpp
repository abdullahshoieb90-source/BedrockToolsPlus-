#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// Particle thinning for the Sodium module (see tests/sodium_particles_test.cpp).
//
// The game draws particles from two engines, and each is handed a list of what
// to draw:
//
//   * the legacy engine (ParticleEngine::render) walks an array of 0x38-byte
//     entries whose first word is the particle pointer, and
//   * the particle system (its inner render pass) walks an array of 8-byte
//     pool indices reached through list+0x10 -> batch+0x00 -> begin/end at
//     batch+0x18/+0x20.
//
// Both passes only read that list - they copy what they need out of it and
// never write to it - so the module never touches game memory: it copies the
// entries it wants drawn into a buffer of its own and calls the original with
// a copy of the list header pointing at that buffer. A list that does not look
// exactly like the layout above is passed through untouched.
//
// Which particles are kept is decided from the particle pointer / pool index,
// not from the position in the list, so the same particles are drawn every
// frame and nothing flickers.

namespace sodium {

// --- Legacy engine ---------------------------------------------------------
// One entry of the particle list, and the part of the engine header the render
// pass reads (begin, end, and a pointer at +0x28).
inline constexpr std::size_t kLegacyEntrySize = 0x38;
inline constexpr std::size_t kLegacyHeaderSize = 0x40;
inline constexpr std::size_t kLegacyHeaderBegin = 0x00;
inline constexpr std::size_t kLegacyHeaderEnd = 0x08;

// --- Particle system -------------------------------------------------------
// list+0x10 is the batch; batch+0x00 is the owner of the index array; the
// array is [owner+0x18, owner+0x20).
inline constexpr std::size_t kSystemHeaderSize = 0x30;
inline constexpr std::size_t kSystemListBatch = 0x10;
inline constexpr std::size_t kSystemBatchOwner = 0x00;
inline constexpr std::size_t kSystemBatchBegin = 0x18;
inline constexpr std::size_t kSystemBatchEnd = 0x20;
inline constexpr std::size_t kSystemIndexSize = sizeof(std::uint64_t);

// More particles than either engine will hold in one frame. A longer list is
// passed through instead of being copied.
inline constexpr std::size_t kMaxParticles = 1u << 16;

// Whether the particle with this id is drawn at this density (percent).
inline bool keepParticle(std::uint64_t id, int densityPercent) {
    if (densityPercent >= 100) return true;
    if (densityPercent <= 0) return false;
    std::uint64_t hash = id * 0x9E3779B97F4A7C15ull;
    hash ^= hash >> 32;
    return (hash % 100u) < static_cast<std::uint64_t>(densityPercent);
}

struct Selection {
    bool usable = false;  // false: the list does not look right, draw all of it
    std::size_t kept = 0; // entries copied to the output
};

// Copies the legacy entries whose particle is kept into out, which must have
// room for as many entries as [begin, end) holds.
inline Selection selectLegacyParticles(const void* begin, const void* end, int densityPercent, void* out) {
    Selection selection;
    const auto first = reinterpret_cast<std::uintptr_t>(begin);
    const auto last = reinterpret_cast<std::uintptr_t>(end);
    if (first < 0x1000 || first % alignof(std::uint64_t) != 0 || last < first ||
        (last - first) % kLegacyEntrySize != 0) {
        return selection;
    }
    const std::size_t count = (last - first) / kLegacyEntrySize;
    if (count == 0 || count > kMaxParticles) return selection;

    const auto* source = static_cast<const std::uint8_t*>(begin);
    auto* target = static_cast<std::uint8_t*>(out);
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint8_t* entry = source + i * kLegacyEntrySize;
        std::uint64_t particle = 0;
        std::memcpy(&particle, entry, sizeof(particle));
        if (!keepParticle(particle, densityPercent)) continue;
        std::memcpy(target + selection.kept * kLegacyEntrySize, entry, kLegacyEntrySize);
        ++selection.kept;
    }
    selection.usable = true;
    return selection;
}

// Copies the pool indices that are kept into out, which must have room for as
// many indices as [begin, end) holds. The first index is always kept: the
// render pass reads it before it starts looping.
inline Selection selectSystemParticles(const std::uint64_t* begin, const std::uint64_t* end, int densityPercent,
                                       std::uint64_t* out) {
    Selection selection;
    const auto first = reinterpret_cast<std::uintptr_t>(begin);
    const auto last = reinterpret_cast<std::uintptr_t>(end);
    if (first < 0x1000 || first % alignof(std::uint64_t) != 0 || last < first ||
        (last - first) % kSystemIndexSize != 0) {
        return selection;
    }
    const std::size_t count = (last - first) / kSystemIndexSize;
    if (count == 0 || count > kMaxParticles) return selection;

    for (std::size_t i = 0; i < count; ++i) {
        if (i != 0 && !keepParticle(begin[i], densityPercent)) continue;
        out[selection.kept++] = begin[i];
    }
    selection.usable = true;
    return selection;
}

} // namespace sodium
