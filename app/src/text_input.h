// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/services/display.h"
#include "dmm/services/text_editor.h"

#include <string_view>

namespace dmm::app::ui {

/// The text input test screen, below the status bar: a title row with the
/// writing mode, the text with the word being written underlined and the
/// cursor, and a bar naming the keys. The symbol table replaces the text
/// while it is open.
class TextInputScreen
{
public:
    static constexpr int Columns = 20;
    static constexpr int Rows = 5;

    /// Draws all of it; @p title names the screen.
    void draw(services::Display &d, int top, const services::TextEditor &editor, std::string_view title,
        std::string_view optionsKey);

private:
    void drawTitle(services::Display &d, int top, const services::TextEditor &editor, std::string_view title);
    void drawText(services::Display &d, int top, const services::TextEditor &editor);
    void drawSymbols(services::Display &d, int top, const services::TextEditor &editor);
    void drawKeys(services::Display &d, const services::TextEditor &editor, std::string_view optionsKey);

    // The first text line shown; moves only to keep the cursor in sight.
    std::size_t m_firstLine = 0;
};

} // namespace dmm::app::ui
