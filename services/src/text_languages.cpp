// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/text_editor.h"

namespace dmm::services {

namespace dictionaries {
// Built from word lists given at configure time (tools/dictgen).
#ifdef DMM_DICTIONARY_EN
std::span<const std::uint8_t> english();
#endif
#ifdef DMM_DICTIONARY_FI
std::span<const std::uint8_t> finnish();
#endif
} // namespace dictionaries

namespace {

#ifdef DMM_DICTIONARY_EN
constexpr auto EnglishDictionary = &dictionaries::english;
#else
constexpr std::span<const std::uint8_t> (*EnglishDictionary)() = nullptr;
#endif
#ifdef DMM_DICTIONARY_FI
constexpr auto FinnishDictionary = &dictionaries::finnish;
#else
constexpr std::span<const std::uint8_t> (*FinnishDictionary)() = nullptr;
#endif

constexpr std::string_view Punctuation = ".,?!'\"-()@/:_";

constexpr TextLanguage Languages[] = {
    {"English", "EN", {" ", Punctuation, "abc", "def", "ghi", "jkl", "mno", "pqrs", "tuv", "wxyz"}, EnglishDictionary},
    {"Suomi", "FI", {" ", Punctuation, "abcäå", "def", "ghi", "jkl", "mnoö", "pqrs", "tuv", "wxyz"}, FinnishDictionary},
};

} // namespace

std::span<const TextLanguage> textLanguages()
{
    return Languages;
}

} // namespace dmm::services
