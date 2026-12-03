# Korean keystroke typo correction

`//ko_typo:corrector` proposes replacements for one active 어절. Construct a
`Corrector` once per compiled keymap/automaton and set of user options, with a
shared `Vocabulary` loaded from `//ko_typo:data`. Select ANSI (default),
JIS, or ISO physical geometry independently of the Hangul keymap. On JIS
and ISO, `Backslash` is beside `Quote`. [W3C UI Events code values](https://www.w3.org/TR/2025/REC-uievents-code-20250422/#keyboard-japanese)

Pass the whole active 어절's effective writing-key history, including earlier
composed syllables. The host owns the word boundary and history. Resolve
Backspace before submitting the history and start a new history at controls
and mode changes. Exclude words containing visible digits or letters outside
Hangul on the host. The replay also rejects such text when it can identify
it from the keymap or US fallback legend. When a writing key lacks a known
fallback value, replay records an opaque marker so an edit can remove or
replace it. The marker carries no information about the host's actual text.

The search covers one substitution between adjacent physical keys on the same
modifier layer, one insertion of a Hangul-producing key, one deletion, one
adjacent transposition, or one Shift toggle. It replays each sequence through
the caller's Hangul layout and automaton, reusing the composition state before
the edit. A candidate must exactly match a modern Hangul word in the
vocabulary, and equivalent results keep the lowest edit cost. The score is
`log2(frequency) - edit_cost / 4`. The penalties in
quarter bits are 4 for substitution, 6 for insertion, 5 for deletion, 4 for
transposition and 3 for Shift. A known original with a count of five or more
always yields no proposals. For originals composed solely of modern Hangul
syllables, a candidate's score must reach
`log2(max(original_frequency, 1)) + original_margin_bits`. Set
`CorrectorOptions::original_margin_bits` to tune the protection. The default
is 2.25 bits.

For ANSI 두벌식, the touch-typing model adjusts the ranking of eligible
candidates. It favors same-finger substitutions, across-hand transpositions
and restoring Shift on tense consonants. The margin still uses the flat
penalties above. By default the ranking uses this model. Set
`CorrectorOptions::use_touch_typing_costs` to false for flat ranking.
When bindings and combination rules have constant conditions, search also
elides equivalent Shift toggles and redundant shifted insertions.

The API allows up to 32 strokes and retains at most eight candidates during
search. Each replay is capped at 96 bytes of UTF-8. A layout with any larger
text binding is rejected during corrector construction, before the composer
can copy that payload. The cooperative 2 ms steady-clock budget reserves
50 µs for cleanup. The deadline is checked during replay, while ranking,
and before returning. `Search` exposes a
timeout flag and returns an empty list on expiry. `Suggest` returns the list
alone. These deadlines cover the search itself. Thread scheduling and host
queue delays can add wall-clock time.

## Data and evaluation

The vocabulary uses the project's authored CC0 corpus across 34 domains. The
generated vocabulary carries the corpus notice as TSV comments. Each domain's
lines are NFC-normalized. A line is held out when the first four bytes of its
SHA-256 digest interpreted as a big-endian integer are divisible by 10.
Frequencies come from the remaining lines. The vocabulary contains only
modern Hangul 어절, with punctuation stripped at token edges.

The evaluator encodes each held-out token for the 두벌식, 세벌식 390, and
세벌식 최종 built-ins on ANSI geometry and checks the encoding by replay. It
times clean input and a synthetic typo for each token that round-trips. The
seeded sampler draws
substitution, insertion, deletion, transposition and Shift at weights
35/20/20/15/10 before retries. Insertions repeat a key or hit a neighbor, and
substitutions use adjacent physical keys. The sampler retries errors that
leave the composed text unchanged or cannot be replayed, so realized rates
vary by layout. Timing covers only `Search`, after warmup. It also measures
100 requests per layout with a 32-stroke repeated-syllable input.

This legacy benchmark uses flat edit costs to match the ranking policy of
the checked-in results. The current search skips equivalent Shift edits,
so timing and deadline-related results can differ from that snapshot.

From `src`, with Anaconda removed from PATH on Windows:

```sh
bazelisk test //ko_typo:corrector_test //hangul:all --config=release_build
bazelisk run //ko_typo:evaluate --config=release_build | sed -n '/^layout,/,$p' > typo_metrics.csv
```

The CSV reports pooled results at 0, 1, 2.25 and 3 bits, plus each domain
and synthetic error class at the default.
Top-1 precision is correct first proposals divided by queries that showed
proposals on synthetic typos. Candidate precision divides correct results by
all proposed candidates. Top-1 and top-3 recall use all generated typos,
including those whose intended word is out of vocabulary. The clean
false-proposal rate counts every clean query with any proposal. The recall
denominator includes timeouts and synthetic typos containing digits or Latin
letters, which are excluded from correction.

## Results

Windows x64 release build on an Intel Core Ultra 7 265KF. The vocabulary
contains 17,617 entries and occupies 229,415 bytes with its CC0 notice. The
line split held out 398 of 4,090 lines. For each layout, all 5,225 held-out
tokens round-tripped, 3,963 tokens were in vocabulary, and each token
produced one synthetic error.

| Layout | Margin (bits) | Top-1 precision | Top-1 recall | Top-3 recall | Clean false proposals |
| --- | ---: | ---: | ---: | ---: | ---: |
| 두벌식 | 0 | 89.88% | 60.82% | 65.13% | 6.81% |
| 두벌식 | 1 | 89.63% | 55.58% | 59.35% | 3.96% |
| 두벌식 | **2.25** | **90.23%** | **49.15%** | **52.31%** | **1.55%** |
| 두벌식 | 3 | 90.33% | 45.76% | 48.67% | 0.90% |
| 세벌식 390 | 0 | 91.48% | 63.71% | 67.60% | 6.53% |
| 세벌식 390 | 1 | 91.59% | 59.83% | 63.37% | 3.48% |
| 세벌식 390 | **2.25** | **91.84%** | **55.18%** | **58.20%** | **1.21%** |
| 세벌식 390 | 3 | 91.91% | 52.63% | 55.41% | 0.67% |
| 세벌식 최종 | 0 | 91.42% | 63.43% | 67.33% | 6.58% |
| 세벌식 최종 | 1 | 91.51% | 59.39% | 62.95% | 3.54% |
| 세벌식 최종 | **2.25** | **91.71%** | **54.66%** | **57.68%** | **1.26%** |
| 세벌식 최종 | 3 | 91.86% | 52.06% | 54.83% | 0.73% |

| Layout at 2.25 bits | Warm p95 / p99 | Clean / typo timeouts | 32-stroke p95 |
| --- | ---: | ---: | ---: |
| 두벌식 | 0.793 / 1.111 ms | 4 / 7 | 1.960 ms |
| 세벌식 390 | 0.547 / 0.738 ms | 0 / 0 | 1.954 ms |
| 세벌식 최종 | 0.622 / 0.854 ms | 3 / 3 | 1.953 ms |

All 100 repeated 32-stroke searches per layout hit the cooperative deadline
and discarded their candidates. The evaluation was run on the same corpus
split used to select the default margin. An independent clean set covering
names, honorifics, dialect, and alphanumeric words, plus real typing data,
is still needed before enabling normal display. See [evaluation.csv](evaluation.csv)
for candidate precision and separate clean and typo latency by domain and
error class.

See [the ANSI 두벌식 typing benchmark](typing_data/README.md) for
literature-informed keystroke patterns, clean stress cases and measurements
using the live suggestion budget.
