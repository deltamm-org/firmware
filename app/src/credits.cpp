// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "credits.h"

#include "menu_screen.h"

#include <algorithm>
#include <cstdint>

namespace dmm::app::ui {

namespace {

enum class Kind : std::uint8_t
{
    Heading,
    Text,
    WordLists,     // a heading only in images with a dictionary
    WordListsText, // text only in images with a dictionary
};

struct Paragraph
{
    Kind kind;
    std::string_view text;
};

constexpr Paragraph Paragraphs[] = {
    {Kind::Heading, "DeltaMM (MIT)"},
    {Kind::Text, "(c) 2026 Tommi Tauriainen, Henri Lavikainen"},
    {Kind::WordLists, "Dictionary (ODC-By 1.0)"},
    {Kind::WordListsText, "Contains information from FineWeb, FineWeb-2 and Tatoeba"},
    {Kind::Heading, "FreeRTOS (MIT)"},
    {Kind::Text, "(c) Amazon.com, Arm"},
    {Kind::Heading, "newlib (BSD)"},
    {Kind::Text, "(c) Red Hat and others"},
    {Kind::Heading, "Spleen fonts (BSD-2-Clause)"},
    {Kind::Text, "(c) Frederic Cambus"},
    {Kind::Heading, "Notices and licence texts"},
    {Kind::Text, "github.com/deltamm-org/firmware"},
};

bool heading(Kind k)
{
    return k == Kind::Heading || k == Kind::WordLists;
}

// Calls @p use(index, line, heading) for each line; returns how many.
template <typename Use>
std::size_t eachLine(bool wordLists, Use use)
{
    std::size_t n = 0;
    for (const Paragraph &p : Paragraphs) {
        if (!wordLists && (p.kind == Kind::WordLists || p.kind == Kind::WordListsText)) {
            continue;
        }
        for (std::string_view rest = p.text; !rest.empty();) {
            use(n++, takeLine(rest, static_cast<std::size_t>(TextLineChars)), heading(p.kind));
        }
    }
    return n;
}

} // namespace

std::string_view takeLine(std::string_view &text, std::size_t chars)
{
    std::size_t length = text.size();
    if (length > chars) {
        // A space right after a full line ends it too.
        const std::size_t space = text.rfind(' ', chars);
        const std::size_t slash = text.rfind('/', chars - 1);
        length = space != std::string_view::npos && space > 0 ? space
            : slash != std::string_view::npos                 ? slash + 1
                                                              : chars;
    }
    const std::string_view line(text.data(), length);
    text.remove_prefix(length);
    if (!text.empty() && text.front() == ' ') {
        text.remove_prefix(1);
    }
    return line;
}

void CreditsScreen::open(bool wordLists)
{
    m_wordLists = wordLists;
    m_first = 0;
    m_count = eachLine(wordLists, [](std::size_t, std::string_view, bool) {});
}

bool CreditsScreen::move(int lines)
{
    const int last = std::max(0, static_cast<int>(m_count) - TextLines);
    const auto to = static_cast<std::size_t>(std::clamp(static_cast<int>(m_first) + lines, 0, last));
    const bool moved = to != m_first;
    m_first = to;
    return moved;
}

std::string_view CreditsScreen::line(std::size_t index) const
{
    std::string_view found;
    eachLine(m_wordLists, [&](std::size_t n, std::string_view text, bool) {
        if (n == index) {
            found = text;
        }
    });
    return found;
}

void CreditsScreen::draw(services::Display &d) const
{
    TextLine lines[TextLines];
    eachLine(m_wordLists, [&](std::size_t n, std::string_view text, bool isHeading) {
        if (n >= m_first && n - m_first < static_cast<std::size_t>(TextLines)) {
            lines[n - m_first] = {text, isHeading};
        }
    });
    drawTextPage(d, "Tools > Credits", lines, m_first, m_count, "Up/Down: page   Exit: back");
}

} // namespace dmm::app::ui
