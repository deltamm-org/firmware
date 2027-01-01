# Word lists for predictive text

`en.txt` (50000 words) and `fi.txt` (100000 words) list words with how
often they are used, most frequent first, one `word<TAB>count` per line.
Counts are per billion words; a capitalized word is usually written
with a capital. `tools/dictgen/dictgen.py` builds the predictive-text
dictionaries from them.

## Sources

- Web text, by Hugging Face, under
  [ODC-By 1.0](https://opendatacommons.org/licenses/by/1-0/), drawn from
  [Common Crawl](https://commoncrawl.org/terms-of-use): the first 300
  million words of
  - [FineWeb](https://huggingface.co/datasets/HuggingFaceFW/fineweb),
    file `sample/10BT/000_00000.parquet`, for English
  - [FineWeb-2](https://huggingface.co/datasets/HuggingFaceFW/fineweb-2),
    file `data/fin_Latn/train/000_00000.parquet`, for Finnish
- Tatoeba, the sentence exports `eng_sentences.tsv.bz2` and
  `fin_sentences.tsv.bz2` from
  [downloads.tatoeba.org](https://downloads.tatoeba.org/exports/per_language/),
  taken 2027-01-01. Sentences by the
  [Tatoeba](https://tatoeba.org) contributors, under
  [CC BY 2.0 FR](https://creativecommons.org/licenses/by/2.0/fr/);
  changed here: reduced to words and their counts.
- Radio terms, our own lists in `tools/dictgen/radio/`: words radio
  amateurs use that general text seldom has.

Only words and their counts are taken from these texts, never sentences.
The web text counts in full and Tatoeba at half weight
(`tools/dictgen/wordlist.py` says why).

## Licence

These lists are under
[ODC-By 1.0](https://opendatacommons.org/licenses/by/1-0/)
(`LICENSES/ODC-By-1.0.txt`), and so are the dictionaries built from them
and kept in a firmware image; the firmware's code stays under its own
licence. Menu > Tools > Credits names the sources on the radio; pass this
notice on with an image that has a dictionary:

> Contains information from FineWeb and FineWeb-2
> (https://huggingface.co/HuggingFaceFW), which are made available under
> the ODC Attribution License
> (https://opendatacommons.org/licenses/by/1-0/), and word counts from
> sentences by the Tatoeba contributors (https://tatoeba.org), CC BY 2.0
> FR (https://creativecommons.org/licenses/by/2.0/fr/).

## Rebuilding

`tools/dictgen/wordlist.py` makes the lists from the files above. It
needs `pyarrow`:

```sh
tools/dictgen/wordlist.py en third_party/words/en.txt --words 50000 \
    --web fineweb/000_00000.parquet --tatoeba eng_sentences.tsv.bz2 \
    --radio tools/dictgen/radio/en.txt
tools/dictgen/wordlist.py fi third_party/words/fi.txt --words 100000 \
    --web fineweb-2/000_00000.parquet --tatoeba fin_sentences.tsv.bz2 \
    --radio tools/dictgen/radio/fi.txt
```
