# Text input and predictive text

Text is written on the keypad the way it was on classic mobile phones:
one press per letter while a dictionary predicts the word, or repeated
presses stepping through a key's letters. English and Finnish can be
written; a build has the English dictionary unless others are chosen.
Menu > Tools > Text input opens a test screen until a feature needs
text; the console command `text` opens it too.

## Keys

| Key | Does |
| --- | --- |
| 2-9 | With prediction: one press per letter, the word shown is the likeliest for the keys so far. Without: repeated presses step through the key's letters, then its digit; a pause of 1 s or another key takes the letter |
| * | The next word for the same keys; after the last, spell the word letter by letter. Outside a word, or held: the symbol table; there * and # write themselves |
| 0 | Ends the word with a space |
| 1 | Punctuation, stepped with more presses or *. Inside a word it is an apostrophe or hyphen when a word goes on with one |
| A digit held | Writes the digit |
| # | Abc (a capital at the start of a sentence), abc, ABC |
| # twice quickly | Prediction on or off |
| # held | Numbers, and back |
| Exit | Deletes; held, goes on, after eight letters by whole words; on empty text, leaves |
| Up, Down, knob | Move the cursor |
| Down | While a dimmed ending shows after the word: takes the longer word |
| Menu | Accepts the text and leaves; the test screen keeps the text for the next time. While spelling: keeps the word |
| P1 | Options: prediction, language and clear text |

The screen's title row shows the case (Abc, abc, ABC, 123, Spell) and the
language, inverted while its dictionary predicts. The word being written
is underlined; amber with a question mark when no known word fits, which
* then offers to spell. A word spelled this way is kept as the user's
own, as is any whole word written that the dictionary lacks; recently
written words rank higher. Both are kept until power-off.

## How prediction works

The dictionary is a tree indexed by keys, not by letters. The node a key
sequence leads to lists what those keys can mean: every word and every
start of a longer word with those keys, the likeliest first. A lookup
follows one path down the tree, a node per key, without searching. A
whole word ranks by its frequency, a start of longer words by the best of
them less a margin; a start of a word thus shows while a likely longer
word is being typed, with the rest of that word dimmed after it.

No frequencies are stored: the order of a list is its ranking. Each entry
is stored relative to the list one key up: "the entry there with this
letter of the key added". Such entries name no absolute letters, so the
nodes for the ends of many different words are the same and are stored
once; this suits Finnish inflection. Every field is Huffman coded, the
letter field for each key apart. A word whose likeliest longer word is
not the one its list order points to carries a mark.

Where no listed word fits, the predictor suggests words made from what
the dictionary knows; in Finnish they follow vowel harmony.

`tools/dictgen/dictgen.py` describes the format. Its `--fold safe` option
also merges nodes that agree on every key both use. That makes
dictionaries about 15 % smaller, and the words a key sequence had stay as
they were, but key sequences that had no word may get made-up ones. Those
hide other suggestions and many longer-word hints, so it is not used by
default.

A lookup uses no heap; the editor with its predictor needs about 1.3 KB
of RAM.

## Dictionaries

`DMM_DICTIONARIES` chooses at configure time which languages get a
dictionary: `en` (the default), `fi`, both (`en,fi`) or none (an empty
value). A language without one keeps its letters and is written with
multi-tap only; the options show its prediction as "N/A". Only the
flash used changes with the choice:

```sh
cmake --preset fw-d878uv2-release ... -DDMM_DICTIONARIES=fi
```

| Dictionaries | Flash used, release build without the 2 KB baseband boot program |
| --- | --- |
| none | 237 KB |
| English | 290 KB |
| Finnish | 317 KB |
| both | 370 KB |

CI builds and tests every choice.

The dictionaries are built at configure time from the word lists in
`third_party/words`: words with their counts, from web text and Tatoeba
sentences, with terms radio amateurs use added. They are under
ODC-By 1.0, and so are the dictionaries in a firmware image. Their
`README.md` names the sources, the notice to pass on with an image, and
how `tools/dictgen/wordlist.py` makes the lists again.

Other lists can be given, one word per line (`word<TAB>count`,
`word count`, or `rank<TAB>word<TAB>count`); check their licence before
sharing a firmware image:

```sh
cmake --preset fw-d878uv2-release ... \
    -DDMM_WORDS_EN=/path/to/english-words.txt \
    -DDMM_WORDS_FI=/path/to/finnish-words.txt
```

`DMM_DICTIONARY_WORDS_EN` and `DMM_DICTIONARY_WORDS_FI` set how many of
the most frequent words are kept (20000 and 30000), and
`DMM_DICTIONARY_OPTIONS_EN` and `DMM_DICTIONARY_OPTIONS_FI` pass further
options to `tools/dictgen/dictgen.py`.

Measured on news articles (Wikinews) and two public sentence collections
(UD English-EWT and part of UD Finnish-TDT), none of them a source of the
word lists; the mean of the two texts of a language. Every word is typed
the shortest way: the candidate list, Down for a longer word, or its keys
and then spelling.

| Language | Words | Size | First choice | In the list | Keys per character |
| --- | --- | --- | --- | --- | --- |
| English | 10000 | 28 KB | 89 % | 95 % | 1.08 |
| English | 20000 | 53 KB | 91 % | 97 % | 1.00 |
| English | 40000 | 106 KB | 93 % | 98 % | 0.96 |
| Finnish | 20000 | 54 KB | 77 % | 84 % | 1.47 |
| Finnish | 30000 | 80 KB | 81 % | 87 % | 1.35 |
| Finnish | 40000 | 105 KB | 83 % | 89 % | 1.29 |
| Finnish | 60000 | 157 KB | 85 % | 92 % | 1.20 |

Words with digits or with letters outside the language's alphabet are left
out of the measurement (about 1 %).

For the least flash: English with 10000 words and
`--fold safe --min-stems 3 --suffixes 1500` (23 KB, 89 % first choice,
1.15 keys per character, but fewer hints of longer words), or Finnish
with 20000 words (54 KB, 77 % first choice).
