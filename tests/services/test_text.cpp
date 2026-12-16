// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/display.h"

#include <doctest/doctest.h>

#include <utility>
#include <vector>

using namespace dmm::services;

namespace {

class RecordingDisplay final : public Display
{
public:
    void start() override {}
    int width() const override { return 160; }
    int height() const override { return 128; }
    void fillRect(int, int, int, int, Color) override {}
    void drawBitmap(int x, int, int, int, const std::uint8_t *rows, int, Color, Color) override
    {
        xs.push_back(x);
        glyphs.push_back(rows);
    }
    void setBacklight(int) override {}
    void setPanelOn(bool) override {}

    std::vector<int> xs;
    std::vector<const std::uint8_t *> glyphs;
};

} // namespace

TEST_CASE("text advances by the cell width and decodes UTF-8 to Latin-1 glyphs")
{
    RecordingDisplay d;
    const Font &f = fonts::Spleen6x12;
    CHECK(drawText(d, f, 4, 0, "Aä€", colors::White, colors::Black) == 4 + 3 * 6);
    CHECK(d.xs == std::vector<int>{4, 10, 16});
    CHECK(d.glyphs[0] == f.glyph('A'));
    CHECK(d.glyphs[1] == f.glyph(0xE4));
    CHECK(d.glyphs[2] == f.glyph('?')); // the euro sign is not in Latin-1
}

TEST_CASE("broken UTF-8 shows as '?' and drawing stops at the right edge")
{
    RecordingDisplay d;
    const Font &f = fonts::Spleen12x24;
    drawText(d, f, 0, 0, "\xC3", colors::White, colors::Black);
    CHECK(d.glyphs.back() == f.glyph('?'));
    d.xs.clear();
    drawText(d, f, 0, 0, "0123456789ABCDEF", colors::White, colors::Black);
    CHECK(d.xs.size() == 14); // 14 * 12 = 168 > 160: the 14th starts at 156
}

TEST_CASE("fonts have the expected cells and Latin-1 coverage")
{
    CHECK(fonts::Spleen5x8.width == 5);
    CHECK(fonts::Spleen5x8.last == 255);
    CHECK(fonts::Spleen6x12.last == 255);
    CHECK(fonts::Spleen8x16.height == 16);
    CHECK(fonts::Spleen12x24.bytesPerRow() == 2);
    // 'ä' differs from 'a' and from '?'.
    const auto rows = [](const Font &f, std::uint32_t cp) {
        return std::vector<std::uint8_t>(f.glyph(cp), f.glyph(cp) + f.bytesPerRow() * f.height);
    };
    CHECK(rows(fonts::Spleen6x12, 0xE4) != rows(fonts::Spleen6x12, 'a'));
    CHECK(rows(fonts::Spleen6x12, 0xE4) != rows(fonts::Spleen6x12, '?'));
}

namespace {

std::vector<std::uint8_t> glyphRows(const Font &f, std::uint32_t cp)
{
    return std::vector<std::uint8_t>(f.glyph(cp), f.glyph(cp) + f.bytesPerRow() * f.height);
}

} // namespace

TEST_CASE("every font draws the Nordic and German letters, each unlike its base letter")
{
    const std::pair<std::uint32_t, char> letters[] = {{0xE5, 'a'}, {0xE4, 'a'}, {0xF6, 'o'}, {0xC5, 'A'}, {0xC4, 'A'},
        {0xD6, 'O'}, {0xFC, 'u'}, {0xDC, 'U'}, {0xE9, 'e'}, {0xF8, 'o'}, {0xD8, 'O'}, {0xE6, 'a'}, {0xC6, 'A'}};
    for (const Font *f : {&fonts::Spleen5x8, &fonts::Spleen6x12, &fonts::Spleen8x16, &fonts::Spleen12x24}) {
        CAPTURE(f->height);
        const std::vector<std::uint8_t> blank(f->bytesPerRow() * f->height, 0);
        for (const auto &[cp, base] : letters) {
            CAPTURE(cp);
            CHECK(glyphRows(*f, cp) != glyphRows(*f, '?'));
            CHECK(glyphRows(*f, cp) != blank);
            CHECK(glyphRows(*f, cp) != glyphRows(*f, static_cast<std::uint32_t>(base)));
        }
        CHECK(glyphRows(*f, 0xE5) != glyphRows(*f, 0xE4));
        CHECK(glyphRows(*f, 0xC5) != glyphRows(*f, 0xC4));
        CHECK(glyphRows(*f, 0xF6) != glyphRows(*f, 0xF8));
    }
}

TEST_CASE("text length and prefix count characters, not bytes")
{
    CHECK(textLength("Pöytä") == 5);
    CHECK(textLength("") == 0);
    CHECK(textLength("\xC3") == 1); // a broken character still takes a cell
    CHECK(textPrefix("Pöytä", 2) == "Pö");
    CHECK(textPrefix("Pöytä", 9) == "Pöytä");
    CHECK(textPrefix("Pöytä", 0).empty());
}

TEST_CASE("packed text keeps one byte per character up to U+00FF")
{
    char packed[17];
    packText(packed, "Pöytä ÅÄÖ");
    CHECK(std::string_view(packed) == "P\xF6yt\xE4 \xC5\xC4\xD6");
    char utf8[33];
    CHECK(unpackText(utf8, packed) == "Pöytä ÅÄÖ");
    // Other characters and broken bytes become '?'; the end is cut to fit.
    packText(packed, "a€b\xC3");
    CHECK(std::string_view(packed) == "a?b?");
    packText(packed, "ÄÄÄÄÄÄÄÄÄÄÄÄÄÄÄÄÄÄ");
    CHECK(std::string_view(packed).size() == 16);
    CHECK(unpackText(utf8, packed).size() == 32);
    // A buffer too small for the next character ends before it.
    char small[4];
    CHECK(unpackText(small, "a\xE4\xE4") == "aä");
}
