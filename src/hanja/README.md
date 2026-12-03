# Korean Hanja and symbol data

## Noun spans and homophone ranking

In Korean mode the conversion session uses the eojeol analysis from
`//ko_morph:model`. A Hanja-marked noun becomes selectable when its reading
has an exact dictionary entry. When the primary analysis has an unknown
prefix, a known noun before a recognized nominal suffix can still be used.
An unknown compound span can contribute multiple nouns when it has a unique
split into known Hanja nouns. Repeated
Hanja presses cycle the noun spans, the whole eojeol when available, and the
individual syllables. A span choice writes only the noun's UTF-16 range
through TSF, preserving the original runs outside the noun. An ambiguous
one-syllable noun such as `일` defaults to keeping Hangul in the syllable
list and when an ambiguous initial syllable would otherwise give a
whole-word numeral first. The noun dictionary uses the morphology annotations
and a reviewed seed list in `ko_morph/corpus/hanja_nouns.txt`.

The Hanja key uses an explicit selection or the Hangul word immediately
before the caret, including syllables the host has already committed.
The candidate window can anchor to the visible text-store view while
character layout is unavailable.

`context_examples.tsv` and `context_expansion.tsv` contain 1,154 original
CC0 sense-labelled sentences for 341 readings, with cues bracketed in the
sentence. The ranker reads up to three complete Hangul words on each side.
It scores surface matches and content lemmas from the Korean segmenter
on both the authored cue and the input word, requiring matching POS for a
pair of analyzed lemmas. A surface cue next to the target outweighs two
equally strong matches farther away on one side. When neither surface nor lemma scores
fire, two different words in the lexical groups from `context_topics.txt`
can jointly support a spelling. A weak margin leaves the candidates in
their inherited order. User dictionary entries retain their precedence.

The frequency prior applies in the absence of surface or lemma matches,
decisive topic evidence, and a history preference. It requires a count of at least ten and a
three-fold lead over an observed runner-up, or at least 50 observations
when there is only one attested sense. The NIKL survey provides the counts.
A separate set
of CC0 documents adds at most three observations per recorded NIKL sense.
The ranker uses these priors only in the surrounding-text path. Neighbor
words are used in memory for the conversion. Only the reading and selected
spelling are eligible for history. See [context_NOTICE](context_NOTICE) for
data provenance and [extract_nikl_frequency.py](extract_nikl_frequency.py) for
the reproducible extraction. Distributions that bundle the ranker data must
include the Hanja context notice.

TSF initializes the dictionary, conversion models, Windows grapheme data,
and an immutable history snapshot at activation. It refreshes history
when the profile watcher signals. Candidate keys use the watched snapshot
in memory. Explicit selections queue updates for the timer. The timer waits
for confirmed settings and retries failed saves in the original generation.
A history clear supersedes queued selections from older generations. A stale
profile watcher or a protection change revokes personalized candidates, including
candidate actions waiting for a TSF edit lock.

`//session:korean_session_test` evaluates exact byte boundaries and
top-1/top-3 accuracy on 143 held-out sentences in
`session/testdata/hanja_holdout.tsv`. The set includes 78 labelled senses,
20 sentences where Hangul should remain the default, and four expected
noninitial noun spans. A negative counts as correct only if there is no
noun span and the first candidate preserves Hangul, or there are no candidates.
The test checks that no labelled sentence activates an original adjacent
surface cue.
Both ranking arms use the same span analysis. The output includes
95% Wilson intervals, which describe this authored set at row level.
Examples for the same reading can be correlated.

`session/testdata/hanja_document_eval.tsv` fixes 323 sense-labelled sentences
from nine independently authored CC0 spacing files by file and line number.
The provenance test checks the source documents against the inputs of the
morphology model and CC0 frequency table. The evaluation reports dictionary
order, master's adjacent surface ranking, frequency alone, and combined ranking for
each sentence, plus top-3 and first-key span outcomes. Run the following
commands from `src` to reproduce the grouped report. A wrong promotion
is any change of the top candidate to an incorrect spelling.

After removing every source document that feeds the morphology model, no
remaining sentence matches a known surface cue. On this document-disjoint set
the combined ranking never changes the frequency top-1: both return 311/323
(96.3%), with a paired document bootstrap difference of +0.00 pp
(95% [0.00, 0.00] pp). Context therefore does not beat frequency alone here.
The adjacent and inflected cue paths are covered by the
`//session:korean_session_test` regression tests, not by this set.

```sh
bazelisk test --config release_build //session:korean_session_test
bazelisk test --config release_build //session:hanja_eval_provenance_test
python ../tools/ko/report_hanja_eval.py bazel-testlogs/session/korean_session_test/test.log
```

`//win32/tip:korean_tsf_test` measures the first and warm Hanja presses
using a live TSF test store and captured renderer commands. The timed key
path begins after activation has loaded those resources and ends after the
TSF edit and renderer dispatch. The two arms use the same Hanja reading,
dictionary, morphology model, and history policy.

Each benchmark records the first press after activation and 200 alternating
pairs of warm presses with and without surrounding text. The long-context
test verifies that TSF reads a complete 38-syllable unknown word next to
the target. Both tests measure through queued key handling and candidate
updates in the TSF fixture.

## Dictionary and symbol tables

The `//hanja:dictionary` C++ library reads the two binaries built by
`//hanja:data`. On Windows, follow the toolchain setup and PATH instructions in
the [build recipe](../../docs/build-windows-ko.md). Run these commands from
`src`.

```sh
bazelisk build --config release_build //hanja:data
bazelisk test --config release_build --test_output=all //hanja/...
bazelisk run --config release_build //hanja:dictionary_benchmark -- --benchmark_min_time=0.2s --benchmark_repetitions=3 --benchmark_report_aggregates_only=true
```

## Lookups

Call `Dictionary::Open` and `SymbolTable::Open` with byte views of the
generated files. Both validate the binary layout and UTF-8 in every key, value
and annotation. They return an empty optional on failure and can read directly
from a file mapping. Keep the backing bytes
alive and immutable while using the tables or any returned strings. Open and
validate the tables during initialization, outside the key event handler.

- `LookupExact("학교")` returns `學校`, then `學敎`. Every exact key
  preserves the candidate order in the pinned dictionary.
- `LookupPrefix("한국", limit)` returns matching dictionary keys in UTF-8
  order, including the exact key first and then longer keys such as
  `한국어`. The total number of results is bounded by `limit`.
- Pass `ReadingContext::kWordInitial` for a single-syllable lookup at a
  linguistic word onset. Whitespace or the start of a selection alone is
  insufficient. The generator applies §10–12 initial-consonant changes
  while preserving the final consonant. It appends eligible single-ideograph
  aliases missing under the new reading, such as `䋈` from `녀` under `여`.
  The dependent-noun readings `냥(兩)`, `년(年)`, `량(輛)` and
  `리(理, 里, 厘)` are excluded from alias generation, including the
  corresponding glyph variants in the source. Explicit rows such as `연:年`
  and `이:理` remain available. Whole-word and prefix lookup use the indexed
  keys, including `여자`, `녀자` and `남녀`. The multisyllable `냥쭝`
  is outside single-ideograph alias generation.
  [한글 맞춤법 §§10–12](https://www.korean.go.kr/kornorms/m/m_regltn.do)
- `LookupAnnotations("學")` returns the source reading `학` and label
  `배울 학`. A polyphonic character can have multiple reading/label pairs.
  The returned annotation is display text for the candidate UI.
- `SymbolTable::Lookup("ㅁ")` takes a compatibility jamo from a standalone
  consonant preedit. It preserves the pinned table's order, including
  `※`, `☆`, then `★`. All 18 consonant groups use the libhangul ordering
  documented in the project research. `ㅉ` has no group.

Pass NFC UTF-8 for reading keys. The caller owns normalization and mapping to
the original preedit or selection range. Payloads preserve the source Unicode
sequences, including compatibility ideographs and fullwidth symbols.

The converter owns span selection within an 어절. For `학교에서`, it
selects the `학교` span, calls `LookupExact("학교")`, then keeps
`에서` when applying `學校` to the original span. `LookupPrefix`
only completes longer dictionary keys from a supplied prefix.

## Data and attribution

The original annotations from BSD-3-Clause `hanja.txt` provide Korean
뜻·음. The compiler keeps them verbatim, including alternate labels and
empty entries. Unihan `kHangul` supplies readings and `kDefinition` gives
English glosses. Both are suitable for potential Unicode-licensed
supplements, while libhangul provides Korean labels in this release.
[Unihan field definitions](https://www.unicode.org/reports/tr38/#AlphabeticalListing)
and [Unicode license](https://www.unicode.org/license.txt)

The pinned dictionary has `兩` under `량` and `양`. The generator appends
the project-authored correspondence `냥 → 兩` to the existing `냥` candidates
for the unit reading attested in §10. The supplement carries no gloss.
[국립국어원 §10 explanation](https://www.korean.go.kr/front/onlineQna/onlineQnaView.do?mn_id=216&pageIndex=1&qna_seq=323001)

| Generated file | Bytes | Contents |
| --- | ---: | --- |
| `hanja.bin` | 7,828,164 | 303,496 candidates over 222,709 readings, 2,091 derived aliases over 43 readings, and 7,757 labels over 7,374 ideographs |
| `symbols.bin` | 4,984 | 988 symbols across 18 consonants |

See the [source manifest and distribution notice](../data/libhangul/README.md).
When bundling the generated tables in an installer, include the notice from
`//hanja:data`.

## Binary layout

`hanja.bin` starts with `MKH1` and two little-endian 32-bit offsets
to the alias and annotation tables. The primary reading table starts
immediately after that header. `symbols.bin` starts with `MKS1`
followed by a single table.

Each table starts with a little-endian 32-bit key count. The index has
one pair of 32-bit offsets per key, plus a final pair with the lengths of
the key and record pools. Offsets are relative to their respective pools.
The UTF-8 key pool and record pool follow the index. Records contain a
one-byte text length, a one-byte annotation length, and the corresponding
UTF-8 bytes. In the annotation table, the record text is the source reading.
A lookup binary-searches the keys and decodes only the records it returns.

The benchmark reports byte sizes and warm lookup time with the generated
tables in memory. `Hanja/Open` measures one-time validation of resident bytes.
File mapping, cold I/O and TSF candidate display are separate integration
measurements.
