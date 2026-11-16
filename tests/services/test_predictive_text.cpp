// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/predictive_text.h"
#include "dmm/services/text_editor.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <vector>

namespace dmm::services::dictionaries {
std::span<const std::uint8_t> testEnglish();
std::span<const std::uint8_t> testFinnish();
} // namespace dmm::services::dictionaries

using namespace dmm;
using namespace dmm::services;
using predictive::Candidate;
using predictive::Dictionary;
using predictive::Predictor;
using Type = KeyDebouncer::EventType;

namespace {

constexpr std::string_view Punctuation = ".,?!'\"-()@/:_";
const TextLanguage English{"English", "EN", {" ", Punctuation, "abc", "def", "ghi", "jkl", "mno", "pqrs", "tuv", "wxyz"},
    &dictionaries::testEnglish};
const TextLanguage Finnish{"Suomi", "FI", {" ", Punctuation, "abcäå", "def", "ghi", "jkl", "mnoö", "pqrs", "tuv", "wxyz"},
    &dictionaries::testFinnish};

std::string utf8(char32_t c)
{
    std::string s;
    if (c < 0x80) {
        s += static_cast<char>(c);
    } else if (c < 0x800) {
        s += static_cast<char>(0xC0 | (c >> 6));
        s += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        s += static_cast<char>(0xE0 | (c >> 12));
        s += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        s += static_cast<char>(0x80 | (c & 0x3F));
    }
    return s;
}

std::string word(const Dictionary &d, const Candidate &c)
{
    std::string s;
    for (std::size_t i = 0; i < c.length; ++i) {
        s += utf8(d.letter(c.letters[i]));
    }
    return s;
}

std::vector<std::uint8_t> keys(std::string_view digits)
{
    std::vector<std::uint8_t> k;
    for (const char c : digits) {
        k.push_back(static_cast<std::uint8_t>(c - '0'));
    }
    return k;
}

std::vector<std::string> lookup(Predictor &p, const Dictionary &d, std::string_view digits)
{
    const std::vector<std::uint8_t> k = keys(digits);
    std::vector<std::string> out;
    const std::size_t n = p.lookup(k);
    for (std::size_t i = 0; i < n; ++i) {
        out.push_back(word(d, p.candidate(i)));
    }
    return out;
}

// The best candidate, or "" when there is none.
std::string first(Predictor &p, const Dictionary &d, std::string_view digits)
{
    const auto words = lookup(p, d, digits);
    return words.empty() ? std::string() : words.front();
}

// Drives a TextEditor with key presses, 300 ms apart.
struct Typist
{
    TextEditor editor;
    os::Ticks now = 1000;

    explicit Typist(const TextLanguage &language) { editor.setLanguage(language); }

    TextEditor::Result press(Key key)
    {
        now += 300;
        const TextEditor::Result r = editor.key(key, Type::Press, now);
        editor.key(key, Type::Release, now + 100);
        return r;
    }
    void hold(Key key)
    {
        now += 300;
        editor.key(key, Type::Press, now);
        editor.key(key, Type::LongPress, now + 1000);
        editor.key(key, Type::Release, now + 1100);
        now += 1100;
    }
    // Presses digit keys given as text: "4663 0".
    void type(std::string_view digits)
    {
        for (const char c : digits) {
            if (c >= '0' && c <= '9') {
                press(static_cast<Key>(static_cast<int>(Key::Digit0) + (c - '0')));
            }
        }
    }
    void wait(os::Ticks ms)
    {
        now += ms;
        editor.tick(now);
    }
    std::string text() const
    {
        std::string s;
        for (const char16_t c : editor.text()) {
            s += utf8(c);
        }
        return s;
    }
    std::string hint() const
    {
        std::string s;
        for (const char16_t c : editor.hint()) {
            s += utf8(c);
        }
        return s;
    }
};

} // namespace

TEST_CASE("the dictionary header names its letters and keys")
{
    const Dictionary d(dictionaries::testEnglish());
    REQUIRE(d.valid());
    CHECK(d.words() == 26);
    CHECK(d.letter(0) == U'a');
    CHECK(d.key(d.letterIndex(U's')) == 7);
    CHECK(d.key(d.letterIndex(U'\'')) == 1);
    CHECK(d.letterIndex(U'ä') == -1);
    CHECK_FALSE(d.vowelHarmony());

    const Dictionary f(dictionaries::testFinnish());
    REQUIRE(f.valid());
    CHECK(f.key(f.letterIndex(U'ä')) == 2);
    CHECK(f.key(f.letterIndex(U'ö')) == 6);
    CHECK(f.vowelHarmony());
}

TEST_CASE("a damaged dictionary is refused")
{
    std::vector<std::uint8_t> data(dictionaries::testEnglish().begin(), dictionaries::testEnglish().end());
    data[0] = 'X';
    CHECK_FALSE(Dictionary(data).valid());
    CHECK_FALSE(Dictionary(std::span<const std::uint8_t>(data.data(), 10)).valid());
}

TEST_CASE("damaged word data gives fewer words, nothing worse")
{
    const auto good = dictionaries::testEnglish();
    std::uint32_t seed = 1;
    for (int round = 0; round < 1000; ++round) {
        std::vector<std::uint8_t> data(good.begin(), good.end());
        for (int i = 0; i < 4; ++i) {
            seed = seed * 1103515245u + 12345u;
            data[24 + (seed >> 8) % (data.size() - 24)] ^= static_cast<std::uint8_t>(1u << ((seed >> 4) % 8));
        }
        const Dictionary d(data);
        Predictor p;
        p.setDictionary(&d);
        for (const std::string_view digits : {"4663", "8437", "63", "4687", "36618", "2665", "7777777"}) {
            const std::size_t n = p.lookup(keys(digits));
            REQUIRE(n <= Predictor::MaxCandidates);
            for (std::size_t i = 0; i < n; ++i) {
                Candidate longer;
                p.completion(p.candidate(i), longer);
                CHECK(p.candidate(i).length <= predictive::MaxWord);
            }
        }
    }
}

TEST_CASE("words with the same keys come most frequent first")
{
    const Dictionary d(dictionaries::testEnglish());
    Predictor p;
    p.setDictionary(&d);
    const auto words = lookup(p, d, "4663");
    REQUIRE(words.size() >= 4);
    CHECK(words[0] == "home");
    CHECK(words[1] == "good");
    CHECK(words[2] == "gone");
    CHECK(words[3] == "hood");
    CHECK(first(p, d, "63") == "of");
    CHECK(first(p, d, "36618") == "don't");
    CHECK(first(p, d, "43") == "he");
}

TEST_CASE("the start of a likely longer word wins over a rare whole word")
{
    const Dictionary d(dictionaries::testEnglish());
    Predictor p;
    p.setDictionary(&d);
    // 8437: no word; "ther" leads to "there", the likeliest.
    const auto words = lookup(p, d, "8437");
    REQUIRE(!words.empty());
    CHECK(words[0] == "ther");
    CHECK_FALSE(p.candidate(0).complete);
    Candidate longer;
    REQUIRE(p.completion(p.candidate(0), longer));
    CHECK(word(d, longer) == "there");
    CHECK(longer.complete);
}

TEST_CASE("completion follows the best word below the letters")
{
    const Dictionary d(dictionaries::testEnglish());
    Predictor p;
    p.setDictionary(&d);
    REQUIRE(p.lookup(keys("4687")) > 0);
    Candidate longer;
    REQUIRE(p.completion(p.candidate(0), longer));
    CHECK(word(d, longer) == "house");
    Candidate c = longer;
    REQUIRE(p.completion(c, longer));
    CHECK(word(d, longer) == "houses");
    CHECK_FALSE(p.completion(longer, c));
}

TEST_CASE("capitalized words keep their capital")
{
    const Dictionary d(dictionaries::testEnglish());
    Predictor p;
    p.setDictionary(&d);
    REQUIRE(p.lookup(keys("4")) > 0);
    CHECK(word(d, p.candidate(0)) == "i");
    CHECK(p.candidate(0).capital);
    REQUIRE(p.lookup(keys("566366")) > 0);
    CHECK(word(d, p.candidate(0)) == "london");
    CHECK(p.candidate(0).capital);
}

TEST_CASE("recent words rank higher")
{
    const Dictionary d(dictionaries::testEnglish());
    Predictor p;
    p.setDictionary(&d);
    REQUIRE(p.lookup(keys("2665")) == 2);
    CHECK(word(d, p.candidate(0)) == "book");
    const Candidate cool = p.candidate(1);
    p.learn(cool);
    REQUIRE(p.lookup(keys("2665")) == 2);
    CHECK(word(d, p.candidate(0)) == "cool");
}

TEST_CASE("a word the dictionary lacks is kept once written")
{
    const Dictionary d(dictionaries::testEnglish());
    Predictor p;
    p.setDictionary(&d);
    CHECK(lookup(p, d, "3367").empty());
    Candidate deft;
    for (const char32_t c : U"deft") {
        if (c != 0) {
            deft.letters[deft.length++] = static_cast<std::uint8_t>(d.letterIndex(c));
        }
    }
    CHECK_FALSE(p.known(deft));
    p.learn(deft);
    CHECK(first(p, d, "3338") == "deft");
    CHECK(first(p, d, "33") == "de"); // the start of it
}

TEST_CASE("an unknown Finnish form is a known word and an ending in harmony")
{
    const Dictionary d(dictionaries::testFinnish());
    Predictor p;
    p.setDictionary(&d);
    // kesässä: kesä + ssä, never kesässa.
    const auto words = lookup(p, d, "5372772");
    REQUIRE(!words.empty());
    CHECK(words[0] == "kesässä");
    CHECK(std::find(words.begin(), words.end(), "kesässa") == words.end());
    // talossa is in the list as it is.
    CHECK(first(p, d, "8256772") == "talossa");
    // autolla: auto + lla, never llä.
    const auto auto_ = lookup(p, d, "2886552");
    CHECK(std::find(auto_.begin(), auto_.end(), "autollä") == auto_.end());
}

TEST_CASE("a word the dictionary lacks: radioamatööri")
{
    const Dictionary d(dictionaries::testFinnish());
    Predictor p;
    p.setDictionary(&d);
    const auto words = lookup(p, d, "7234626286674");
    REQUIRE(!words.empty());
    CHECK(words[0] == "radioamatööri");
}

TEST_CASE("editor: one press per letter, star for the next word, 0 for a space")
{
    Typist t(English);
    t.type("4663");
    CHECK(t.text() == "Home");
    CHECK(t.editor.markLength() == 4);
    t.press(Key::Star);
    CHECK(t.text() == "Good");
    t.type("0");
    CHECK(t.text() == "Good ");
    CHECK(t.editor.markLength() == 0);
    t.type("43");
    CHECK(t.text() == "Good he");
    t.type("0");
    t.type("4");
    CHECK(t.text() == "Good he I");
}

TEST_CASE("a lookup tells how many keys the words reach")
{
    const Dictionary d(dictionaries::testEnglish());
    Predictor p;
    p.setDictionary(&d);
    const std::vector<std::uint8_t> k = keys("466399999999");
    CHECK(p.lookup(k) == 0);
    CHECK(p.reach() >= 4);
    CHECK(p.reach() < k.size());

    // The user's words reach as far as they fit.
    Candidate w;
    for (const char c : std::string_view("goodwwwwwwww")) {
        w.letters[w.length++] = static_cast<std::uint8_t>(d.letterIndex(static_cast<char32_t>(c)));
    }
    w.complete = true;
    p.learn(w);
    CHECK(p.lookup(keys("46639999999")) > 0);
    CHECK(p.reach() == 11);
}

TEST_CASE("editor: a long unknown word gets a stand-in for every key")
{
    Typist t(English);
    t.type("46639999999999999999999999999999");
    CHECK(t.editor.unknownWord());
    CHECK(t.text().size() == 32);
}

// The built-in languages have the dictionaries the build chose
// (DMM_DICTIONARIES); one without writes with multi-tap only.
void checkBuiltIn(const TextLanguage &language, bool chosen, std::string_view digits, std::string_view word,
    std::string_view multiTap)
{
    CAPTURE(language.code);
    CHECK((language.dictionary != nullptr) == chosen);
    Typist t(language);
    CHECK(t.editor.canPredict() == chosen);
    if (chosen) {
        const Dictionary d(language.dictionary());
        REQUIRE(d.valid());
        Predictor p;
        p.setDictionary(&d);
        const auto words = lookup(p, d, digits);
        CHECK(std::find(words.begin(), words.end(), word) != words.end());
        CHECK(t.editor.mode() == TextEditor::Mode::Predictive);
    } else {
        // Two quick presses of # cannot turn prediction on.
        CHECK(t.editor.mode() == TextEditor::Mode::MultiTap);
        t.editor.key(Key::Hash, Type::Press, t.now += 1000);
        t.editor.key(Key::Hash, Type::Press, t.now += 100);
        CHECK(t.editor.mode() == TextEditor::Mode::MultiTap);
        t.now += 1000;
        t.type(digits);
        CHECK(t.text() == multiTap);
    }
}

TEST_CASE("the built-in languages have the chosen dictionaries")
{
    const std::span<const TextLanguage> languages = textLanguages();
    REQUIRE(languages.size() == 2);
#ifdef DMM_DICTIONARY_EN
    constexpr bool English = true;
#else
    constexpr bool English = false;
#endif
#ifdef DMM_DICTIONARY_FI
    constexpr bool Finnish = true;
#else
    constexpr bool Finnish = false;
#endif
    checkBuiltIn(languages[0], English, "4663", "good", "Gnd");
    checkBuiltIn(languages[1], Finnish, "8256", "talo", "Tajm");
}

TEST_CASE("editor: a sentence starts with a capital")
{
    Typist t(English);
    t.type("843");
    t.press(Key::Digit1);
    CHECK(t.text() == "The.");
    t.type("0");
    t.type("63");
    CHECK(t.text() == "The. Of");
    t.type("0");
    t.press(Key::Hash); // abc
    t.type("63");
    CHECK(t.text() == "The. Of of");
    t.press(Key::Hash); // ABC, the word being written too
    CHECK(t.text() == "The. Of OF");
    t.type("0");
    t.type("63");
    CHECK(t.text() == "The. Of OF OF");
}

TEST_CASE("editor: the dimmed rest of a likelier word, taken with Down")
{
    Typist t(English);
    t.type("8437");
    CHECK(t.text() == "Ther");
    CHECK(t.hint() == "e");
    t.press(Key::Down);
    CHECK(t.text() == "There");
    CHECK(t.hint().empty());
    t.type("0");
    CHECK(t.text() == "There ");
}

TEST_CASE("editor: multi-tap after # twice quickly, and back")
{
    Typist t(English);
    CHECK(t.editor.mode() == TextEditor::Mode::Predictive);
    t.editor.key(Key::Hash, Type::Press, 5000);
    t.editor.key(Key::Hash, Type::Press, 5200);
    CHECK(t.editor.mode() == TextEditor::Mode::MultiTap);
    CHECK(t.editor.letterCase() == TextEditor::Case::Sentence);
    t.now = 6000;
    t.editor.key(Key::Digit4, Type::Press, 6000);
    t.editor.key(Key::Digit4, Type::Press, 6200);
    CHECK(t.text() == "H");
    t.editor.key(Key::Digit4, Type::Press, 6400);
    t.editor.key(Key::Digit4, Type::Press, 6600);
    CHECK(t.text() == "4"); // g h i 4
    t.editor.key(Key::Digit4, Type::Press, 6800);
    CHECK(t.text() == "G");
    t.editor.tick(8000);
    CHECK(t.editor.markLength() == 0);
    t.editor.key(Key::Digit4, Type::Press, 8100);
    t.editor.key(Key::Digit4, Type::Press, 8300);
    CHECK(t.text() == "Gh");
    t.editor.key(Key::Hash, Type::Press, 9000);
    t.editor.key(Key::Hash, Type::Press, 9200);
    CHECK(t.editor.mode() == TextEditor::Mode::Predictive);
}

TEST_CASE("editor: holding a digit writes it")
{
    Typist t(English);
    t.type("43");
    t.hold(Key::Digit2);
    CHECK(t.text() == "He2");
    t.hold(Key::Digit0);
    CHECK(t.text() == "He20");
}

TEST_CASE("editor: numbers while # is held")
{
    Typist t(English);
    t.hold(Key::Hash);
    CHECK(t.editor.mode() == TextEditor::Mode::Numbers);
    CHECK(t.editor.modeText() == "123");
    t.type("4663");
    CHECK(t.text() == "4663");
    t.hold(Key::Hash);
    CHECK(t.editor.mode() == TextEditor::Mode::Predictive);
}

TEST_CASE("editor: Exit deletes, and on nothing leaves")
{
    Typist t(English);
    t.type("4663");
    t.press(Key::Exit);
    CHECK(t.text() == "Hom"); // 466: the start of home
    t.type("0");
    CHECK(t.text() == "Hom ");
    t.press(Key::Exit);
    CHECK(t.text() == "Hom");
    t.editor.clear();
    CHECK(t.press(Key::Exit) == TextEditor::Result::Leave);
}

TEST_CASE("editor: Exit held deletes letters, then words, and never leaves")
{
    const auto repeat = [](Typist &t) { return t.editor.key(Key::Exit, Type::Repeat, t.now); };
    Typist t(English);
    t.type("4663046630466304663");
    REQUIRE(t.text() == "Home home home home");
    // Held since another screen, it deletes nothing.
    CHECK(repeat(t) == TextEditor::Result::Unchanged);
    t.editor.key(Key::Exit, Type::Press, t.now);
    for (int i = 0; i < TextEditor::LetterRepeats; ++i) {
        CHECK(repeat(t) == TextEditor::Result::Changed);
    }
    CHECK(t.text() == "Home home ");
    repeat(t);
    CHECK(t.text() == "Home ");
    repeat(t);
    CHECK(t.text().empty());
    CHECK(repeat(t) == TextEditor::Result::Unchanged);
    t.editor.key(Key::Exit, Type::Release, t.now);
    CHECK(repeat(t) == TextEditor::Result::Unchanged);
}

TEST_CASE("editor: * held opens the symbols and leaves the word as it was")
{
    Typist t(English);
    t.type("4663");
    t.hold(Key::Star);
    CHECK(t.editor.symbolsOpen());
    CHECK(t.text() == "Home");
    t.press(Key::Hash);
    CHECK_FALSE(t.editor.symbolsOpen());
    CHECK(t.text() == "Home#");
    t.press(Key::Star);
    t.press(Key::Star);
    CHECK(t.text() == "Home#*");
    // Also where the press would have started spelling.
    t.editor.clear();
    t.type("3338");
    const std::string word = t.text();
    REQUIRE(t.editor.unknownWord());
    t.hold(Key::Star);
    CHECK(t.editor.symbolsOpen());
    CHECK_FALSE(t.editor.spelling());
    CHECK(t.text() == word);
    // And after punctuation.
    t.editor.clear();
    t.type("1");
    t.hold(Key::Star);
    CHECK(t.editor.symbolsOpen());
    CHECK(t.text() == ".");
}

TEST_CASE("editor: Menu accepts the text, the first front key asks for the options")
{
    Typist t(English);
    t.type("4663");
    CHECK(t.press(Key::Front1) == TextEditor::Result::Options);
    CHECK(t.text() == "Home");
    CHECK(t.editor.markLength() == 0);
    t.type("0");
    t.type("4663");
    CHECK(t.press(Key::Menu) == TextEditor::Result::Accepted);
    CHECK(t.text() == "Home home");
    CHECK(t.editor.markLength() == 0);
    CHECK(t.press(Key::Front2) == TextEditor::Result::Unchanged);
}

TEST_CASE("editor: a word not in the dictionary is spelled and kept")
{
    Typist t(English);
    t.type("3338");
    CHECK(t.editor.unknownWord());
    t.press(Key::Star);
    CHECK(t.editor.spelling());
    CHECK(t.text().empty());
    t.type("3");
    t.wait(1200);
    t.type("33");
    t.wait(1200);
    t.type("333");
    t.wait(1200);
    t.type("8");
    CHECK(t.text() == "Deft");
    CHECK(t.press(Key::Menu) == TextEditor::Result::Changed);
    CHECK_FALSE(t.editor.spelling());
    t.type("0");
    t.type("3338");
    CHECK(t.text() == "Deft deft");
    CHECK_FALSE(t.editor.unknownWord());
}

TEST_CASE("editor: the symbol table")
{
    Typist t(English);
    t.press(Key::Star);
    REQUIRE(t.editor.symbolsOpen());
    t.press(Key::Down);
    t.press(Key::Down);
    CHECK(t.press(Key::Menu) == TextEditor::Result::Changed);
    CHECK_FALSE(t.editor.symbolsOpen());
    CHECK(t.text() == "?");
}

TEST_CASE("editor: Finnish letters on 2 and 6")
{
    Typist t(Finnish);
    t.type("5372772");
    CHECK(t.text() == "Kesässä");
    t.type("0");
    t.editor.key(Key::Hash, Type::Press, 50000);
    t.editor.key(Key::Hash, Type::Press, 50100); // multi-tap
    REQUIRE(t.editor.mode() == TextEditor::Mode::MultiTap);
    for (int i = 0; i < 4; ++i) {
        t.editor.key(Key::Digit2, Type::Press, 51000 + i * 200);
    }
    CHECK(t.text() == "Kesässä ä");
}
