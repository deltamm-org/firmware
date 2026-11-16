#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tommi Tauriainen
"""Builds a word list with counts for dictgen.py from openly licensed text.

Usage: wordlist.py <lang> <output> --web <file.parquet>...
       --tatoeba <sentences.tsv[.bz2]> [--web-words N] [--words N]
       [--radio <words.txt>]

<lang> is en or fi. Web text comes from the Parquet files of FineWeb (en)
or FineWeb-2 (fi) (the "text" and "url" columns; needs pyarrow), Tatoeba
sentences from its per-language export ("id<TAB>lang<TAB>text"). Only the
first --web-words words of the web text are counted, and pages on wiki
sites are skipped, as their text is mostly under share-alike licences.

Each source's counts are scaled to a billion words and added: the web
text at full weight, Tatoeba at half, as its everyday speech is a much
smaller sample. Tatoeba's stand-in names (Tom, Mary, Mari and their
forms) are left to the web text's counts, as Tatoeba uses them in a large
share of its sentences.

--radio names a list of words, one per line, that radio amateurs use and
general text seldom does (radio/<lang>.txt). Each counts at least as
often as the word at rank RadioRank, so a dictionary of that many words
or more has all of them; words that are more common keep their counts.

Case variants are merged as dictgen.py merges them and words it would
leave out are dropped, so the first N lines are exactly the N words it
ranks first; a word is written capitalized when dictgen.py would keep the
capital. Output: "word<TAB>count", most frequent first.
"""
import argparse
import bz2
import collections
import importlib.util
import pathlib
import re
import sys
import urllib.parse

WORD = re.compile(r"[^\W\d_]+(?:['’\-][^\W\d_]+)*")
TatoebaWeight = 0.5
RadioRank = 10_000
StandIns = ("Tom", "Mary", "Mari")
PruneWords = 20_000_000


def load_dictgen():
    sys.dont_write_bytecode = True
    path = pathlib.Path(__file__).with_name("dictgen.py")
    spec = importlib.util.spec_from_file_location("dictgen", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def count_text(text, counts):
    """Adds the words of @p text to @p counts; returns how many."""
    words = WORD.findall(text)
    for w in words:
        counts[w.replace("’", "'")] += 1
    return len(words)


def is_wiki(url):
    return "wiki" in (urllib.parse.urlsplit(url).hostname or "")


def web(paths, limit):
    """Counts the words of the "text" column, stopping after @p limit."""
    import pyarrow.parquet as pq

    counts = collections.Counter()
    seen = 0
    prune = PruneWords
    for path in paths:
        for batch in pq.ParquetFile(path).iter_batches(batch_size=2000, columns=["text", "url"]):
            for row in batch.to_pylist():
                if not is_wiki(row["url"]):
                    seen += count_text(row["text"], counts)
            if seen >= limit:
                return counts
            # Words seen once so far are far too rare for the lists; dropping
            # them keeps the memory in bounds.
            if seen >= prune:
                prune += PruneWords
                for w in [w for w, c in counts.items() if c < 2]:
                    del counts[w]
    return counts


def tatoeba(path):
    counts = collections.Counter()
    opener = bz2.open if path.endswith(".bz2") else open
    with opener(path, "rt", encoding="utf-8") as f:
        for line in f:
            parts = line.rstrip("\n").split("\t")
            if len(parts) >= 3:
                count_text(parts[2], counts)
    for w in list(counts):
        if w[:1].isupper() and w.startswith(StandIns) and len(w) <= 10:
            del counts[w]
    return counts


def main():
    p = argparse.ArgumentParser()
    p.add_argument("lang", choices=("en", "fi"))
    p.add_argument("output")
    p.add_argument("--web", nargs="+", required=True)
    p.add_argument("--tatoeba", required=True)
    p.add_argument("--web-words", type=int, default=300_000_000)
    p.add_argument("--radio")
    p.add_argument("--words", type=int, default=100000)
    a = p.parse_args()

    dictgen = load_dictgen()
    lang = dictgen.LANGS[a.lang]
    letters = set(lang["letters"])

    def accepted(low):
        # As dictgen.read_counts() takes words.
        if not low or len(low) > dictgen.MaxWordLength or any(ch not in letters for ch in low):
            return False
        if not low[0].isalpha() or not low[-1].isalpha() or "''" in low or "--" in low:
            return False
        return len(low) > 1 or low in lang["singles"]

    # Case variants merged, per billion words; one source at a time, as
    # each source's own counts take much memory. Words seen once in a
    # source are left out of it.
    total = collections.defaultdict(float)
    capital = collections.defaultdict(float)
    sources = [(lambda: web(a.web, a.web_words), 1.0), (lambda: tatoeba(a.tatoeba), TatoebaWeight)]
    for count, weight in sources:
        counts = count()
        scale = weight * 1e9 / sum(counts.values())
        for word, c in counts.items():
            low = word.lower()
            if c < 2 or not accepted(low):
                continue
            total[low] += c * scale
            if word[0].isupper():
                capital[low] += c * scale
        del counts

    if a.radio:
        with open(a.radio, encoding="utf-8") as f:
            radio = {line.strip() for line in f} - {""}
        unusable = sorted(w for w in radio if not accepted(w))
        if unusable:
            sys.exit(f"{a.radio}: cannot be written: {' '.join(unusable)}")
        ranked = sorted(total.values(), reverse=True)
        # Room is left for the radio words themselves.
        least = ranked[min(max(RadioRank - len(radio), 0), len(ranked) - 1)]
        for w in radio:
            total[w] = max(total[w], least)

    rows = []
    for low, c in total.items():
        n = round(c)
        if n < 3:
            continue
        # The same rule as dictgen.py's, on the counts it will read.
        caps = round(capital[low])
        rows.append((n, low[0].upper() + low[1:] if caps * 10 >= n * 9 else low))
    rows.sort(key=lambda r: (-r[0], r[1].lower()))
    with open(a.output, "w", encoding="utf-8") as f:
        for n, w in rows[: a.words]:
            f.write(f"{w}\t{n}\n")


if __name__ == "__main__":
    main()
