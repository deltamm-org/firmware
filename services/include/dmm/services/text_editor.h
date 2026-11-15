// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/os/os.h"
#include "dmm/services/input.h"
#include "dmm/services/predictive_text.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace dmm::services {

/// A writing language: the characters on each digit key in the order
/// repeated presses give them, and its dictionary, if the build has one.
struct TextLanguage
{
    std::string_view name; // "English"
    std::string_view code; // "EN"
    /// UTF-8, keys 0..9; the key's digit follows them.
    std::string_view keys[10];
    /// The dictionary for prediction; nullptr when the build has none.
    std::span<const std::uint8_t> (*dictionary)() = nullptr;
};

/// The languages built in; the first is the default.
std::span<const TextLanguage> textLanguages();

/// Text entry on a phone keypad, as on the classic mobile phones.
///
/// - 2..9 write letters: with prediction on, one press per letter and the
///   dictionary picks the word; with it off, repeated presses step through
///   the key's letters, and a pause or another key takes the letter.
/// - * shows the next matching word; after the last, it asks for the word
///   to be spelled letter by letter (then kept as the user's own). Outside
///   a word, or held, it opens the symbol table, where * and # write
///   themselves.
/// - 0 ends the word with a space. 1 writes punctuation, stepped with
///   repeated presses or *; inside a word it is an apostrophe or hyphen.
/// - Holding a digit writes the digit.
/// - # steps Abc, abc and ABC; twice quickly turns prediction on or off;
///   held, it switches to and from numbers.
/// - Exit deletes, held it goes on, after a while by whole words; on an
///   empty text it leaves.
/// - Up and Down move the cursor; Down takes the word shown dimmed
///   after the one being written.
/// - Menu accepts the text (or the word being spelled).
/// - The first front key asks for the options.
///
/// Text is kept as code points up to U+FFFF. Uses no heap.
class TextEditor
{
public:
    static constexpr std::size_t Capacity = 160;
    /// A pause this long takes the letter being stepped through.
    static constexpr os::Ticks MultiTapMs = 1000;
    static constexpr os::Ticks DoublePressMs = 300;
    /// Held, Exit deletes this many letters before it deletes words.
    static constexpr int LetterRepeats = 8;

    enum class Mode : std::uint8_t
    {
        Predictive,
        MultiTap,
        Numbers,
    };
    enum class Case : std::uint8_t
    {
        Sentence, // capital at the start of a sentence
        Lower,
        Upper,
    };
    enum class Result : std::uint8_t
    {
        Unchanged,
        Changed,
        /// Exit on an empty text.
        Leave,
        /// Menu: the text is ready.
        Accepted,
        /// The first front key: the caller shows the options.
        Options,
    };

    TextEditor();

    /// Writes in @p language: its keys, and its dictionary for prediction.
    void setLanguage(const TextLanguage &language);
    const TextLanguage &language() const { return *m_language; }
    void setPredictive(bool on);
    bool predictive() const { return m_predictive; }
    /// Prediction is possible: the language has a dictionary.
    bool canPredict() const { return m_dictionary.valid(); }

    Result key(Key key, KeyDebouncer::EventType type, os::Ticks now);
    /// Takes the letter being stepped through after its pause.
    Result tick(os::Ticks now);
    /// Moves the cursor (channel knob).
    Result move(int steps);
    /// Inserts @p cp at the cursor, ending any word being written.
    void insert(char16_t cp);
    void clear();

    std::span<const char16_t> text() const { return {m_text, m_length}; }
    std::size_t cursor() const { return m_cursor; }
    std::size_t remaining() const { return Capacity - m_length; }
    /// The characters being written: a predicted word, a spelled word or
    /// the character being stepped through; length 0 when none.
    std::size_t markStart() const { return m_markStart; }
    std::size_t markLength() const { return m_markLength; }
    /// No dictionary word fits the keys typed.
    bool unknownWord() const { return m_unknown; }
    /// The rest of the likeliest longer word, to show dimmed after the
    /// cursor.
    std::span<const char16_t> hint() const { return {m_hint, m_hintLength}; }
    Mode mode() const { return m_mode; }
    Case letterCase() const { return m_case; }
    bool spelling() const { return m_spelling; }
    /// "Abc", "abc", "ABC", "123" or "Spell".
    std::string_view modeText() const;

    /// The symbol table, while open.
    static std::span<const char16_t> symbols();
    bool symbolsOpen() const { return m_symbolsOpen; }
    std::size_t symbolIndex() const { return m_symbol; }
    static constexpr std::size_t SymbolColumns = 8;

private:
    void commitWord(bool learn);
    void commitPending();
    void lookup();
    void showChoice();
    void replaceMark(std::span<const char16_t> chars);
    bool insertAt(std::size_t at, char16_t cp);
    void eraseAt(std::size_t at, std::size_t count);
    // @p c in the current case: @p first = the first letter of a word
    // starting at @p at.
    char16_t cased(char16_t c, std::size_t at, bool first, bool capital) const;
    bool wordStart(std::size_t at) const;
    bool sentenceStart(std::size_t at) const;
    std::string_view keyChars(int digit) const;
    std::size_t keyCharCount(int digit) const;
    char16_t keyChar(int digit, std::size_t index) const;
    Result digitPress(int digit, os::Ticks now);
    Result digitHeld(int digit);
    Result starPress();
    Result starHeld();
    void openSymbols();
    Result hashPress(os::Ticks now);
    Result hashHeld();
    Result clearPress();
    Result clearRepeat();
    Result symbolKey(Key key, KeyDebouncer::EventType type);
    void startSpelling();
    void endSpelling(bool keep);
    bool letterOf(char16_t cp, std::uint8_t &index) const;

    const TextLanguage *m_language;
    predictive::Dictionary m_dictionary;
    predictive::Predictor m_predictor;
    bool m_predictive = true;
    Mode m_mode = Mode::Predictive;
    Mode m_modeBeforeNumbers = Mode::Predictive;
    Case m_case = Case::Sentence;
    Case m_caseBeforeHash = Case::Sentence;
    os::Ticks m_hashAt = 0;
    bool m_hashRecent = false;

    char16_t m_text[Capacity] = {};
    std::size_t m_length = 0;
    std::size_t m_cursor = 0;
    std::size_t m_markStart = 0;
    std::size_t m_markLength = 0;

    // The word being written with prediction.
    std::uint8_t m_keys[predictive::MaxWord] = {};
    std::size_t m_keyCount = 0;
    std::size_t m_choice = 0;
    bool m_unknown = false;
    char16_t m_hint[predictive::MaxWord] = {};
    std::size_t m_hintLength = 0;
    predictive::Candidate m_hintWord;

    // The character being stepped through.
    int m_pendingKey = -1;
    std::size_t m_pendingIndex = 0;
    os::Ticks m_pendingAt = 0;
    // What the last digit press did, for a hold to undo.
    enum class LastPress : std::uint8_t
    {
        None,
        WordKey,     // added a key to the predicted word
        NewPending,  // started stepping a key
        StepPending, // stepped the key's character on
        Space,       // ended a word with a space
        Digit,
    };
    LastPress m_lastPress = LastPress::None;

    // What the last * did, for a hold to undo.
    enum class StarStep : std::uint8_t
    {
        None,
        Choice,
        Spelling,
        Punctuation,
    };
    StarStep m_starStep = StarStep::None;
    std::size_t m_starKeys = 0; // the word's keys before it was spelled

    bool m_exitDown = false;
    int m_exitRepeats = 0;

    bool m_spelling = false;
    std::size_t m_spellStart = 0;
    bool m_symbolsOpen = false;
    std::size_t m_symbol = 0;
};

} // namespace dmm::services
