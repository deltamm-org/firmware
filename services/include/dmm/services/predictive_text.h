// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace dmm::services::predictive {

/// Longest word, in letters.
constexpr std::size_t MaxWord = 32;
/// Most objects (words and starts of words) one key sequence can mean.
constexpr std::size_t MaxObjects = 64;

/// A word list made by tools/dictgen for predictive text: letters, the key
/// of each letter, and a tree indexed by keys whose node for a key sequence
/// lists the words and starts of words it can mean, most likely first.
/// Read in place; the data must outlive it.
class Dictionary
{
public:
    Dictionary() = default;
    /// Checks the header; an invalid dictionary has no letters and no words.
    explicit Dictionary(std::span<const std::uint8_t> data);

    bool valid() const { return !m_data.empty(); }
    int letters() const;
    /// The letter at @p index as a lower-case code point.
    char32_t letter(int index) const;
    /// The digit key that writes letter @p index (1..9).
    int key(int index) const;
    /// The index of lower-case @p letter, -1 if the dictionary lacks it.
    int letterIndex(char32_t letter) const;
    /// Endings follow the word's vowels (back a o u, front ä ö y).
    bool vowelHarmony() const;
    /// Instructions mark the way to each object's likeliest longer word.
    bool marksBest() const;
    std::uint32_t words() const;

    // For the predictor.
    static constexpr std::uint32_t NoNode = 0xFFFFFFFF;
    std::uint32_t wordRoot() const;
    std::uint32_t endingRoot() const;
    /// The index of the @p n-th letter of @p key, -1 if it has fewer.
    int keyLetter(int key, int n) const;
    /// One key's objects at a node: where their instructions start, how
    /// many, and the node for the next key (NoNode if none).
    struct Packet
    {
        std::uint8_t key;
        std::uint8_t count;
        std::uint32_t instructions;
        std::uint32_t child;
    };
    /// Finds @p key's packet at @p node; false if it has none.
    bool packet(std::uint32_t node, int key, Packet &out) const;
    /// Reads all packets at @p node into @p out; returns how many (0 on
    /// damaged data).
    std::size_t packets(std::uint32_t node, std::span<Packet> out) const;
    /// An object: the @p letter-th letter of its key added to object
    /// @p parent of the list one key up.
    struct Instruction
    {
        std::uint8_t letter;
        std::uint8_t parent;
        bool word;
        bool capital;
        /// The start of the parent's likeliest longer word (marksBest()).
        bool best;
        /// A word with a likelier longer word below it (marksBest()).
        bool deeper;
    };
    /// Reads the instruction at bit @p at, in a packet of @p key; returns
    /// the position after it, NoNode on damaged data.
    std::uint32_t instruction(std::uint32_t at, int key, Instruction &out) const;

private:
    // The Huffman codes: key mask, packet length, instruction token on
    // keys 1..9, parent index, child, popular node.
    static constexpr int MaskCode = 0;
    static constexpr int LengthCode = 1;
    static constexpr int TokenCode = 1; // + key
    static constexpr int ParentCode = 11;
    static constexpr int ChildCode = 12;
    static constexpr int PopularCode = 13;
    static constexpr int Codes = 14;
    bool decode(int code, std::uint32_t &at, std::uint16_t &symbol) const;
    bool bits(std::uint32_t &at, int width, std::uint32_t &value) const;
    bool readPacket(std::uint32_t &at, int key, Packet &out, bool &follows) const;

    std::span<const std::uint8_t> m_data;
    std::uint16_t m_keys = 0;  // byte offset of the letters of each key
    std::uint16_t m_codes = 0; // byte offset of where each code is
    std::uint16_t m_popularCount = 0;
    std::uint32_t m_popular = 0; // byte offset of the popular nodes
    std::uint32_t m_nodes = 0;   // byte offset of the node data
    std::uint32_t m_bits = 0;    // node data length in bits
};

/// A word, or the start of longer words, as letter indices.
struct Candidate
{
    std::uint8_t letters[MaxWord] = {};
    std::uint8_t length = 0;
    /// Higher = more likely.
    std::int8_t score = 0;
    /// Written with a capital first letter.
    bool capital = false;
    /// A whole word; else only the start of longer ones.
    bool complete = false;
};

bool sameLetters(const Candidate &a, const Candidate &b);

/// Finds the words a sequence of digit keys can mean, best first: the
/// user's own words, the words and starts of longer words of the
/// dictionary, recently written ones first, and, where no word fits, words
/// made from what the dictionary knows. Uses no heap; all state is in the
/// object.
class Predictor
{
public:
    static constexpr std::size_t MaxCandidates = 8;
    static constexpr std::size_t UserWords = 8;
    static constexpr std::size_t RecentWords = 16;

    /// Uses @p dictionary (may be nullptr); forgets the user's words.
    void setDictionary(const Dictionary *dictionary);
    const Dictionary *dictionary() const { return m_dict; }

    /// Looks up @p keys (digits 1..9, at most MaxWord); returns how many
    /// candidates were found.
    std::size_t lookup(std::span<const std::uint8_t> keys);
    std::size_t count() const { return m_count; }
    /// How many of the last lookup's first keys the dictionary's words or
    /// the user's words follow; fewer keys than that are the only starts
    /// that can have candidates from a listed word.
    std::size_t reach() const { return m_reach; }
    const Candidate &candidate(std::size_t index) const { return m_results[index]; }

    /// The likeliest word longer than @p start that begins with its
    /// letters; its score is above @p start's only when @p start is not a
    /// whole word. False if there is none.
    bool completion(const Candidate &start, Candidate &out) const;

    /// @p word was written: it ranks higher from now on, and a word the
    /// dictionary lacks is kept as one of the user's words.
    void learn(const Candidate &word);
    /// The dictionary has @p word.
    bool known(const Candidate &word) const;

private:
    struct Results
    {
        Candidate *items;
        std::size_t capacity;
        std::size_t count;
    };
    struct Level;
    std::size_t walk(std::uint32_t root, std::span<const std::uint8_t> keys, Level *levels) const;
    void collect(const Level *levels, std::span<const std::uint8_t> keys, bool wholeOnly, Results &out) const;
    void search(std::uint32_t root, std::span<const std::uint8_t> keys, bool wholeOnly, Results &out, Level *levels) const;
    void offer(Results &out, const Candidate &c) const;
    void addUserWords(std::span<const std::uint8_t> keys, Results &out) const;
    void addUnlisted(std::span<const std::uint8_t> keys, std::size_t walked, Results &out) const;
    bool recent(const Candidate &c) const;
    bool harmonyFits(const Candidate &stem, const Candidate &ending) const;
    // The node below @p c's letters, @p c's index in its list and its
    // instruction; false if the dictionary lacks @p c.
    bool locate(const Candidate &c, std::uint32_t &node, std::uint8_t &index, Dictionary::Instruction &found) const;

    // One key's objects: the bit offset of their instructions (24 bits)
    // and how many.
    struct Level
    {
        std::uint8_t at[3];
        std::uint8_t count;
        std::uint32_t instructions() const { return at[0] | (at[1] << 8) | (static_cast<std::uint32_t>(at[2]) << 16); }
    };

    const Dictionary *m_dict = nullptr;
    Candidate m_results[MaxCandidates];
    std::size_t m_count = 0;
    std::size_t m_reach = 0;
    Level m_levels[MaxWord] = {};
    Candidate m_user[UserWords];
    std::uint8_t m_userCount = 0;
    std::uint16_t m_recent[RecentWords] = {};
    std::uint8_t m_recentCount = 0;
};

} // namespace dmm::services::predictive
