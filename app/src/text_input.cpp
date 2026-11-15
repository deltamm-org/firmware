// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "text_input.h"

#include "standby.h"

#include "dmm/lib/format.h"

#include <algorithm>

namespace dmm::app::ui {

namespace {

using namespace services;
namespace p = palette;

const Font &Small = fonts::Spleen5x8;
const Font &Body = fonts::Spleen6x12;
const Font &TextFont = fonts::Spleen8x16;
constexpr int TitleH = 13;
const int RowH = TextFont.height + 2; // room for the underline
constexpr int KeysH = StandbyScreen::HintH;

int width(const Font &f, std::string_view s)
{
    int n = 0;
    for (const char c : s) {
        n += (static_cast<unsigned char>(c) & 0xC0) != 0x80 ? 1 : 0;
    }
    return n * f.width;
}

void glyph(Display &d, const Font &f, int x, int y, char16_t c, Color fg, Color bg)
{
    d.drawBitmap(x, y, f.width, f.height, f.glyph(c), static_cast<int>(f.bytesPerRow()), fg, bg);
}

} // namespace

void TextInputScreen::draw(Display &d, int top, const TextEditor &editor, std::string_view title, std::string_view optionsKey)
{
    drawTitle(d, top, editor, editor.symbolsOpen() ? "Symbols" : title);
    if (editor.symbolsOpen()) {
        drawSymbols(d, top + TitleH + 2, editor);
    } else {
        drawText(d, top + TitleH + 2, editor);
    }
    drawKeys(d, editor, optionsKey);
}

void TextInputScreen::drawTitle(Display &d, int top, const TextEditor &editor, std::string_view title)
{
    const int w = d.width();
    d.fillRect(0, top, w, TitleH - 1, p::Ground);
    services::drawText(d, Body, 4, top + 1, title, p::Dim, p::Ground);
    // The writing mode, and the language: inverted while its dictionary
    // predicts the words.
    const std::string_view code = editor.language().code;
    const std::string_view mode = editor.modeText();
    const bool predicting = editor.mode() == TextEditor::Mode::Predictive && !editor.spelling();
    const int codeX = w - 4 - width(Body, code) - 2;
    d.fillRect(codeX - 2, top, width(Body, code) + 4, TitleH - 1, predicting ? p::Text : p::Ground);
    services::drawText(d, Body, codeX, top + 1, code, predicting ? p::Ground : p::Dim, predicting ? p::Text : p::Ground);
    services::drawText(d, Body, codeX - 4 - width(Body, mode), top + 1, mode, p::Text, p::Ground);
    d.fillRect(0, top + TitleH - 1, w, 1, p::Rule);
    d.fillRect(0, top + TitleH, w, 2, p::Ground);
}

void TextInputScreen::drawText(Display &d, int top, const TextEditor &editor)
{
    const std::span<const char16_t> text = editor.text();
    const std::size_t len = text.size();
    // Line starts, wrapping at spaces where a word would not fit.
    std::uint8_t starts[TextEditor::Capacity + 2];
    std::size_t lines = 1;
    starts[0] = 0;
    for (std::size_t at = 0;;) {
        std::size_t end = at;
        std::size_t space = len;
        while (end < len && end - at < Columns && text[end] != u'\n') {
            if (text[end] == u' ') {
                space = end;
            }
            ++end;
        }
        if (end >= len) {
            // A full last line: the cursor after it goes to the next.
            if (end - at == Columns) {
                starts[lines++] = static_cast<std::uint8_t>(len);
            }
            break;
        }
        const bool breakHere = text[end] == u'\n' || text[end] == u' ';
        const std::size_t next = breakHere ? end + 1 : space < len && space > at ? space + 1
                                                                                 : end;
        starts[lines++] = static_cast<std::uint8_t>(next);
        at = next;
    }
    auto lineEnd = [&](std::size_t line) {
        std::size_t end = line + 1 < lines ? starts[line + 1] : len;
        if (end > starts[line] && text[end - 1] == u'\n') {
            --end;
        }
        return end;
    };
    const std::size_t cursor = editor.cursor();
    std::size_t cursorLine = 0;
    while (cursorLine + 1 < lines && starts[cursorLine + 1] <= cursor) {
        ++cursorLine;
    }
    if (cursorLine < m_firstLine) {
        m_firstLine = cursorLine;
    } else if (cursorLine >= m_firstLine + Rows) {
        m_firstLine = cursorLine - Rows + 1;
    }
    m_firstLine = std::min(m_firstLine, lines > 0 ? lines - 1 : 0);

    const std::size_t markStart = editor.markStart();
    const std::size_t markEnd = markStart + editor.markLength();
    const int w = d.width();
    for (int r = 0; r < Rows; ++r) {
        const int y = top + r * RowH;
        const std::size_t line = m_firstLine + static_cast<std::size_t>(r);
        int x = 0;
        d.fillRect(0, y + TextFont.height, w, RowH - TextFont.height, p::Ground);
        if (line < lines) {
            const std::size_t end = lineEnd(line);
            for (std::size_t i = starts[line]; i < end; ++i) {
                glyph(d, TextFont, x, y, text[i], p::Text, p::Ground);
                if (i >= markStart && i < markEnd) {
                    d.fillRect(x, y + TextFont.height, TextFont.width, 1, editor.unknownWord() ? p::Warn : p::Text);
                }
                x += TextFont.width;
            }
            if (line == cursorLine) {
                // The rest of a likelier word, dimmed; a question mark for a
                // word no dictionary entry fits.
                int hx = x;
                if (cursor == end) {
                    if (editor.unknownWord() && hx + TextFont.width <= w) {
                        glyph(d, TextFont, hx, y, u'?', p::Warn, p::Ground);
                        hx += TextFont.width;
                    }
                    for (const char16_t c : editor.hint()) {
                        if (hx + TextFont.width > w) {
                            break;
                        }
                        glyph(d, TextFont, hx, y, c, p::Dim, p::Ground);
                        hx += TextFont.width;
                    }
                }
                d.fillRect(hx, y, w - hx, TextFont.height, p::Ground);
                const int cx = static_cast<int>(cursor - starts[line]) * TextFont.width;
                d.fillRect(std::min(cx, w - 1), y, 1, TextFont.height, p::Text);
                continue;
            }
        }
        d.fillRect(x, y, w - x, TextFont.height, p::Ground);
    }
    const int bottom = top + Rows * RowH;
    const int keysTop = d.height() - KeysH;
    if (bottom < keysTop) {
        d.fillRect(0, bottom, w, keysTop - bottom, p::Ground);
    }
}

void TextInputScreen::drawSymbols(Display &d, int top, const TextEditor &editor)
{
    const std::span<const char16_t> symbols = TextEditor::symbols();
    const int w = d.width();
    const int cellW = w / static_cast<int>(TextEditor::SymbolColumns);
    const auto rows = static_cast<int>((symbols.size() + TextEditor::SymbolColumns - 1) / TextEditor::SymbolColumns);
    for (int r = 0; r < std::max(rows, Rows); ++r) {
        const int y = top + r * RowH;
        for (int c = 0; c < static_cast<int>(TextEditor::SymbolColumns); ++c) {
            const auto i = static_cast<std::size_t>(r) * TextEditor::SymbolColumns + static_cast<std::size_t>(c);
            const int x = c * cellW;
            if (i >= symbols.size()) {
                d.fillRect(x, y, cellW, RowH, p::Ground);
                continue;
            }
            const bool on = i == editor.symbolIndex();
            const Color fill = on ? p::Text : p::Ground;
            d.fillRect(x, y, cellW, RowH, fill);
            glyph(d, TextFont, x + (cellW - TextFont.width) / 2, y + 1, symbols[i], on ? p::Ground : p::Text, fill);
        }
    }
    const int bottom = top + std::max(rows, Rows) * RowH;
    const int keysTop = d.height() - KeysH;
    if (bottom < keysTop) {
        d.fillRect(0, bottom, w, keysTop - bottom, p::Ground);
    }
}

void TextInputScreen::drawKeys(Display &d, const TextEditor &editor, std::string_view optionsKey)
{
    const int w = d.width();
    const int y = d.height() - KeysH;
    d.fillRect(0, y, w, 1, p::Rule);
    d.fillRect(0, y + 1, w, KeysH - 1, p::Ground);
    lib::StaticString<32> idle;
    idle << "Menu OK  " << optionsKey << " Opt  * Sym";
    std::string_view keys = idle.view();
    if (editor.symbolsOpen()) {
        keys = "Menu Insert  Exit Back";
    } else if (editor.spelling()) {
        keys = "Menu Keep  Exit Delete";
    } else if (editor.unknownWord()) {
        keys = "* Spell  Exit Delete";
    } else if (!editor.hint().empty()) {
        keys = "Down Take  * Next";
    } else if (editor.markLength() > 0 && editor.mode() == TextEditor::Mode::Predictive) {
        keys = "* Next  0 Space";
    }
    services::drawText(d, Small, 3, y + 2, keys, p::Dim, p::Ground);
    lib::StaticString<6> left;
    left << editor.remaining();
    services::drawText(d, Small, w - 3 - width(Small, left.view()), y + 2, left.view(), p::Dim, p::Ground);
}

} // namespace dmm::app::ui
