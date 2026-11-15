// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/predictive_text.h"

#include <algorithm>

namespace dmm::services::predictive {

namespace {

constexpr std::size_t HeaderBytes = 24;
constexpr std::uint8_t Version = 2;
constexpr int MaxLetters = 30;
constexpr int MaxCodeLength = 16;
constexpr int MaxNear = 24;
// Child codes: none, the node right after, a far pointer, near pointers of
// 1..MaxNear bits, a popular node.
constexpr std::uint16_t ChildNone = 0;
constexpr std::uint16_t ChildFollows = 1;
constexpr std::uint16_t ChildFar = 2;
constexpr std::uint16_t ChildNear = 3;
constexpr std::uint16_t ChildPopular = ChildNear + MaxNear;

// Scores: the user's words, then the dictionary's in its order (recent
// words moved up), the starts of the user's words, then unlisted words.
constexpr int UserScore = 127;
constexpr int DictionaryScore = 100;
constexpr int RecentBonus = 16;
constexpr int UserStartScore = 40;
constexpr int UnlistedScore = 30;

std::uint16_t le16(const std::uint8_t *p)
{
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

std::uint32_t le32(const std::uint8_t *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

std::int8_t clampScore(int score)
{
    return static_cast<std::int8_t>(std::clamp(score, -100, 127));
}

// FNV-1a over the letters, folded to 16 bits; 0 is kept for "none".
std::uint16_t wordHash(const Candidate &c)
{
    std::uint32_t h = 2166136261u;
    for (std::size_t i = 0; i < c.length; ++i) {
        h = (h ^ c.letters[i]) * 16777619u;
    }
    const auto folded = static_cast<std::uint16_t>(h ^ (h >> 16));
    return folded == 0 ? 1 : folded;
}

} // namespace

Dictionary::Dictionary(std::span<const std::uint8_t> data)
{
    const std::size_t size = data.size();
    if (size < HeaderBytes || data[0] != 'D' || data[1] != 'M' || data[2] != 'P' || data[3] != 'T' || data[4] != Version ||
        data[5] == 0 || data[5] > MaxLetters || data[20] == 0 || data[20] > 24) {
        return;
    }
    const std::size_t letters = data[5];
    const std::size_t keys = HeaderBytes + 3 * letters;
    const std::size_t codes = keys + 4 * 10;
    std::size_t at = codes + 5 * Codes;
    if (at > size) {
        return;
    }
    for (std::size_t i = 0; i < 40; ++i) {
        if (data[keys + i] != 0xFF && data[keys + i] >= letters) {
            return;
        }
    }
    // Each code where its index says, one after another.
    for (int code = 0; code < Codes; ++code) {
        const std::uint8_t *entry = &data[codes + 5u * static_cast<unsigned>(code)];
        const int lengths = entry[4];
        if (at + 1 + 2u * static_cast<unsigned>(lengths) > size || (data[at] & 0x7F) != lengths || lengths > MaxCodeLength ||
            le16(entry) != at + 1) {
            return;
        }
        std::size_t total = 0;
        for (int i = 0; i < lengths; ++i) {
            total += le16(&data[at + 1 + 2u * static_cast<unsigned>(i)]);
        }
        at += 1 + 2u * static_cast<unsigned>(lengths);
        if ((data[at - 1 - 2u * static_cast<unsigned>(lengths)] & 0x80) != 0) {
            if (le16(entry + 2) != 0) {
                return;
            }
        } else {
            if (le16(entry + 2) != at) {
                return;
            }
            at += 2 * total;
        }
        if (at > size) {
            return;
        }
    }
    if (at + 2 > size) {
        return;
    }
    m_popularCount = le16(&data[at]);
    m_popular = static_cast<std::uint32_t>(at + 2);
    m_nodes = m_popular + (m_popularCount * static_cast<std::uint32_t>(data[20]) + 7) / 8;
    if (m_nodes > size) {
        return;
    }
    m_bits = static_cast<std::uint32_t>((size - m_nodes) * 8);
    const std::uint32_t word = le32(&data[8]);
    const std::uint32_t ending = le32(&data[12]);
    if ((word != NoNode && word >= m_bits) || (ending != NoNode && ending >= m_bits)) {
        return;
    }
    m_keys = static_cast<std::uint16_t>(keys);
    m_codes = static_cast<std::uint16_t>(codes);
    m_data = data;
}

int Dictionary::letters() const
{
    return valid() ? m_data[5] : 0;
}

char32_t Dictionary::letter(int index) const
{
    if (index < 0 || index >= letters()) {
        return U'?';
    }
    return le16(&m_data[HeaderBytes + 3u * static_cast<unsigned>(index)]);
}

int Dictionary::key(int index) const
{
    if (index < 0 || index >= letters()) {
        return 0;
    }
    return m_data[HeaderBytes + 3u * static_cast<unsigned>(index) + 2];
}

int Dictionary::letterIndex(char32_t letter) const
{
    for (int i = 0; i < letters(); ++i) {
        if (this->letter(i) == letter) {
            return i;
        }
    }
    return -1;
}

bool Dictionary::vowelHarmony() const
{
    return valid() && (m_data[6] & 1) != 0;
}

bool Dictionary::marksBest() const
{
    return valid() && (m_data[6] & 2) != 0;
}

std::uint32_t Dictionary::words() const
{
    return valid() ? le32(&m_data[16]) : 0;
}

std::uint32_t Dictionary::wordRoot() const
{
    return valid() ? le32(&m_data[8]) : NoNode;
}

std::uint32_t Dictionary::endingRoot() const
{
    return valid() ? le32(&m_data[12]) : NoNode;
}

int Dictionary::keyLetter(int key, int n) const
{
    if (!valid() || key < 0 || key > 9 || n < 0 || n > 3) {
        return -1;
    }
    const std::uint8_t letter = m_data[m_keys + 4u * static_cast<unsigned>(key) + static_cast<unsigned>(n)];
    return letter == 0xFF ? -1 : letter;
}

bool Dictionary::bits(std::uint32_t &at, int width, std::uint32_t &value) const
{
    if (at > m_bits || static_cast<std::uint32_t>(width) > m_bits - at) {
        return false;
    }
    value = 0;
    for (int i = 0; i < width; ++i, ++at) {
        value = (value << 1) | ((m_data[m_nodes + (at >> 3)] >> (7 - (at & 7))) & 1u);
    }
    return true;
}

// Canonical Huffman: the codes of each length are consecutive numbers.
bool Dictionary::decode(int code, std::uint32_t &at, std::uint16_t &symbol) const
{
    const std::uint8_t *entry = &m_data[m_codes + 5u * static_cast<unsigned>(code)];
    const std::uint16_t counts = le16(entry);
    const std::uint16_t symbols = le16(entry + 2);
    std::uint32_t value = 0;
    std::uint32_t first = 0;
    std::uint32_t index = 0;
    for (int length = 0; length < entry[4]; ++length) {
        if (at >= m_bits) {
            return false;
        }
        value |= (m_data[m_nodes + (at >> 3)] >> (7 - (at & 7))) & 1u;
        ++at;
        const std::uint32_t count = le16(&m_data[counts + 2u * static_cast<unsigned>(length)]);
        if (value >= first && value - first < count) {
            const std::uint32_t i = index + value - first;
            symbol = symbols == 0 ? static_cast<std::uint16_t>(i) : le16(&m_data[symbols + 2 * i]);
            return true;
        }
        index += count;
        first = (first + count) << 1;
        value <<= 1;
    }
    return false;
}

std::uint32_t Dictionary::instruction(std::uint32_t at, int key, Instruction &out) const
{
    std::uint16_t token = 0;
    std::uint16_t parent = 0;
    if (!valid() || key < 1 || key > 9 || !decode(TokenCode + key, at, token) || !decode(ParentCode, at, parent) ||
        parent >= MaxObjects) {
        return NoNode;
    }
    out.letter = token & 3;
    out.parent = static_cast<std::uint8_t>(parent);
    out.word = (token & 4) != 0;
    out.capital = (token & 8) != 0;
    out.best = (token & 16) != 0;
    out.deeper = (token & 32) != 0;
    return at;
}

bool Dictionary::readPacket(std::uint32_t &at, int key, Packet &out, bool &follows) const
{
    std::uint16_t count = 0;
    if (!decode(LengthCode, at, count) || count == 0 || count > MaxObjects) {
        return false;
    }
    out.key = static_cast<std::uint8_t>(key);
    out.count = static_cast<std::uint8_t>(count);
    out.instructions = at;
    for (std::uint16_t i = 0; i < count; ++i) {
        Instruction ins{};
        at = instruction(at, key, ins);
        if (at == NoNode) {
            return false;
        }
    }
    std::uint16_t kind = 0;
    if (!decode(ChildCode, at, kind)) {
        return false;
    }
    out.child = NoNode;
    follows = kind == ChildFollows;
    std::uint32_t value = 0;
    if (kind == ChildFar) {
        if (!bits(at, m_data[20], value)) {
            return false;
        }
        out.child = value;
    } else if (kind >= ChildNear && kind < ChildPopular) {
        if (!bits(at, kind - ChildNear + 1, value)) {
            return false;
        }
        out.child = at + value;
    } else if (kind == ChildPopular) {
        std::uint16_t i = 0;
        if (!decode(PopularCode, at, i) || i >= m_popularCount) {
            return false;
        }
        const int width = m_data[20];
        for (std::uint32_t b = i * static_cast<std::uint32_t>(width), end = b + static_cast<std::uint32_t>(width); b < end; ++b) {
            value = (value << 1) | ((m_data[m_popular + (b >> 3)] >> (7 - (b & 7))) & 1u);
        }
        out.child = value;
    } else if (kind != ChildNone && kind != ChildFollows) {
        return false;
    }
    return out.child == NoNode || out.child < m_bits;
}

bool Dictionary::packet(std::uint32_t node, int key, Packet &out) const
{
    std::uint16_t mask = 0;
    if (!valid() || node >= m_bits || key < 1 || key > 9 || !decode(MaskCode, node, mask) || (mask & (1u << (key - 1))) == 0) {
        return false;
    }
    bool found = false;
    for (int k = 1; k <= 9; ++k) {
        if ((mask & (1u << (k - 1))) == 0) {
            continue;
        }
        Packet p{};
        bool follows = false;
        if (!readPacket(node, k, p, follows)) {
            return false;
        }
        if (k == key) {
            out = p;
            if (!follows) {
                return true;
            }
            found = true;
        }
    }
    // The child comes right after this node.
    out.child = node < m_bits ? node : NoNode;
    return found;
}

std::size_t Dictionary::packets(std::uint32_t node, std::span<Packet> out) const
{
    std::uint16_t mask = 0;
    if (!valid() || node >= m_bits || !decode(MaskCode, node, mask)) {
        return 0;
    }
    std::size_t n = 0;
    std::uint16_t follow = 0;
    for (int k = 1; k <= 9 && n < out.size(); ++k) {
        if ((mask & (1u << (k - 1))) == 0) {
            continue;
        }
        bool follows = false;
        if (!readPacket(node, k, out[n], follows)) {
            return 0;
        }
        follow = static_cast<std::uint16_t>(follow | (follows ? 1u << n : 0u));
        ++n;
    }
    for (std::size_t i = 0; i < n; ++i) {
        if ((follow & (1u << i)) != 0) {
            out[i].child = node < m_bits ? node : NoNode;
        }
    }
    return n;
}

bool sameLetters(const Candidate &a, const Candidate &b)
{
    return a.length == b.length && std::equal(a.letters, a.letters + a.length, b.letters);
}

void Predictor::setDictionary(const Dictionary *dictionary)
{
    m_dict = dictionary != nullptr && dictionary->valid() ? dictionary : nullptr;
    m_count = 0;
    m_userCount = 0;
    m_recentCount = 0;
}

bool Predictor::recent(const Candidate &c) const
{
    const std::uint16_t h = wordHash(c);
    return std::find(m_recent, m_recent + m_recentCount, h) != m_recent + m_recentCount;
}

// Keeps @p c among the best: sorted by score, ties in arrival order, the
// same letters once (the better one).
void Predictor::offer(Results &out, const Candidate &c) const
{
    for (std::size_t i = 0; i < out.count; ++i) {
        if (sameLetters(out.items[i], c)) {
            if (c.score <= out.items[i].score) {
                return;
            }
            std::move(out.items + i + 1, out.items + out.count, out.items + i);
            --out.count;
            break;
        }
    }
    std::size_t at = out.count;
    while (at > 0 && out.items[at - 1].score < c.score) {
        --at;
    }
    if (at >= out.capacity) {
        return;
    }
    const std::size_t keep = std::min(out.count, out.capacity - 1);
    std::move_backward(out.items + at, out.items + keep, out.items + keep + 1);
    out.items[at] = c;
    out.count = keep + 1;
}

// Follows the keys down the tree: the node for each key sequence lists its
// objects. Returns how many keys it got through.
std::size_t Predictor::walk(std::uint32_t root, std::span<const std::uint8_t> keys, Level *levels) const
{
    const std::size_t n = std::min(keys.size(), MaxWord);
    std::uint32_t node = root;
    for (std::size_t d = 0; d < n; ++d) {
        Dictionary::Packet p{};
        if (node == Dictionary::NoNode || !m_dict->packet(node, keys[d], p) || p.instructions >= (1u << 24)) {
            return d;
        }
        levels[d] = {{static_cast<std::uint8_t>(p.instructions), static_cast<std::uint8_t>(p.instructions >> 8),
                         static_cast<std::uint8_t>(p.instructions >> 16)},
            p.count};
        node = p.child;
    }
    return n;
}

// The objects of the last of @p keys, walked into @p levels, in their order.
// An object is valid when the object it builds on is.
void Predictor::collect(const Level *levels, std::span<const std::uint8_t> keys, bool wholeOnly, Results &out) const
{
    const Dictionary &dict = *m_dict;
    const std::size_t n = std::min(keys.size(), MaxWord);
    if (n == 0) {
        return;
    }
    std::uint64_t valid = 1; // the empty start above the first key
    std::uint64_t words = 0;
    std::uint64_t capitals = 0;
    for (std::size_t d = 0; d < n; ++d) {
        std::uint64_t next = 0;
        words = 0;
        capitals = 0;
        std::uint32_t at = levels[d].instructions();
        for (std::uint8_t i = 0; i < levels[d].count; ++i) {
            Dictionary::Instruction ins{};
            at = dict.instruction(at, keys[d], ins);
            if (at == Dictionary::NoNode) {
                return;
            }
            if (((valid >> ins.parent) & 1u) != 0 && dict.keyLetter(keys[d], ins.letter) >= 0) {
                next |= std::uint64_t{1} << i;
                words |= ins.word ? std::uint64_t{1} << i : 0;
                capitals |= ins.capital ? std::uint64_t{1} << i : 0;
            }
        }
        valid = next;
    }
    // The first objects in order, as many as could still rank among the
    // best with the bonus of a recent word.
    int rank = 0;
    for (std::uint8_t i = 0; i < levels[n - 1].count && rank < static_cast<int>(2 * MaxCandidates); ++i) {
        const bool word = ((words >> i) & 1u) != 0;
        if (((valid >> i) & 1u) == 0 || (wholeOnly && !word)) {
            continue;
        }
        Candidate c;
        c.length = static_cast<std::uint8_t>(n);
        c.complete = word;
        c.capital = ((capitals >> i) & 1u) != 0;
        // The letters, back up the levels.
        std::uint8_t index = i;
        for (std::size_t d = n; d-- > 0;) {
            Dictionary::Instruction ins{};
            std::uint32_t at = levels[d].instructions();
            for (std::uint8_t k = 0; k <= index && at != Dictionary::NoNode; ++k) {
                at = dict.instruction(at, keys[d], ins);
            }
            const int letter = dict.keyLetter(keys[d], ins.letter);
            if (at == Dictionary::NoNode || letter < 0) {
                return;
            }
            c.letters[d] = static_cast<std::uint8_t>(letter);
            index = ins.parent;
        }
        c.score = clampScore(DictionaryScore - rank + (word && recent(c) ? RecentBonus : 0));
        ++rank;
        offer(out, c);
    }
}

void Predictor::search(std::uint32_t root, std::span<const std::uint8_t> keys, bool wholeOnly, Results &out,
    Level *levels) const
{
    if (!keys.empty() && walk(root, keys, levels) == std::min(keys.size(), MaxWord)) {
        collect(levels, keys, wholeOnly, out);
    }
}

void Predictor::addUserWords(std::span<const std::uint8_t> keys, Results &out) const
{
    for (std::size_t u = 0; u < m_userCount; ++u) {
        const Candidate &w = m_user[u];
        if (w.length < keys.size()) {
            continue;
        }
        bool fits = true;
        for (std::size_t i = 0; i < keys.size() && fits; ++i) {
            fits = m_dict->key(w.letters[i]) == keys[i];
        }
        if (!fits) {
            continue;
        }
        Candidate c = w;
        c.length = static_cast<std::uint8_t>(keys.size());
        c.complete = w.length == keys.size();
        c.capital = w.capital;
        c.score = clampScore((c.complete ? UserScore : UserStartScore) - static_cast<int>(u));
        offer(out, c);
    }
}

bool Predictor::harmonyFits(const Candidate &stem, const Candidate &ending) const
{
    if (!m_dict->vowelHarmony()) {
        return true;
    }
    auto has = [&](const Candidate &c, char32_t a, char32_t b, char32_t d) {
        for (std::size_t i = 0; i < c.length; ++i) {
            const char32_t l = m_dict->letter(c.letters[i]);
            if (l == a || l == b || l == d) {
                return true;
            }
        }
        return false;
    };
    const bool stemBack = has(stem, U'a', U'o', U'u');
    return stemBack ? !has(ending, U'ä', U'ö', U'y') : !has(ending, U'a', U'o', U'u');
}

// Where no listed word fits all keys: words made from what the dictionary
// knows, longer known starts first. The first keys are those of the
// lookup, walked as far as @p walked keys.
void Predictor::addUnlisted(std::span<const std::uint8_t> keys, std::size_t walked, Results &out) const
{
    constexpr std::size_t Each = 3;
    const std::size_t n = keys.size();
    Level rest[MaxWord]; // the walks of the last keys
    int order = 0;
    auto join = [&](const Candidate &head, const Candidate &tail) {
        Candidate c = head;
        std::copy(tail.letters, tail.letters + tail.length, c.letters + head.length);
        c.length = static_cast<std::uint8_t>(head.length + tail.length);
        c.complete = tail.complete;
        c.score = clampScore(UnlistedScore - order++);
        offer(out, c);
    };
    for (std::size_t length = std::min(n - 1, walked); length >= 1 && out.count < out.capacity; --length) {
        Candidate words[Each];
        Results w{words, Each, 0};
        collect(m_levels, keys.first(length), true, w);
        Candidate starts[Each];
        Results a{starts, Each, 0};
        collect(m_levels, keys.first(length), false, a);
        if (w.count == 0 && a.count == 0) {
            continue;
        }
        Candidate endings[Each];
        Results e{endings, Each, 0};
        search(m_dict->endingRoot(), keys.subspan(length), true, e, rest);
        Candidate seconds[Each];
        Results s{seconds, Each, 0};
        search(m_dict->wordRoot(), keys.subspan(length), true, s, rest);
        for (std::size_t i = 0; i < w.count; ++i) {
            for (std::size_t k = 0; k < e.count; ++k) {
                if (harmonyFits(words[i], endings[k])) {
                    join(words[i], endings[k]);
                }
            }
        }
        for (std::size_t i = 0; i < w.count; ++i) {
            for (std::size_t k = 0; k < s.count; ++k) {
                join(words[i], seconds[k]);
            }
        }
        for (std::size_t i = 0; i < a.count; ++i) {
            for (std::size_t k = 0; k < e.count && !starts[i].complete; ++k) {
                if (harmonyFits(starts[i], endings[k])) {
                    join(starts[i], endings[k]);
                }
            }
        }
    }
}

std::size_t Predictor::lookup(std::span<const std::uint8_t> keys)
{
    m_count = 0;
    m_reach = 0;
    if (m_dict == nullptr || keys.empty() || keys.size() > MaxWord) {
        return 0;
    }
    Results out{m_results, MaxCandidates, 0};
    const std::size_t walked = walk(m_dict->wordRoot(), keys, m_levels);
    m_reach = walked;
    for (std::size_t u = 0; u < m_userCount; ++u) {
        std::size_t i = 0;
        while (i < keys.size() && i < m_user[u].length && m_dict->key(m_user[u].letters[i]) == keys[i]) {
            ++i;
        }
        m_reach = std::max(m_reach, i);
    }
    if (walked == keys.size()) {
        collect(m_levels, keys, false, out);
    }
    addUserWords(keys, out);
    const bool anyWhole = std::any_of(m_results, m_results + out.count, [](const Candidate &c) { return c.complete; });
    if (!anyWhole && keys.size() >= 2) {
        // Unlisted words go to a second list first.
        Candidate found[MaxCandidates];
        Results more{found, MaxCandidates, 0};
        addUnlisted(keys, walked, more);
        for (std::size_t i = 0; i < more.count; ++i) {
            offer(out, found[i]);
        }
    }
    m_count = out.count;
    return m_count;
}

bool Predictor::locate(const Candidate &c, std::uint32_t &node, std::uint8_t &index,
    Dictionary::Instruction &found) const
{
    node = m_dict->wordRoot();
    index = 0;
    found = {};
    for (std::size_t d = 0; d < c.length; ++d) {
        const int key = m_dict->key(c.letters[d]);
        Dictionary::Packet p{};
        if (node == Dictionary::NoNode || !m_dict->packet(node, key, p)) {
            return false;
        }
        std::uint32_t at = p.instructions;
        bool here = false;
        for (std::uint8_t i = 0; i < p.count && !here; ++i) {
            Dictionary::Instruction ins{};
            at = m_dict->instruction(at, key, ins);
            if (at == Dictionary::NoNode) {
                return false;
            }
            if (ins.parent == index && m_dict->keyLetter(key, ins.letter) == c.letters[d]) {
                index = i;
                found = ins;
                here = true;
            }
        }
        if (!here) {
            return false;
        }
        node = p.child;
    }
    return true;
}

bool Predictor::known(const Candidate &word) const
{
    std::uint32_t node = 0;
    std::uint8_t index = 0;
    Dictionary::Instruction found{};
    return m_dict != nullptr && word.length > 0 && locate(word, node, index, found) && found.word;
}

// Down from @p start, each time to the start of its likeliest longer word:
// the marked one, else the one that ranks first in its own list; until a
// word that no longer word below it beats.
bool Predictor::completion(const Candidate &start, Candidate &out) const
{
    std::uint32_t node = 0;
    std::uint8_t index = 0;
    Dictionary::Instruction from{};
    if (m_dict == nullptr || !locate(start, node, index, from)) {
        return false;
    }
    const bool marks = m_dict->marksBest();
    const bool better = !start.complete || (marks && from.deeper);
    out = start;
    while (out.length < MaxWord && node != Dictionary::NoNode) {
        Dictionary::Packet packets[9];
        const std::size_t n = m_dict->packets(node, packets);
        bool found = false;
        std::uint8_t rank = 0;
        Dictionary::Instruction chosen{};
        const Dictionary::Packet *in = nullptr;
        bool marked = false;
        for (std::size_t p = 0; p < n && !marked; ++p) {
            std::uint32_t at = packets[p].instructions;
            for (std::uint8_t i = 0; i < packets[p].count; ++i) {
                Dictionary::Instruction ins{};
                at = m_dict->instruction(at, packets[p].key, ins);
                if (at == Dictionary::NoNode) {
                    return false;
                }
                if (ins.parent != index || m_dict->keyLetter(packets[p].key, ins.letter) < 0) {
                    continue;
                }
                marked = marks && ins.best;
                if (marked || !found || i < rank) {
                    found = true;
                    rank = i;
                    chosen = ins;
                    in = &packets[p];
                }
                if (marked || !marks) {
                    break;
                }
            }
        }
        if (!found) {
            return false;
        }
        out.letters[out.length++] = static_cast<std::uint8_t>(m_dict->keyLetter(in->key, chosen.letter));
        index = rank;
        node = in->child;
        if (chosen.word && !(marks && chosen.deeper)) {
            out.complete = true;
            out.capital = chosen.capital;
            out.score = clampScore(start.score + (better ? 1 : -1));
            return true;
        }
    }
    return false;
}

void Predictor::learn(const Candidate &word)
{
    if (m_dict == nullptr || word.length == 0) {
        return;
    }
    const std::uint16_t h = wordHash(word);
    std::size_t at = 0;
    while (at < m_recentCount && m_recent[at] != h) {
        ++at;
    }
    if (at == m_recentCount && m_recentCount < RecentWords) {
        ++m_recentCount;
    }
    std::move_backward(m_recent, m_recent + std::min(at, RecentWords - 1), m_recent + std::min(at, RecentWords - 1) + 1);
    m_recent[0] = h;

    if (word.length < 2 || known(word)) {
        return;
    }
    std::size_t u = 0;
    while (u < m_userCount && !sameLetters(m_user[u], word)) {
        ++u;
    }
    if (u == m_userCount && m_userCount < UserWords) {
        ++m_userCount;
    }
    // Most recent first; the oldest falls off a full list.
    std::move_backward(m_user, m_user + std::min(u, UserWords - 1), m_user + std::min(u, UserWords - 1) + 1);
    m_user[0] = word;
    m_user[0].complete = true;
}

} // namespace dmm::services::predictive
