// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/services/display.h"

#include <cstddef>
#include <string_view>

/// The credits: who made what the firmware consists of, under which
/// licence, and where the full notices are.
namespace dmm::app::ui {

/// Takes the next line of at most @p chars characters off @p text: broken
/// at a space, else after a slash, else where the line is full.
std::string_view takeLine(std::string_view &text, std::size_t chars);

/// The credits as a text to scroll, under the status bar.
class CreditsScreen
{
public:
    /// From the top; with the word lists' notice when @p wordLists.
    void open(bool wordLists);
    /// Scrolls by @p lines; false when already at that end.
    bool move(int lines);
    void draw(services::Display &d) const;

    std::size_t first() const { return m_first; }
    std::size_t count() const { return m_count; }
    /// Line @p index; empty past the end.
    std::string_view line(std::size_t index) const;

private:
    bool m_wordLists = false;
    std::size_t m_first = 0;
    std::size_t m_count = 0;
};

} // namespace dmm::app::ui
