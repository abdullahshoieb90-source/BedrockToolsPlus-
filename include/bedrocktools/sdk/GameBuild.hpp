#pragma once

// Which Minecraft build is running, and whether the container/inventory
// offsets this SDK ships were derived from it.
//
// The offsets and vtable slots under <bedrocktools/sdk/offsets/...> were read
// out of one specific libminecraftpe.so. Mojang moves fields and inserts
// virtuals between builds, so on another build the same number points at
// something else. Reading through a wrong offset is survivable (see
// SafeMemory.hpp); calling through a wrong vtable slot is not.
//
// Everything that needs a verified layout therefore asks containerAbiTrusted()
// first and takes a reduced path when the answer is no, instead of guessing.
// Adding a build here is a claim that someone actually checked its layout -
// not that the mod happens to start on it.

#include <cstddef>
#include <string>
#include <string_view>

namespace bedrocktools::sdk {

// A parsed "major.minor.patch.revision" game version.
struct GameBuild {
    int major = 0;
    int minor = 0;
    int patch = 0;
    int revision = 0;
    // A version string was seen and understood. False means "not known yet",
    // which is treated exactly like an unverified build.
    bool known = false;

    bool operator==(const GameBuild& other) const = default;

    // Hotfix revisions (1.26.60.4 vs 1.26.60.5) do not move class layouts,
    // so a verified build covers its whole patch line.
    [[nodiscard]] bool samePatchLine(int otherMajor, int otherMinor, int otherPatch) const {
        return known && major == otherMajor && minor == otherMinor && patch == otherPatch;
    }
};

// The patch lines whose container/inventory offsets and vtable slots were
// derived from a disassembly of that build.
struct VerifiedBuild {
    int major;
    int minor;
    int patch;
};

inline constexpr VerifiedBuild kContainerAbiVerifiedBuilds[] = {
    {1, 26, 60},
};

// Parses the version the game reports. Accepts the shapes it is seen in:
// "1.26.60", "1.26.60.4", "v1.26.70.1", "1.26.70.1 (Android)" and a string
// the mod's own version detour has prefixed with formatting codes.
inline GameBuild parseGameBuild(std::string_view text) {
    GameBuild build;

    // Find the first digit run that is followed by '.' and another digit, so a
    // prefix such as "BedrockToolsPlus v1.5.10 - 1.26.70.1" cannot be mistaken
    // for the game version... the first such run wins, so callers must not
    // prepend their own version. The runtime passes the game's own string.
    std::size_t index = 0;
    while (index < text.size()) {
        if (text[index] < '0' || text[index] > '9') {
            ++index;
            continue;
        }
        std::size_t end = index;
        while (end < text.size() && text[end] >= '0' && text[end] <= '9') ++end;
        if (end + 1 < text.size() && text[end] == '.' && text[end + 1] >= '0' &&
            text[end + 1] <= '9') {
            break;
        }
        index = end + 1;
    }
    if (index >= text.size()) return build;

    int components[4] = {0, 0, 0, 0};
    int parsed = 0;
    while (parsed < 4 && index < text.size()) {
        if (text[index] < '0' || text[index] > '9') break;
        long long value = 0;
        while (index < text.size() && text[index] >= '0' && text[index] <= '9') {
            value = value * 10 + (text[index] - '0');
            if (value > 1000000) return GameBuild{}; // not a version number
            ++index;
        }
        components[parsed++] = static_cast<int>(value);
        if (index < text.size() && text[index] == '.') ++index;
        else break;
    }
    if (parsed < 2) return build;

    build.major = components[0];
    build.minor = components[1];
    build.patch = components[2];
    build.revision = components[3];
    build.known = true;
    return build;
}

// Were the container offsets/vtable slots in this SDK derived from `build`?
inline bool containerAbiTrustedFor(const GameBuild& build) {
    if (!build.known) return false;
    for (const VerifiedBuild& verified : kContainerAbiVerifiedBuilds) {
        if (build.samePatchLine(verified.major, verified.minor, verified.patch)) return true;
    }
    return false;
}

// The build the game reported, as far as it is known right now. Before the
// game has reported a version this is an unknown build, which callers must
// treat as unverified.
GameBuild currentGameBuild();

// Shorthand for containerAbiTrustedFor(currentGameBuild()).
bool containerAbiTrusted();

} // namespace bedrocktools::sdk
