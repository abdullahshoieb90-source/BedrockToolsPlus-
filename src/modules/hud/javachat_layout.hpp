#pragma once

// Pure text/layout helpers for the Java Chat module.
//
// Everything here is plain C++ with no game, preloader or JSON dependency, so
// the behaviour that decides what a chat line looks like (color-code
// stripping, wrapping, width estimation, fade and stacking) can be unit-tested
// on the host in tests/javachat_layout_test.cpp.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bedrocktools::javachat {

// Java Edition's default font is 9 px tall and its glyphs are drawn on a 6 px
// grid. A Bedrock overlay draw takes the font height in its `size` field, so
// widths below are in that same 9 px em and scale linearly with `textSize`.
inline constexpr float FontEmHeight = 9.0f;

// Bedrock writes the section sign as the two UTF-8 bytes "\xC2\xA7" but some
// server payloads carry a raw 0xA7 byte, so both forms are handled.
inline bool isColorCodeAt(std::string_view text, std::size_t index, std::size_t& length) {
    if (index >= text.size()) return false;
    const auto first = static_cast<unsigned char>(text[index]);
    if (first == 0xA7) {
        // Raw section sign: 0xA7 followed by the formatting character.
        if (index + 1 < text.size()) {
            length = 2;
            return true;
        }
        length = 1;
        return true;
    }
    if (first == 0xC2 && index + 2 < text.size() &&
        static_cast<unsigned char>(text[index + 1]) == 0xA7) {
        length = 3;
        return true;
    }
    return false;
}

// Removes every § colour / formatting code. Java chat is rendered in a single
// colour here (the overlay font does not understand § codes), so this is also
// what the width estimate and the vanilla-draw suppression match against.
inline std::string stripColorCodes(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (std::size_t index = 0; index < text.size();) {
        std::size_t length = 0;
        if (isColorCodeAt(text, index, length)) {
            index += length;
            continue;
        }
        result.push_back(text[index]);
        ++index;
    }
    return result;
}

// Splits on the newlines a server can put inside a single chat message.
inline std::vector<std::string> splitLines(std::string_view text) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t newline = text.find('\n', start);
        const std::size_t end = newline == std::string_view::npos ? text.size() : newline;
        lines.emplace_back(text.substr(start, end - start));
        if (newline == std::string_view::npos) break;
        start = newline + 1;
        if (start == text.size()) {
            lines.emplace_back();
            break;
        }
    }
    return lines;
}

// Approximate advance width of one glyph, in font pixels at 1x (9 px em).
// The values mirror the vanilla font so the per-line background box hugs the
// text closely enough to read as Java Edition's chat.
inline float glyphWidth(char value) {
    const auto c = static_cast<unsigned char>(value);
    if (c == ' ') return 4.0f;
    switch (c) {
        case '!': case ',': case '.': case ':': case ';': case '\'':
        case 'i': case '|':
            return 2.0f;
        case '(': case ')': case '*': case '<': case '>': case '[': case ']':
        case 'I': case '`': case '{': case '}':
            return 4.0f;
        case 'f': case 'k': case '"':
            return 5.0f;
        case 't':
            return 4.0f;
        case '@':
            return 7.0f;
        case '~':
            return 7.0f;
        case 'l':
            return 3.0f;
        default:
            break;
    }
    if (c < 0x20) return 0.0f;
    // Everything else, including multi-byte UTF-8 continuation bytes, is
    // counted as a full-width glyph. Continuation bytes are skipped by the
    // caller so a two-byte character is not counted twice.
    if (c >= 0x80 && (c & 0xC0) == 0x80) return 0.0f;
    return 6.0f;
}

// The bundled pixel font only covers Latin, Latin-1/Extended, Greek, Cyrillic
// and a handful of symbol blocks. Anything outside them (Arabic, Hebrew, CJK,
// emoji) has no glyph and must be drawn with the launcher's default font
// instead, which also shapes RTL text correctly.
inline bool hasPixelGlyph(std::uint32_t code) {
    if (code < 0x80) return true;                       // ASCII
    if (code >= 0xA0 && code <= 0x2AF) return true;     // Latin-1 + Extended A/B
    if (code >= 0x370 && code <= 0x3FF) return true;    // Greek
    if (code >= 0x400 && code <= 0x52F) return true;    // Cyrillic
    if (code >= 0x2000 && code <= 0x27BF) return true;  // punctuation / symbols
    if (code >= 0x2E80 && code <= 0x2FFF) return false; // radicals, kana...
    if (code >= 0x25A0 && code <= 0x25FF) return true;  // geometric shapes
    return false;
}

// True when `text` contains at least one character the bundled pixel font
// cannot draw, so the whole line should use the system font.
inline bool needsSystemFont(std::string_view text) {
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        std::uint32_t code = lead;
        std::size_t length = 1;
        if ((lead & 0xE0) == 0xC0) {
            code = lead & 0x1Fu;
            length = 2;
        } else if ((lead & 0xF0) == 0xE0) {
            code = lead & 0x0Fu;
            length = 3;
        } else if ((lead & 0xF8) == 0xF0) {
            code = lead & 0x07u;
            length = 4;
        }
        if (i + length > text.size()) return true;   // truncated sequence
        for (std::size_t k = 1; k < length; ++k) {
            code = (code << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3Fu);
        }
        i += length;

        // A raw 0xA7 byte is a § code, already stripped from stored lines.
        if (code == 0xA7) continue;
        if (!hasPixelGlyph(code)) return true;
    }
    return false;
}

// Estimated pixel width of `text` when drawn at `textSize`.
inline float textWidth(std::string_view text, float textSize) {
    const float scale = std::max(textSize, 0.0f) / FontEmHeight;
    float width = 0.0f;
    for (std::size_t index = 0; index < text.size(); ++index) {
        const auto c = static_cast<unsigned char>(text[index]);
        // Treat a UTF-8 lead byte as one glyph and its continuation bytes as
        // free, so CJK/Arabic runs measure one glyph per character.
        if (c >= 0xC0) {
            width += 6.0f;
            while (index + 1 < text.size() &&
                   (static_cast<unsigned char>(text[index + 1]) & 0xC0) == 0x80) {
                ++index;
            }
            continue;
        }
        width += glyphWidth(text[index]);
    }
    return width * scale;
}

// Greedy word wrap. A single word longer than `maxWidth` is broken at the
// character level instead of overflowing, which is what the vanilla chat does
// for unbroken URLs.
inline std::vector<std::string> wrapLine(std::string_view line, float maxWidth, float textSize) {
    std::vector<std::string> result;
    if (line.empty()) {
        result.emplace_back();
        return result;
    }
    if (maxWidth <= 0.0f) {
        result.emplace_back(line);
        return result;
    }

    std::string current;
    std::size_t index = 0;
    while (index < line.size()) {
        // Take the next word together with the run of spaces before it.
        std::size_t wordEnd = index;
        while (wordEnd < line.size() && line[wordEnd] == ' ') ++wordEnd;
        while (wordEnd < line.size() && line[wordEnd] != ' ') ++wordEnd;
        const std::string_view chunk = line.substr(index, wordEnd - index);
        index = wordEnd;

        if (!current.empty() && textWidth(current + std::string(chunk), textSize) > maxWidth) {
            // Trim the trailing space that would otherwise sit at the line end.
            while (!current.empty() && current.back() == ' ') current.pop_back();
            result.push_back(current);
            current.assign(chunk);
        } else {
            current.append(chunk);
        }

        // Break an over-long single word.
        while (textWidth(current, textSize) > maxWidth && current.size() > 1) {
            std::size_t take = current.size();
            while (take > 1 && textWidth(std::string_view(current).substr(0, take), textSize) > maxWidth) {
                --take;
            }
            std::string head = current.substr(0, take);
            while (!head.empty() && head.back() == ' ') head.pop_back();
            result.push_back(head);
            current.erase(0, take);
        }
    }
    if (!current.empty()) result.push_back(current);
    if (result.empty()) result.emplace_back();
    return result;
}

// Java Edition keeps a chat line on screen for 200 ticks (10 s) and then
// fades it out over 40 ticks (2 s).
inline constexpr double DefaultLifetimeSeconds = 10.0;
inline constexpr double DefaultFadeSeconds = 2.0;

// 1.0 while the line is young, easing to 0.0 once it is older than
// lifetime + fade.
inline float fadeAlpha(double ageSeconds, double lifetimeSeconds, double fadeSeconds) {
    if (!std::isfinite(ageSeconds) || ageSeconds < 0.0) return 1.0f;
    const double lifetime = std::max(lifetimeSeconds, 0.0);
    const double fade = std::max(fadeSeconds, 0.0);
    if (ageSeconds <= lifetime) return 1.0f;
    if (fade <= 0.0) return 0.0f;
    const double progress = (ageSeconds - lifetime) / fade;
    if (progress >= 1.0) return 0.0f;
    return static_cast<float>(1.0 - progress);
}

struct LayoutOptions {
    float x = 6.0f;              // left edge of the block, HUD units
    float bottomY = 0.0f;        // bottom edge of the newest line
    float textSize = 10.0f;      // font height in HUD units
    float lineSpacing = 1.0f;    // extra gap between lines
    float maxWidth = 0.0f;       // wrap width; <= 0 disables wrapping
    bool rightAligned = false;   // Java's HUD chat is left-aligned
    std::size_t maxLines = 10;   // hard cap, oldest lines are dropped first
};

struct PlacedLine {
    std::string text;
    float x = 0.0f;       // left edge of the text
    float y = 0.0f;       // top edge of the text
    float width = 0.0f;   // estimated text width
    float height = 0.0f;  // line height
    float textSize = 0.0f;
    float alpha = 1.0f;
};

struct Placement {
    std::vector<PlacedLine> lines; // oldest first
    float left = 0.0f;
    float top = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};

// Stacks `lines` (oldest first) upward from `options.bottomY`, newest at the
// bottom, exactly like the Java Edition HUD chat.
inline Placement placeLines(const std::vector<std::string>& lines,
                            const std::vector<float>& alphas,
                            const LayoutOptions& options) {
    Placement placement;
    const float textSize = std::max(options.textSize, 1.0f);
    const float lineHeight = textSize + std::max(options.lineSpacing, 0.0f);

    const std::size_t cap = std::max<std::size_t>(options.maxLines, 1);
    const std::size_t first = lines.size() > cap ? lines.size() - cap : 0;
    if (first >= lines.size()) {
        placement.left = options.x;
        placement.top = options.bottomY;
        placement.width = 0.0f;
        placement.height = 0.0f;
        return placement;
    }

    // Right-aligned blocks still anchor on their left edge so the HUD editor
    // box stays put; only the text within its own width moves.
    float widest = 0.0f;
    for (std::size_t index = first; index < lines.size(); ++index) {
        widest = std::max(widest, textWidth(lines[index], textSize));
    }

    float bottom = options.bottomY;
    for (std::size_t index = lines.size(); index-- > first;) {
        PlacedLine line;
        line.text = lines[index];
        line.width = textWidth(line.text, textSize);
        line.height = lineHeight;
        line.textSize = textSize;
        line.alpha = index < alphas.size() ? alphas[index] : 1.0f;
        line.y = bottom - lineHeight;
        line.x = options.rightAligned ? options.x + (widest - line.width) : options.x;
        placement.lines.push_back(std::move(line));
        bottom -= lineHeight;
    }

    std::reverse(placement.lines.begin(), placement.lines.end());
    placement.left = options.x;
    placement.top = bottom;
    placement.width = std::max(widest, 1.0f);
    placement.height = std::max(options.bottomY - bottom, lineHeight);
    return placement;
}

} // namespace bedrocktools::javachat
