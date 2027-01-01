// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "credits.h"
#include "menu_screen.h"

#include <doctest/doctest.h>

#include <string>

using namespace dmm::app::ui;

namespace {

std::string allText(const CreditsScreen &s)
{
    std::string all;
    for (std::size_t i = 0; i < s.count(); ++i) {
        all += std::string(s.line(i)) + ' ';
    }
    return all;
}

bool has(const std::string &text, const char *part)
{
    return text.find(part) != std::string::npos;
}

} // namespace

TEST_CASE("credits: lines break at a space, after a slash or when full")
{
    std::string_view text = "one two three";
    CHECK(takeLine(text, 7) == "one two");
    CHECK(takeLine(text, 7) == "three");
    CHECK(text.empty());
    text = "one twofold";
    CHECK(takeLine(text, 6) == "one");
    CHECK(takeLine(text, 6) == "twofol");
    CHECK(takeLine(text, 6) == "d");
    text = "a.org/by/1-0/";
    CHECK(takeLine(text, 10) == "a.org/by/");
    CHECK(takeLine(text, 10) == "1-0/");
}

TEST_CASE("credits: every notice is there and every line fits")
{
    CreditsScreen s;
    s.open(true);
    for (std::size_t i = 0; i < s.count(); ++i) {
        CAPTURE(s.line(i));
        CHECK(s.line(i).size() <= static_cast<std::size_t>(TextLineChars));
    }
    const std::string text = allText(s);
    for (const char *part : {"Tommi Tauriainen", "Henri Lavikainen", "ODC-By 1.0", "Tatoeba", "Amazon.com",
             "Frederic Cambus", "deltamm-org"}) {
        CAPTURE(part);
        CHECK(has(text, part));
    }
    s.open(false);
    CHECK_FALSE(has(allText(s), "Tatoeba"));
    CHECK(has(allText(s), "Frederic Cambus"));
}

TEST_CASE("credits: scrolling stops at both ends")
{
    CreditsScreen s;
    s.open(true);
    CHECK_FALSE(s.move(-1));
    CHECK(s.move(1));
    CHECK(s.first() == 1);
    CHECK(s.move(-TextLines));
    CHECK(s.first() == 0);
    while (s.move(TextLines)) {
    }
    CHECK(s.first() == s.count() - static_cast<std::size_t>(TextLines));
    s.open(true);
    CHECK(s.first() == 0);
}
