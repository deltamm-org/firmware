// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/text_editor.h"

#include <algorithm>

namespace dmm::services {

namespace {

using predictive::Candidate;
using Type = KeyDebouncer::EventType;

// The symbol table; U+00B6 stands for a line break.
constexpr char16_t Symbols[] = {u'.', u',', u'?', u'!', u'\'', u'"', u'-', u'(', u')', u'@', u'/', u':', u'_', u';',
    u'+', u'&', u'%', u'*', u'=', u'<', u'>', u'£', u'$', u'¥', u'¤', u'[', u']', u'{', u'}', u'\\', u'~', u'^', u'¡',
    u'¿', u'§', u'#', u'|', u'°', u'½', u'¶'};
constexpr char16_t LineBreakSymbol = u'¶';

char16_t upper(char16_t c)
{
    if ((c >= u'a' && c <= u'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7)) {
        return static_cast<char16_t>(c - 0x20);
    }
    return c;
}

char16_t lower(char16_t c)
{
    if ((c >= u'A' && c <= u'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7)) {
        return static_cast<char16_t>(c + 0x20);
    }
    return c;
}

// The @p index-th code point of UTF-8 @p s (up to three bytes each), or 0.
char16_t nthChar(std::string_view s, std::size_t index)
{
    std::size_t i = 0;
    while (i < s.size()) {
        const auto lead = static_cast<std::uint8_t>(s[i]);
        const std::size_t len = lead < 0x80 ? 1 : (lead & 0xE0) == 0xC0 ? 2
                                                                        : 3;
        if (index == 0) {
            if (len == 1) {
                return lead;
            }
            if (i + len > s.size()) {
                return 0;
            }
            const auto b1 = static_cast<std::uint8_t>(s[i + 1]) & 0x3Fu;
            if (len == 2) {
                return static_cast<char16_t>(((lead & 0x1Fu) << 6) | b1);
            }
            return static_cast<char16_t>(((lead & 0x0Fu) << 12) | (b1 << 6) | (static_cast<std::uint8_t>(s[i + 2]) & 0x3Fu));
        }
        --index;
        i += len;
    }
    return 0;
}

std::size_t charCount(std::string_view s)
{
    std::size_t n = 0;
    for (const char c : s) {
        n += (static_cast<std::uint8_t>(c) & 0xC0) != 0x80 ? 1 : 0;
    }
    return n;
}

int digitOf(Key key)
{
    return key >= Key::Digit0 && key <= Key::Digit9 ? static_cast<int>(key) - static_cast<int>(Key::Digit0) : -1;
}

} // namespace

TextEditor::TextEditor()
    : m_language(&textLanguages()[0])
{
    setLanguage(*m_language);
}

void TextEditor::setLanguage(const TextLanguage &language)
{
    commitWord(false);
    commitPending();
    m_language = &language;
    m_dictionary = language.dictionary != nullptr ? predictive::Dictionary(language.dictionary()) : predictive::Dictionary();
    m_predictor.setDictionary(m_dictionary.valid() ? &m_dictionary : nullptr);
    setPredictive(m_predictive);
}

void TextEditor::setPredictive(bool on)
{
    commitWord(false);
    commitPending();
    m_predictive = on;
    if (m_mode != Mode::Numbers) {
        m_mode = on && canPredict() ? Mode::Predictive : Mode::MultiTap;
    }
    m_modeBeforeNumbers = on && canPredict() ? Mode::Predictive : Mode::MultiTap;
}

std::string_view TextEditor::modeText() const
{
    if (m_mode == Mode::Numbers) {
        return "123";
    }
    if (m_spelling) {
        return "Spell";
    }
    switch (m_case) {
    case Case::Sentence:
        return "Abc";
    case Case::Lower:
        return "abc";
    case Case::Upper:
        return "ABC";
    }
    return "";
}

std::span<const char16_t> TextEditor::symbols()
{
    return Symbols;
}

void TextEditor::clear()
{
    m_keyCount = 0;
    m_pendingKey = -1;
    m_spelling = false;
    m_symbolsOpen = false;
    m_unknown = false;
    m_length = 0;
    m_cursor = 0;
    m_markStart = 0;
    m_markLength = 0;
    m_hintLength = 0;
    m_lastPress = LastPress::None;
}

bool TextEditor::insertAt(std::size_t at, char16_t cp)
{
    if (m_length >= Capacity || at > m_length) {
        return false;
    }
    std::move_backward(m_text + at, m_text + m_length, m_text + m_length + 1);
    m_text[at] = cp;
    ++m_length;
    return true;
}

void TextEditor::eraseAt(std::size_t at, std::size_t count)
{
    if (at >= m_length) {
        return;
    }
    count = std::min(count, m_length - at);
    std::move(m_text + at + count, m_text + m_length, m_text + at);
    m_length -= count;
    if (m_cursor > at) {
        m_cursor = m_cursor >= at + count ? m_cursor - count : at;
    }
}

void TextEditor::insert(char16_t cp)
{
    commitWord(true);
    commitPending();
    if (insertAt(m_cursor, cp)) {
        ++m_cursor;
    }
}

bool TextEditor::sentenceStart(std::size_t at) const
{
    while (at > 0 && m_text[at - 1] == u' ') {
        --at;
    }
    if (at == 0) {
        return true;
    }
    const char16_t c = m_text[at - 1];
    return c == u'.' || c == u'!' || c == u'?' || c == u'\n';
}

bool TextEditor::wordStart(std::size_t at) const
{
    return at == 0 || m_text[at - 1] == u' ' || m_text[at - 1] == u'\n';
}

char16_t TextEditor::cased(char16_t c, std::size_t at, bool first, bool capital) const
{
    switch (m_case) {
    case Case::Upper:
        return upper(c);
    case Case::Lower:
        return first && capital ? upper(c) : c;
    case Case::Sentence:
        return first && (capital || sentenceStart(at)) ? upper(c) : c;
    }
    return c;
}

std::string_view TextEditor::keyChars(int digit) const
{
    return m_language->keys[std::clamp(digit, 0, 9)];
}

std::size_t TextEditor::keyCharCount(int digit) const
{
    return charCount(keyChars(digit));
}

char16_t TextEditor::keyChar(int digit, std::size_t index) const
{
    if (index >= keyCharCount(digit)) {
        return static_cast<char16_t>(u'0' + digit);
    }
    return nthChar(keyChars(digit), index);
}

void TextEditor::replaceMark(std::span<const char16_t> chars)
{
    eraseAt(m_markStart, m_markLength);
    m_cursor = m_markStart;
    std::size_t n = 0;
    for (const char16_t c : chars) {
        if (!insertAt(m_markStart + n, c)) {
            break;
        }
        ++n;
    }
    m_markLength = n;
    m_cursor = m_markStart + n;
}

void TextEditor::showChoice()
{
    char16_t chars[predictive::MaxWord];
    std::size_t n = 0;
    m_hintLength = 0;
    const std::size_t count = m_predictor.count();
    m_unknown = count == 0;
    if (m_unknown) {
        // No word fits: the best start of a word for as many keys as have
        // one, then each remaining key's first letter. Only starts the
        // words reach are tried: each lookup is costly in a long word.
        std::size_t known = std::min(m_keyCount - 1, m_predictor.reach());
        while (known > 0 && m_predictor.lookup({m_keys, known}) == 0) {
            --known;
        }
        if (known > 0 && m_predictor.count() > 0) {
            const Candidate &c = m_predictor.candidate(0);
            for (std::size_t i = 0; i < c.length; ++i) {
                chars[n++] = cased(static_cast<char16_t>(m_dictionary.letter(c.letters[i])), m_markStart, i == 0, c.capital);
            }
        }
        for (std::size_t i = n; i < m_keyCount; ++i) {
            chars[n++] = cased(m_keys[i] == 1 ? u'\'' : keyChar(m_keys[i], 0), m_markStart, i == 0, false);
        }
        m_predictor.lookup({m_keys, m_keyCount});
        replaceMark({chars, n});
        return;
    }
    const Candidate &c = m_predictor.candidate(std::min(m_choice, count - 1));
    for (std::size_t i = 0; i < c.length; ++i) {
        chars[n++] = cased(static_cast<char16_t>(m_dictionary.letter(c.letters[i])), m_markStart, i == 0, c.capital);
    }
    replaceMark({chars, n});
    // The likeliest longer word, when it is likelier than the one shown.
    if (m_predictor.completion(c, m_hintWord) && (!c.complete || m_hintWord.score > c.score)) {
        for (std::size_t i = c.length; i < m_hintWord.length; ++i) {
            m_hint[m_hintLength++] = cased(static_cast<char16_t>(m_dictionary.letter(m_hintWord.letters[i])), m_markStart, false, false);
        }
    }
}

void TextEditor::lookup()
{
    m_predictor.lookup({m_keys, m_keyCount});
    m_choice = 0;
    showChoice();
}

void TextEditor::commitWord(bool learn)
{
    if (m_keyCount > 0 && learn && !m_unknown && m_predictor.count() > 0) {
        // Only whole words: the start of one is no word to keep.
        const predictive::Candidate &c = m_predictor.candidate(std::min(m_choice, m_predictor.count() - 1));
        if (c.complete) {
            m_predictor.learn(c);
        }
    }
    m_keyCount = 0;
    m_unknown = false;
    m_hintLength = 0;
    if (!m_spelling) {
        m_markLength = 0;
    }
}

void TextEditor::commitPending()
{
    m_pendingKey = -1;
    if (m_spelling) {
        m_markStart = m_spellStart;
        m_markLength = m_cursor - m_spellStart;
    } else if (m_keyCount == 0) {
        m_markLength = 0;
    }
}

bool TextEditor::letterOf(char16_t cp, std::uint8_t &index) const
{
    const int i = m_dictionary.letterIndex(lower(cp));
    index = static_cast<std::uint8_t>(i < 0 ? 0 : i);
    return i >= 0;
}

void TextEditor::startSpelling()
{
    eraseAt(m_markStart, m_markLength);
    m_cursor = m_markStart;
    m_keyCount = 0;
    m_unknown = false;
    m_hintLength = 0;
    m_spelling = true;
    m_spellStart = m_cursor;
    m_markStart = m_cursor;
    m_markLength = 0;
}

void TextEditor::endSpelling(bool keep)
{
    commitPending();
    if (keep && m_cursor > m_spellStart && m_cursor - m_spellStart <= predictive::MaxWord) {
        Candidate word;
        bool ok = true;
        for (std::size_t i = m_spellStart; i < m_cursor && ok; ++i) {
            ok = letterOf(m_text[i], word.letters[word.length++]);
        }
        if (ok) {
            word.capital = m_text[m_spellStart] != lower(m_text[m_spellStart]) && !sentenceStart(m_spellStart);
            m_predictor.learn(word);
        }
    }
    m_spelling = false;
    m_markLength = 0;
}

TextEditor::Result TextEditor::digitPress(int digit, os::Ticks now)
{
    if (m_mode == Mode::Numbers) {
        insert(static_cast<char16_t>(u'0' + digit));
        m_lastPress = LastPress::Digit;
        return Result::Changed;
    }
    const bool predicting = m_mode == Mode::Predictive && !m_spelling;
    if (digit == 0 && m_spelling) {
        endSpelling(true);
        insert(u' ');
        m_lastPress = LastPress::Space;
        return Result::Changed;
    }
    if (digit == 0 && predicting) {
        commitWord(true);
        commitPending();
        if (insertAt(m_cursor, u' ')) {
            ++m_cursor;
        }
        m_lastPress = LastPress::Space;
        return Result::Changed;
    }
    if (digit >= 1 && predicting && !(digit == 1 && m_keyCount == 0)) {
        if (m_pendingKey >= 0) {
            commitPending();
        }
        if (m_keyCount == 0) {
            if (m_length >= Capacity) {
                return Result::Unchanged;
            }
            m_markStart = m_cursor;
            m_markLength = 0;
        }
        if (m_keyCount >= predictive::MaxWord || m_markStart + m_keyCount >= Capacity) {
            return Result::Unchanged;
        }
        m_keys[m_keyCount++] = static_cast<std::uint8_t>(digit);
        m_predictor.lookup({m_keys, m_keyCount});
        if (digit == 1 && m_predictor.count() == 0) {
            // No word goes on with an apostrophe or hyphen: the word ends
            // and punctuation follows.
            --m_keyCount;
            m_predictor.lookup({m_keys, m_keyCount});
            m_choice = std::min(m_choice, m_predictor.count() > 0 ? m_predictor.count() - 1 : 0);
            commitWord(true);
        } else {
            m_choice = 0;
            showChoice();
            m_lastPress = LastPress::WordKey;
            return Result::Changed;
        }
    }
    // Stepping through the key's characters.
    if (m_pendingKey == digit && now - m_pendingAt < MultiTapMs) {
        m_pendingIndex = (m_pendingIndex + 1) % (keyCharCount(digit) + 1);
        const std::size_t at = m_cursor - 1;
        m_text[at] = m_pendingIndex < keyCharCount(digit) ? cased(keyChar(digit, m_pendingIndex), at, wordStart(at), false)
                                                          : keyChar(digit, m_pendingIndex);
        m_pendingAt = now;
        m_lastPress = LastPress::StepPending;
        return Result::Changed;
    }
    commitWord(true);
    commitPending();
    if (m_length >= Capacity) {
        return Result::Unchanged;
    }
    m_markStart = m_cursor;
    const char16_t first = cased(keyChar(digit, 0), m_cursor, wordStart(m_cursor), false);
    insertAt(m_cursor, first);
    ++m_cursor;
    m_pendingKey = digit;
    m_pendingIndex = 0;
    m_pendingAt = now;
    if (m_spelling) {
        m_markStart = m_spellStart;
        m_markLength = m_cursor - m_spellStart;
    } else {
        m_markLength = 1;
    }
    m_lastPress = LastPress::NewPending;
    return Result::Changed;
}

TextEditor::Result TextEditor::digitHeld(int digit)
{
    switch (m_lastPress) {
    case LastPress::WordKey:
        if (m_keyCount > 0) {
            --m_keyCount;
        }
        if (m_keyCount > 0) {
            lookup();
            commitWord(false);
        } else {
            eraseAt(m_markStart, m_markLength);
            m_cursor = m_markStart;
            commitWord(false);
        }
        break;
    case LastPress::NewPending:
        if (m_cursor > 0) {
            eraseAt(m_cursor - 1, 1);
        }
        m_pendingKey = -1;
        break;
    case LastPress::StepPending:
        if (m_cursor > 0 && m_pendingIndex > 0) {
            --m_pendingIndex;
            const std::size_t at = m_cursor - 1;
            m_text[at] = cased(keyChar(digit, m_pendingIndex), at, wordStart(at), false);
        }
        break;
    case LastPress::Space:
        if (m_cursor > 0) {
            eraseAt(m_cursor - 1, 1);
        }
        break;
    case LastPress::Digit:
    case LastPress::None:
        return Result::Unchanged;
    }
    commitPending();
    if (insertAt(m_cursor, static_cast<char16_t>(u'0' + digit))) {
        ++m_cursor;
    }
    commitPending();
    m_lastPress = LastPress::Digit;
    return Result::Changed;
}

TextEditor::Result TextEditor::starPress()
{
    m_starStep = StarStep::None;
    if (m_mode == Mode::Predictive && !m_spelling && m_keyCount > 0) {
        if (m_choice + 1 < m_predictor.count()) {
            m_starStep = StarStep::Choice;
            ++m_choice;
            showChoice();
        } else {
            m_starStep = StarStep::Spelling;
            m_starKeys = m_keyCount;
            startSpelling();
        }
        return Result::Changed;
    }
    if (m_mode == Mode::Predictive && !m_spelling && m_pendingKey == 1 && m_cursor > 0) {
        m_starStep = StarStep::Punctuation;
        m_pendingIndex = (m_pendingIndex + 1) % keyCharCount(1);
        m_text[m_cursor - 1] = keyChar(1, m_pendingIndex);
        return Result::Changed;
    }
    openSymbols();
    return Result::Changed;
}

TextEditor::Result TextEditor::starHeld()
{
    // What the press did is undone first.
    switch (m_starStep) {
    case StarStep::None:
        return Result::Unchanged;
    case StarStep::Choice:
        --m_choice;
        showChoice();
        break;
    case StarStep::Spelling:
        m_spelling = false;
        m_keyCount = m_starKeys;
        showChoice();
        break;
    case StarStep::Punctuation:
        m_pendingIndex = (m_pendingIndex + keyCharCount(1) - 1) % keyCharCount(1);
        m_text[m_cursor - 1] = keyChar(1, m_pendingIndex);
        break;
    }
    m_starStep = StarStep::None;
    openSymbols();
    return Result::Changed;
}

void TextEditor::openSymbols()
{
    commitWord(true);
    commitPending();
    m_symbolsOpen = true;
    m_symbol = 0;
}

TextEditor::Result TextEditor::hashPress(os::Ticks now)
{
    if (m_mode == Mode::Numbers) {
        return Result::Unchanged;
    }
    if (m_hashRecent && now - m_hashAt < DoublePressMs) {
        m_hashRecent = false;
        m_case = m_caseBeforeHash;
        if (canPredict()) {
            setPredictive(!m_predictive);
        }
        return Result::Changed;
    }
    m_caseBeforeHash = m_case;
    m_case = m_case == Case::Sentence ? Case::Lower : m_case == Case::Lower ? Case::Upper
                                                                            : Case::Sentence;
    m_hashRecent = true;
    m_hashAt = now;
    if (m_keyCount > 0) {
        showChoice();
    }
    return Result::Changed;
}

TextEditor::Result TextEditor::hashHeld()
{
    m_hashRecent = false;
    m_case = m_caseBeforeHash;
    if (m_mode == Mode::Numbers) {
        m_mode = m_modeBeforeNumbers;
    } else {
        if (m_spelling) {
            endSpelling(true);
        }
        commitWord(true);
        commitPending();
        m_modeBeforeNumbers = m_mode;
        m_mode = Mode::Numbers;
    }
    return Result::Changed;
}

TextEditor::Result TextEditor::clearPress()
{
    if (m_keyCount > 0) {
        --m_keyCount;
        if (m_keyCount == 0) {
            eraseAt(m_markStart, m_markLength);
            m_cursor = m_markStart;
            m_markLength = 0;
            m_hintLength = 0;
            m_unknown = false;
        } else {
            lookup();
        }
        return Result::Changed;
    }
    if (m_pendingKey >= 0) {
        m_pendingKey = -1;
    }
    if (m_spelling && m_cursor == m_spellStart) {
        endSpelling(false);
        return Result::Changed;
    }
    if (m_cursor > 0) {
        eraseAt(m_cursor - 1, 1);
        commitPending();
        return Result::Changed;
    }
    return m_length == 0 ? Result::Leave : Result::Unchanged;
}

TextEditor::Result TextEditor::clearRepeat()
{
    if (m_length == 0) {
        return Result::Unchanged;
    }
    if (m_spelling || m_exitRepeats < LetterRepeats) {
        ++m_exitRepeats;
        return clearPress();
    }
    if (m_cursor == 0) {
        return Result::Unchanged;
    }
    const auto spaceBefore = [this] { return m_text[m_cursor - 1] == u' ' || m_text[m_cursor - 1] == u'\n'; };
    commitWord(false);
    while (m_cursor > 0 && spaceBefore()) {
        eraseAt(m_cursor - 1, 1);
    }
    while (m_cursor > 0 && !spaceBefore()) {
        eraseAt(m_cursor - 1, 1);
    }
    commitPending();
    return Result::Changed;
}

TextEditor::Result TextEditor::symbolKey(Key key, Type type)
{
    const bool step = type == Type::Press || type == Type::Repeat;
    if (!step) {
        return Result::Unchanged;
    }
    const std::size_t n = std::size(Symbols);
    const int digit = digitOf(key);
    int move = 0;
    if (key == Key::Up || digit == 4) {
        move = -1;
    } else if (key == Key::Down || digit == 6) {
        move = 1;
    } else if (digit == 2) {
        move = -static_cast<int>(SymbolColumns);
    } else if (digit == 8) {
        move = static_cast<int>(SymbolColumns);
    }
    if (move != 0) {
        m_symbol = static_cast<std::size_t>((static_cast<int>(m_symbol) + move + static_cast<int>(n)) % static_cast<int>(n));
        return Result::Changed;
    }
    if (type != Type::Press) {
        return Result::Unchanged;
    }
    if (key == Key::Menu || digit == 5) {
        m_symbolsOpen = false;
        insert(Symbols[m_symbol] == LineBreakSymbol ? u'\n' : Symbols[m_symbol]);
        return Result::Changed;
    }
    if (key == Key::Star || key == Key::Hash) {
        m_symbolsOpen = false;
        insert(key == Key::Star ? u'*' : u'#');
        return Result::Changed;
    }
    if (key == Key::Exit) {
        m_symbolsOpen = false;
        return Result::Changed;
    }
    return Result::Unchanged;
}

TextEditor::Result TextEditor::key(Key key, Type type, os::Ticks now)
{
    if (m_symbolsOpen) {
        return symbolKey(key, type);
    }
    const int digit = digitOf(key);
    if (digit >= 0) {
        if (type == Type::Press) {
            return digitPress(digit, now);
        }
        if (type == Type::LongPress) {
            return digitHeld(digit);
        }
        return Result::Unchanged;
    }
    if (type == Type::Press) {
        m_lastPress = LastPress::None;
    }
    switch (key) {
    case Key::Star:
        return type == Type::Press ? starPress() : type == Type::LongPress ? starHeld()
                                                                           : Result::Unchanged;
    case Key::Hash:
        return type == Type::Press ? hashPress(now) : type == Type::LongPress ? hashHeld()
                                                                              : Result::Unchanged;
    case Key::Exit:
        if (type == Type::Press) {
            m_exitRepeats = 0;
            const Result result = clearPress();
            m_exitDown = result != Result::Leave;
            return result;
        }
        if (type == Type::Release) {
            m_exitDown = false;
        }
        // Held since a press on another screen it deletes nothing.
        return type == Type::Repeat && m_exitDown ? clearRepeat() : Result::Unchanged;
    case Key::Menu:
        if (type != Type::Press) {
            return Result::Unchanged;
        }
        if (m_spelling) {
            endSpelling(true);
            return Result::Changed;
        }
        commitWord(true);
        commitPending();
        return Result::Accepted;
    case Key::Front1:
        if (type != Type::Press || m_spelling) {
            return Result::Unchanged;
        }
        commitWord(true);
        commitPending();
        return Result::Options;
    case Key::Up:
    case Key::Down:
        if (type != Type::Press && type != Type::Repeat) {
            return Result::Unchanged;
        }
        if (key == Key::Down && type == Type::Press && m_keyCount > 0 && m_hintLength > 0) {
            // Take the longer word shown dimmed.
            const Candidate word = m_hintWord;
            m_keyCount = 0;
            for (std::size_t i = 0; i < word.length; ++i) {
                m_keys[m_keyCount++] = static_cast<std::uint8_t>(m_dictionary.key(word.letters[i]));
            }
            char16_t chars[predictive::MaxWord];
            for (std::size_t i = 0; i < word.length; ++i) {
                chars[i] = cased(static_cast<char16_t>(m_dictionary.letter(word.letters[i])), m_markStart, i == 0, word.capital);
            }
            replaceMark({chars, word.length});
            m_hintLength = 0;
            // Later * presses step through the longer word's own matches.
            m_predictor.lookup({m_keys, m_keyCount});
            m_choice = 0;
            for (std::size_t i = 0; i < m_predictor.count(); ++i) {
                if (sameLetters(m_predictor.candidate(i), word)) {
                    m_choice = i;
                }
            }
            return Result::Changed;
        }
        return move(key == Key::Down ? 1 : -1);
    default:
        return Result::Unchanged;
    }
}

TextEditor::Result TextEditor::move(int steps)
{
    if (m_symbolsOpen) {
        const int n = static_cast<int>(std::size(Symbols));
        m_symbol = static_cast<std::size_t>(((static_cast<int>(m_symbol) + steps) % n + n) % n);
        return Result::Changed;
    }
    if (m_spelling) {
        endSpelling(true);
    }
    commitWord(true);
    commitPending();
    const auto target = static_cast<std::ptrdiff_t>(m_cursor) + steps;
    const std::size_t next = static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(target, 0, static_cast<std::ptrdiff_t>(m_length)));
    if (next == m_cursor) {
        return Result::Changed;
    }
    m_cursor = next;
    return Result::Changed;
}

TextEditor::Result TextEditor::tick(os::Ticks now)
{
    if (m_hashRecent && now - m_hashAt >= DoublePressMs) {
        m_hashRecent = false;
    }
    if (m_pendingKey >= 0 && now - m_pendingAt >= MultiTapMs) {
        commitPending();
        return Result::Changed;
    }
    return Result::Unchanged;
}

} // namespace dmm::services
