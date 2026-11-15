#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tommi Tauriainen
"""Builds a predictive-text dictionary for dmm::services::predictive.

Usage: dictgen.py <lang> <word list> <output.cpp> <function> [options]

<lang> is en or fi. The word list holds one word per line with its count:
"word<TAB>count", "word count", or "rank<TAB>word<TAB>count". Case
variants are merged; a
word written capitalized nine times in ten keeps a capital.

The output is a C++ source defining <function>(), which returns the
dictionary's bytes, in namespace dmm::services::dictionaries.

The dictionary is a tree indexed by keys, not letters. The node reached by
a key sequence lists the objects those keys can mean: every word and every
start of a word with that key sequence, most likely first. Frequencies are
not stored; the order is the ranking. A word ranks by its frequency class
(31 for the most frequent word, two less for each halving); the start of
longer words by the best of them less PrefixPenalty.

An object is stored as an instruction relative to the list one key up:
"take object i there and add the j-th letter of this key", with flags. As
instructions name no absolute letters, nodes deep in different words are
often equal, and equal nodes are stored once. --fold safe also merges
nodes that agree on every key both use: smaller, and a key sequence that
had objects keeps exactly those, but one that had none may get some that
are no words. Every field is Huffman coded.

Format, integers little-endian, bit fields most significant bit first:

  0   "DMPT", version (2), letter count L (up to 30), flags (bit 0:
      vowel harmony, bit 1: the way to longer words is marked), reserved
  8   word root, ending root (bit offsets into the node data; 0xFFFFFFFF
      = none), word count (u32), pointer width W in bits (u8), three
      reserved bytes
  24  L letters: code point (u16), key digit (u8)
  ..  for keys 0..9, the indices of their letters (4 bytes, 0xFF = none);
      the j-th of them is letter index j of an instruction
  ..  14 canonical Huffman codes (key mask, packet length, instruction
      token on keys 1..9, parent index, child, popular node), first where
      each is: its counts (u16), its symbols (u16, 0 = the symbols are 0,
      1, 2, ... in code order), its longest code length n (u8); then each:
      n with bit 7 set for symbols in code order, the number of codes of
      each length 1..n (u16 each), the symbols (u16 each) in code order
  ..  popular node count P (u16), P bit offsets of W bits each, padded
      to a byte
  ..  node data

A node is a key mask (bit k-1 set: key k has a packet), then for each of
its keys, lowest first, a packet: its length, then for each object an
instruction token and a parent index, then the child: 0 = none, 1 = the
node right after this one, 2 = a far pointer (W bits), 3..26 = a near
pointer of 1..24 bits (the distance from the end of the pointer), 27 = a
popular node (its index follows). An instruction token holds the letter
index in bits 0-1, word (bit 2) and capital (bit 3). With the way to
longer words marked, bit 4 marks the start of the parent's likeliest
longer word where it is not the one ranking first in its own list, and
bit 5 a word with a likelier longer word below it.

The ending tree holds word endings found to attach to many words of the
list, ordered by how many; it shares the format and the node data.
"""
import argparse
import collections
import heapq
import math
import sys
from pathlib import Path

KEYS = {}
for key, letters in {2: "abcäå", 3: "def", 4: "ghi", 5: "jkl", 6: "mnoö", 7: "pqrs", 8: "tuv", 9: "wxyz",
                     1: "'-"}.items():
    for ch in letters:
        KEYS[ch] = key

LANGS = {
    "en": {"letters": "abcdefghijklmnopqrstuvwxyz'-", "singles": {"a", "i"}, "harmony": False},
    "fi": {"letters": "abcdefghijklmnopqrstuvwxyzäö'-", "singles": set(), "harmony": True},
}

MaxClass = 31
MaxWordLength = 32
MaxObjects = 64
PrefixPenalty = 4
MaxCodeLength = 16
NoRoot = 0xFFFFFFFF
Version = 2
Codes = 14  # key mask, packet length, token for keys 1..9, parent, child, popular node
# Child codes: none, the node right after, a far pointer, near pointers
# of 1..MaxNear bits, popular nodes.
ChildNone, ChildFollows, ChildFar, ChildNear = 0, 1, 2, 3
MaxNear = 24
ChildPopular = ChildNear + MaxNear


def read_counts(path, lang):
    letters = set(LANGS[lang]["letters"])
    counts = collections.defaultdict(int)
    capitals = collections.defaultdict(int)
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            parts = line.rstrip("\n").split("\t")
            if len(parts) == 1:
                parts = parts[0].split()
            if len(parts) == 3:
                parts = parts[1:]
            if len(parts) != 2:
                continue
            word, count = parts
            try:
                count = int(count)
            except ValueError:
                continue
            low = word.lower()
            if not low or len(low) > MaxWordLength or any(ch not in letters for ch in low):
                continue
            if not low[0].isalpha() or not low[-1].isalpha() or "''" in low or "--" in low:
                continue
            if len(low) == 1 and low not in LANGS[lang]["singles"]:
                continue
            counts[low] += count
            if word[0].isupper():
                capitals[low] += count
    return counts, capitals


def frequency_class(count, top):
    return max(0, MaxClass - 2 * int(math.log2(top / count)))


def find_suffixes(words, min_stems, limit):
    """Endings that turn many listed words into other listed words."""
    stems = collections.defaultdict(int)
    for w in words:
        for k in range(1, min(8, len(w) - 2) + 1):
            if w[:-k] in words:
                stems[w[-k:]] += 1
    found = sorted(((n, e) for e, n in stems.items() if n >= min_stems), reverse=True)[:limit]
    return {e: n for n, e in found}


def keys_of(word):
    return "".join(str(KEYS[ch]) for ch in word)


class KeyTree:
    """Builds the key-indexed nodes of one word list into a shared pool.

    A node is a tuple of (key, packet, child) for its keys in order; a
    packet a tuple of instructions (letter, parent, word, capital); a
    child a node id or None.
    """

    def __init__(self, alphabet, pool, completion):
        self.alphabet = alphabet
        self.completion = completion
        self.key_letters = collections.defaultdict(list)
        for ch in alphabet:
            self.key_letters[KEYS[ch]].append(ch)
        self.pool = pool

    def build(self, entries):
        """Adds (word, class, capital) entries; returns (root id, objects
        by key sequence in order, the words dropped)."""
        cls = {w: c for w, c, _ in entries}
        cap = {w: bool(k) for w, _, k in entries}
        best = {}
        for w, c in cls.items():
            for i in range(1, len(w) + 1):
                if best.get(w[:i], -1) < c:
                    best[w[:i]] = c

        def score(p):
            s = best[p] - PrefixPenalty
            return max(s, cls[p]) if p in cls else s

        # Lists by key sequence, shortest first so each parent list is
        # known; an object needs its parent kept (at most MaxObjects each).
        by_keys = collections.defaultdict(list)
        for p in best:
            by_keys[keys_of(p)].append(p)
        lists = {"": [""]}
        for ks in sorted(by_keys, key=len):
            parent = lists.get(ks[:-1])
            if parent is None:
                continue
            index = {p: i for i, p in enumerate(parent)}
            letters = self.key_letters[int(ks[-1])]
            objs = [p for p in by_keys[ks] if p[:-1] in index]
            objs.sort(key=lambda p: (-score(p), index[p[:-1]], letters.index(p[-1])))
            if objs:
                lists[ks] = objs[:MaxObjects]
        kept = {p for objs in lists.values() for p in objs}
        dropped = [w for w in cls if w not in kept]

        # The child that leads to each object's best word, and the words
        # with a likelier longer word below them.
        best_child, deeper = {}, set()
        if self.completion:
            children = collections.defaultdict(list)
            for p in kept:
                if p:
                    children[p[:-1]].append(p)
            rank = {q: i for objs in lists.values() for i, q in enumerate(objs)}
            for p, kids in children.items():
                b = max(kids, key=lambda q: (best[q], -self.alphabet.index(q[-1])))
                # Only where the reader's own guess, the child that ranks
                # first in its list, is not the one.
                if b != min(kids, key=lambda q: (rank[q], KEYS[q[-1]])):
                    best_child[p] = b
                if p in cls and best[b] > cls[p]:
                    deeper.add(p)

        def node(ks):
            parent = {p: i for i, p in enumerate(lists[ks])}
            arcs = []
            for key in range(1, 10):
                cks = ks + str(key)
                if cks not in lists:
                    continue
                letters = self.key_letters[key]
                packet = tuple((letters.index(p[-1]), parent[p[:-1]], p in cls, cap.get(p, False),
                                best_child.get(p[:-1]) == p, p in deeper) for p in lists[cks])
                arcs.append((key, packet, node(cks)))
            return self.pool.add(tuple(arcs))

        sys.setrecursionlimit(max(1000, 8 * MaxWordLength))
        return node(""), lists, dropped


class Pool:
    """Nodes stored once: equal nodes are one. The "safe" fold also merges
    a new node into a stored one that agrees with it on every key both use,
    their children merged in turn; where only one of them goes on below a
    key, the merged node goes on there. A key sequence that had objects
    keeps exactly those; one that had none may get some."""

    def __init__(self, fold, window):
        self.fold = fold
        self.window = window
        self.nodes = []        # id -> dict key -> (packet, child)
        self.exact = {}        # node tuple -> id
        self.alias = {}        # merged id -> id
        self.by_packet = collections.defaultdict(list)

    def resolve(self, n):
        while n in self.alias:
            n = self.alias[n]
        return n

    def unify(self, a, b):
        """Merges stored nodes a and b and, in turn, their children, if all
        agree; returns whether they did. Tentative until all agree."""
        parent, view = {}, {}

        def find(n):
            n = self.resolve(n)
            while n in parent:
                n = self.resolve(parent[n])
            return n

        def node(n):
            if n not in view:
                view[n] = dict(self.nodes[n])
            return view[n]

        work = [(a, b)]
        while work:
            x, y = work.pop()
            if x is None or y is None:
                continue
            x, y = find(x), find(y)
            if x == y:
                continue
            nx, ny = node(x), node(y)
            for k, (p, c) in ny.items():
                if k not in nx:
                    nx[k] = (p, c)
                    continue
                q, d = nx[k]
                if p != q:
                    return False
                if c is not None and d is not None:
                    work.append((d, c))
                nx[k] = (q, d if d is not None else c)
            parent[y] = x
        for n, node_ in view.items():
            if n not in parent:
                self.nodes[n] = node_
                for k, (p, _) in node_.items():
                    self.by_packet[(k, p)].append(n)
        for y in parent:
            self.alias[y] = find(y)
        return True

    def add(self, arcs):
        if not arcs:
            return None
        arcs = tuple((k, p, self.resolve(c) if c is not None else None) for k, p, c in arcs)
        if arcs in self.exact:
            return self.resolve(self.exact[arcs])
        n = len(self.nodes)
        self.nodes.append({k: (p, c) for k, p, c in arcs})
        self.exact[arcs] = n
        if self.fold == "safe":
            tried = set()
            for k, p, _ in arcs:
                for r in reversed(self.by_packet.get((k, p), [])[-self.window:]):
                    r = self.resolve(r)
                    if r in tried or r == n:
                        continue
                    tried.add(r)
                    if self.unify(r, n):
                        return self.resolve(n)
        for k, p, _ in arcs:
            self.by_packet[(k, p)].append(n)
        return n

    def finish(self, roots):
        """The nodes reachable from roots, children resolved."""
        roots = [self.resolve(r) for r in roots]
        nodes, stack = {}, list(roots)
        while stack:
            n = stack.pop()
            if n in nodes:
                continue
            node = {k: (p, self.resolve(c) if c is not None else None) for k, (p, c) in self.nodes[n].items()}
            nodes[n] = node
            stack.extend(c for _, c in node.values() if c is not None)
        return nodes, roots


def token(instr):
    letter, _, word, capital, best, deeper = instr
    return letter | word << 2 | capital << 3 | best << 4 | deeper << 5


def mask(node):
    m = 0
    for k in node:
        m |= 1 << (k - 1)
    return m


def huffman_lengths(counts):
    """Code lengths (at most MaxCodeLength) for symbol -> count."""
    counts = {s: max(1, c) for s, c in counts.items()}
    if len(counts) == 1:
        return {s: 1 for s in counts}
    while True:
        heap = [(c, i, (s,)) for i, (s, c) in enumerate(sorted(counts.items()))]
        heapq.heapify(heap)
        lengths = collections.Counter()
        order = len(heap)
        while len(heap) > 1:
            a = heapq.heappop(heap)
            b = heapq.heappop(heap)
            for s in a[2] + b[2]:
                lengths[s] += 1
            heapq.heappush(heap, (a[0] + b[0], order, a[2] + b[2]))
            order += 1
        if max(lengths.values()) <= MaxCodeLength:
            return dict(lengths)
        counts = {s: (c + 1) // 2 for s, c in counts.items()}


class Code:
    """A canonical Huffman code. An identity code has the symbols 0..n-1,
    the most frequent first, and its table lists no symbols."""

    def __init__(self, counts, identity=False):
        self.identity = identity
        self.lengths = huffman_lengths(counts) if counts else {}
        if identity:
            assert sorted(counts) == list(range(len(counts)))
            self.lengths = dict(zip(sorted(counts, key=lambda s: -counts[s]), sorted(self.lengths.values())))
        self.order = sorted(self.lengths, key=lambda s: (self.lengths[s], s))
        self.codes = {}
        code, prev = 0, 0
        for s in self.order:
            code <<= self.lengths[s] - prev
            prev = self.lengths[s]
            self.codes[s] = code
            code += 1

    def table(self):
        n = max(self.lengths.values(), default=0)
        out = bytearray([n | (0x80 if self.identity else 0)])
        per = collections.Counter(self.lengths.values())
        for length in range(1, n + 1):
            out += per[length].to_bytes(2, "little")
        if not self.identity:
            for s in self.order:
                out += s.to_bytes(2, "little")
        return out

    def size(self, s):
        return self.lengths[s]

    def put(self, bits, s):
        bits.put(self.codes[s], self.lengths[s])


class Bits:
    def __init__(self):
        self.out = bytearray()
        self.n = 0

    def put(self, value, width):
        for i in range(width - 1, -1, -1):
            if self.n % 8 == 0:
                self.out.append(0)
            if (value >> i) & 1:
                self.out[-1] |= 0x80 >> (self.n % 8)
            self.n += 1


def layout(nodes, roots):
    """Depth-first order; each node may have one child right after it, by
    preference one no other node points to. A node's other children come
    soon after, for short pointers."""
    parents = collections.Counter(c for n in nodes.values() for _, c in n.values() if c is not None)
    placed, order, follow = set(), [], {}
    stack = list(reversed(roots))
    while stack:
        n = stack.pop()
        while n is not None and n not in placed:
            placed.add(n)
            order.append(n)
            kids = []
            for k in sorted(nodes[n]):
                c = nodes[n][k][1]
                if c is not None and c not in placed and c not in kids:
                    kids.append(c)
            if not kids:
                break
            kids.sort(key=lambda c: parents[c] > 1)
            follow[n] = kids[0]
            stack.extend(reversed(kids[1:]))
            n = kids[0]
    return order, follow


def serialize(nodes, roots):
    """Returns (codes, popular table, node data, offsets, far width)."""
    order, follow = layout(nodes, roots)
    masks, lengths, parents = (collections.Counter() for _ in range(3))
    tokens = {k: collections.Counter() for k in range(1, 10)}
    refs = collections.Counter()
    for n in order:
        masks[mask(nodes[n])] += 1
        for k in sorted(nodes[n]):
            packet, child = nodes[n][k]
            lengths[len(packet)] += 1
            for ins in packet:
                tokens[k][token(ins)] += 1
                parents[ins[1]] += 1
            if child is not None and follow.get(n) != child:
                refs[child] += 1
    mask_code, length_code, parent_code = (Code(c) for c in (masks, lengths, parents))
    token_codes = {k: Code(c) for k, c in tokens.items()}
    # Each node's arcs with the bits before each child field.
    arcs = {}
    for n in order:
        bits = mask_code.size(mask(nodes[n]))
        row = []
        for k in sorted(nodes[n]):
            packet, child = nodes[n][k]
            bits += length_code.size(len(packet))
            bits += sum(token_codes[k].size(token(i)) + parent_code.size(i[1]) for i in packet)
            row.append((k, child, bits))
            bits = 0
        arcs[n] = (row, bits)

    def place(popular, far_width):
        """Picks each child's code; a near pointer holds the distance from
        the end of its own field. Returns (choices, child code, popular
        code, offsets, total bits)."""
        slot = {c: i for i, c in enumerate(popular)}
        popular_code = Code({i: refs[c] for i, c in enumerate(popular)}, identity=True)

        def size(code, s, extra):
            if s >= ChildPopular:
                return code.size(ChildPopular) + popular_code.size(s - ChildPopular)
            return code.size(s) + extra

        choice = {}
        for n in order:
            for k, child, _ in arcs[n][0]:
                if child is None:
                    choice[n, k] = (ChildNone, 0)
                elif follow.get(n) == child:
                    choice[n, k] = (ChildFollows, 0)
                elif child in slot:
                    choice[n, k] = (ChildPopular + slot[child], 0)
                else:
                    choice[n, k] = (ChildFar, far_width)
        code = None
        for rounds in range(64):
            counts = collections.Counter(min(s, ChildPopular) for s, _ in choice.values())
            if rounds < 4:
                for s in [ChildFar] + [ChildNear + i for i in range(MaxNear)]:
                    counts[s] += 1
                code = Code(counts)
            offsets, ends, at = {}, {}, 0
            for n in order:
                offsets[n] = at
                for k, child, before in arcs[n][0]:
                    s, extra = choice[n, k]
                    at += before + size(code, s, extra)
                    ends[n, k] = at
            changed = False
            for (n, k), (s, extra) in choice.items():
                if s != ChildFar and not ChildNear <= s < ChildNear + MaxNear:
                    continue
                child = nodes[n][k][1]
                d = offsets[child] - ends[n, k]
                width = max(1, d.bit_length())
                fits = d >= 0 and width <= MaxNear
                near = (ChildNear + width - 1, width)
                if rounds < 4:
                    pick = near if fits and code.size(near[0]) + width < code.size(ChildFar) + far_width else (
                        ChildFar, far_width)
                elif s == ChildFar:
                    continue
                elif fits and width <= extra:
                    continue
                else:
                    pick = near if fits else (ChildFar, far_width)
                if pick != (s, extra):
                    choice[n, k] = pick
                    changed = True
            if rounds >= 4 and not changed:
                return choice, code, popular_code, offsets, at
        sys.exit("pointers did not settle")

    ranked = [c for c, k in refs.most_common() if k >= 2]
    best = None
    for m in (0, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096):
        popular = ranked[:m]
        far_width = 16
        while True:
            choice, child_code, popular_code, offsets, total = place(popular, far_width)
            if total <= 1 << far_width:
                break
            far_width = (total - 1).bit_length()
        size = total + far_width * len(popular)
        if best is None or size < best[0]:
            best = (size, popular, far_width, choice, child_code, popular_code, offsets, total)
        if m > len(ranked):
            break
    _, popular, far_width, choice, child_code, popular_code, offsets, total = best
    if total >= 1 << 24:
        sys.exit(f"dictionary too large: {total} bits")

    bits = Bits()
    for n in order:
        assert bits.n == offsets[n]
        mask_code.put(bits, mask(nodes[n]))
        for k in sorted(nodes[n]):
            packet, child = nodes[n][k]
            length_code.put(bits, len(packet))
            for ins in packet:
                token_codes[k].put(bits, token(ins))
                parent_code.put(bits, ins[1])
            s, extra = choice[n, k]
            child_code.put(bits, min(s, ChildPopular))
            if s >= ChildPopular:
                popular_code.put(bits, s - ChildPopular)
            elif s == ChildFar:
                bits.put(offsets[child], far_width)
            elif ChildNear <= s < ChildNear + MaxNear:
                bits.put(offsets[child] - (bits.n + extra), extra)
        if n in follow:
            assert offsets[follow[n]] == bits.n
    codes = [mask_code, length_code] + [token_codes[k] for k in range(1, 10)] + [parent_code, child_code, popular_code]
    table = Bits()
    for c in popular:
        table.put(offsets[c], far_width)
    pop = bytearray(len(popular).to_bytes(2, "little")) + table.out
    return codes, pop, bytes(bits.out), offsets, far_width


class Reader:
    """A reference decoder for the format, used by --check."""

    def __init__(self, blob):
        self.blob = blob
        letters = blob[5]
        at = 24 + 3 * letters
        self.key_letters = collections.defaultdict(list)
        for i in range(letters):
            self.key_letters[blob[26 + 3 * i]].append(chr(int.from_bytes(blob[24 + 3 * i:26 + 3 * i], "little")))
        at += 4 * 10 + 5 * Codes
        self.codes = []
        for _ in range(Codes):
            n, identity = blob[at] & 0x7F, blob[at] & 0x80
            per = [int.from_bytes(blob[at + 1 + 2 * i:at + 3 + 2 * i], "little") for i in range(n)]
            at += 1 + 2 * n
            total = sum(per)
            if identity:
                symbols = list(range(total))
            else:
                symbols = [int.from_bytes(blob[at + 2 * i:at + 2 + 2 * i], "little") for i in range(total)]
                at += 2 * total
            self.codes.append((per, symbols))
        self.far = blob[20]
        count = int.from_bytes(blob[at:at + 2], "little")
        self.data = at + 2
        self.popular = [self.read(i * self.far, self.far)[0] for i in range(count)]
        self.data = at + 2 + (count * self.far + 7) // 8

    def bit(self, pos):
        return (self.blob[self.data + (pos >> 3)] >> (7 - (pos & 7))) & 1

    def read(self, pos, width):
        v = 0
        for i in range(width):
            v = v << 1 | self.bit(pos + i)
        return v, pos + width

    def decode(self, which, pos):
        per, symbols = self.codes[which]
        code = first = index = 0
        for count in per:
            code |= self.bit(pos)
            pos += 1
            if code - first < count:
                return symbols[index + code - first], pos
            index += count
            first = (first + count) << 1
            code <<= 1
        raise ValueError("bad code")

    def node(self, pos):
        """{key: (instructions, child position or None)}, end position."""
        m, pos = self.decode(0, pos)
        arcs, follows = {}, []
        for key in range(1, 10):
            if not m & (1 << (key - 1)):
                continue
            n, pos = self.decode(1, pos)
            ins = []
            for _ in range(n):
                t, pos = self.decode(1 + key, pos)
                p, pos = self.decode(11, pos)
                ins.append((t & 3, p, bool(t & 4), bool(t & 8), bool(t & 16), bool(t & 32)))
            c, pos = self.decode(12, pos)
            child = None
            if c == ChildFollows:
                follows.append(key)
            elif c == ChildFar:
                child, pos = self.read(pos, self.far)
            elif ChildNear <= c < ChildPopular:
                d, pos = self.read(pos, c - ChildNear + 1)
                child = pos + d
            elif c == ChildPopular:
                i, pos = self.decode(13, pos)
                child = self.popular[i]
            arcs[key] = (ins, child)
        for key in follows:
            arcs[key] = (arcs[key][0], pos)
        return arcs, pos

    def lookup(self, root, keys):
        """The objects for keys as (letters or None, instruction)."""
        objs = [""]
        pos = root
        found = []
        for key in keys:
            if pos is None:
                return []
            arcs, _ = self.node(pos)
            if key not in arcs:
                return []
            ins, pos = arcs[key]
            letters = self.key_letters[key]
            objs = [objs[i[1]] + letters[i[0]] if i[1] < len(objs) and objs[i[1]] is not None
                    and i[0] < len(letters) else None for i in ins]
            found = ins
        return list(zip(objs, found))


def check(blob, root, lists, entries):
    reader = Reader(blob)
    words = {w: cap for w, _, cap in entries}
    for ks, objs in lists.items():
        if not ks:
            continue
        got = reader.lookup(root, [int(k) for k in ks])
        if [o for o, _ in got] != objs:
            sys.exit(f"check failed at keys {ks}: {[o for o, _ in got]} != {objs}")
        for o, ins in got:
            if ins[2] != (o in words) or (o in words and ins[3] != words[o]):
                sys.exit(f"check failed: the flags of {o}")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("lang", choices=sorted(LANGS))
    p.add_argument("wordlist")
    p.add_argument("output")
    p.add_argument("function")
    p.add_argument("--max-words", type=int, default=40000)
    p.add_argument("--min-count", type=int, default=3)
    p.add_argument("--suffixes", type=int, default=800, help="most suffixes kept (0 = no ending tree)")
    p.add_argument("--min-stems", type=int, default=6, help="words an ending must attach to")
    p.add_argument("--fold", choices=("exact", "safe"), default="exact",
                   help="safe: smaller, but key sequences without words may get some")
    p.add_argument("--window", type=int, default=64, help="nodes tried for each merge (--fold safe)")
    p.add_argument("--no-completion", dest="completion", action="store_false",
                   help="leave out the flags that lead to the likeliest longer word")
    p.add_argument("--stats", action="store_true")
    p.add_argument("--check", action="store_true", help="decode the result and compare")
    a = p.parse_args()

    lang = LANGS[a.lang]
    alphabet = lang["letters"]
    if len(alphabet) > 30:
        sys.exit("more than 30 letters")
    counts, capitals = read_counts(a.wordlist, a.lang)
    ranked = sorted(((c, w) for w, c in counts.items() if c >= a.min_count), key=lambda x: (-x[0], x[1]))[:a.max_words]
    if not ranked:
        sys.exit("no words")
    top = ranked[0][0]
    entries = [(w, frequency_class(c, top), capitals[w] * 10 >= c * 9) for c, w in ranked]

    pool = Pool(a.fold, a.window)
    tree = KeyTree(alphabet, pool, a.completion)
    word_root, word_lists, dropped = tree.build(entries)
    ending_root, ending_lists, ending_entries = None, {}, []
    if a.suffixes > 0:
        suffixes = find_suffixes({w for _, w in ranked}, a.min_stems, a.suffixes)
        if suffixes:
            stem_top = max(suffixes.values())
            ending_entries = [(e, frequency_class(n, stem_top), False) for e, n in suffixes.items()]
            ending_root, ending_lists, _ = tree.build(ending_entries)
    nodes, roots = pool.finish([r for r in (word_root, ending_root) if r is not None])
    word_root = pool.resolve(word_root) if word_root is not None else None
    ending_root = pool.resolve(ending_root) if ending_root is not None else None
    codes, popular, data, offsets, far_width = serialize(nodes, roots)

    blob = bytearray(b"DMPT")
    blob += bytes([Version, len(alphabet), (1 if lang["harmony"] else 0) | (2 if a.completion else 0), 0])
    blob += (offsets[word_root] if word_root is not None else NoRoot).to_bytes(4, "little")
    blob += (offsets[ending_root] if ending_root is not None else NoRoot).to_bytes(4, "little")
    blob += len(entries).to_bytes(4, "little")
    blob += bytes([far_width, 0, 0, 0])
    for ch in alphabet:
        blob += ord(ch).to_bytes(2, "little") + bytes([KEYS[ch]])
    for key in range(10):
        row = [i for i, ch in enumerate(alphabet) if KEYS[ch] == key]
        blob += bytes(row + [0xFF] * (4 - len(row)))
    tables = bytearray()
    index = bytearray()
    at = len(blob) + 5 * len(codes)
    for code in codes:
        table = code.table()
        n = table[0] & 0x7F
        index += (at + 1).to_bytes(2, "little")
        index += (0 if code.identity else at + 1 + 2 * n).to_bytes(2, "little")
        index.append(n)
        tables += table
        at += len(table)
    if at >= 1 << 16:
        sys.exit("code tables too large")
    blob += index + tables + popular + data

    if a.check:
        if word_root is not None:
            check(blob, offsets[word_root], word_lists, entries)
        if ending_root is not None:
            check(blob, offsets[ending_root], ending_lists, ending_entries)

    if a.stats:
        instructions = sum(len(pk) for n in nodes.values() for pk, _ in n.values())
        print(f"{a.lang}: {len(entries)} words ({len(dropped)} dropped), {len(ending_entries)} endings, "
              f"{len(nodes)} nodes, {instructions} instructions, {int.from_bytes(popular[:2], 'little')} popular, "
              f"far {far_width} bits, {len(blob)} bytes, {len(blob) / len(entries):.2f} bytes/word", file=sys.stderr)

    lines = [
        "// Generated by tools/dictgen/dictgen.py; do not edit.",
        f"// {a.lang}: {len(entries)} words from {Path(a.wordlist).name}, {len(blob)} bytes.",
        "",
        "#include <cstdint>",
        "#include <span>",
        "",
        "namespace dmm::services::dictionaries {",
        "",
        f"std::span<const std::uint8_t> {a.function}();",
        "",
        "namespace {",
        f"alignas(4) const std::uint8_t Data[{len(blob)}] = {{",
    ]
    for i in range(0, len(blob), 24):
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in blob[i:i + 24]) + ",")
    lines += [
        "};",
        "} // namespace",
        "",
        f"std::span<const std::uint8_t> {a.function}()",
        "{",
        "    return Data;",
        "}",
        "",
        "} // namespace dmm::services::dictionaries",
        "",
    ]
    Path(a.output).write_text("\n".join(lines), encoding="utf-8")


if __name__ == "__main__":
    main()
