# Korean keystroke typo correction

`//ko_typo:corrector` proposes replacements for one active 어절. Construct a
`Corrector` once per compiled keymap/automaton and set of user options, with a
shared `Vocabulary` loaded from `//ko_typo:data`. Call `Suggest` with the
physical `hangul::KeyStroke` events for the whole active 어절, including
earlier composed syllables. The caller owns the word boundary, event history,
and candidate UI. The corrector uses ordinary writing-key events and US
QWERTY fallback for any events the Hangul engine leaves to the host.

The search covers one substitution between adjacent physical keys on the same
modifier layer, one insertion of a Hangul-producing key, one deletion, one
adjacent transposition, or one Shift toggle. It replays each sequence through
the caller's Hangul layout and automaton, reusing the composition state before
the edit. A candidate must exactly match a modern Hangul word in the
vocabulary, and equivalent results keep the lowest edit cost. The score is
`log2(frequency) - edit_cost / 4`. The penalties in
quarter bits are 4 for substitution, 6 for insertion, 5 for deletion, 4 for
transposition and 3 for Shift. A known original with a count of five or more
always yields no proposals. Less frequent known originals require candidates
to beat the original's unpenalized score.

The API allows up to 32 strokes and checks a 2 ms steady-clock deadline
between candidate replays and before returning. If time runs out, it discards
the candidate list. Model loading and layout preparation are separate from
per-query timing.

## Data and evaluation

The vocabulary uses the project's authored CC0 corpus across 34 domains. The
generated vocabulary carries the corpus notice as TSV comments. Each domain's
lines are NFC-normalized. A line is held out when the first four bytes of its
SHA-256 digest interpreted as a big-endian integer are divisible by 10.
Frequencies come from the remaining lines. The vocabulary contains only
modern Hangul 어절, with punctuation stripped at token edges.

The evaluator encodes each held-out token for the 두벌식 and 세벌식 390
built-ins and checks the encoding by replay. It times clean input and a
synthetic typo for each token that round-trips. The seeded sampler draws
substitution, insertion, deletion, transposition and Shift at weights
35/20/20/15/10 before retries. Insertions repeat a key or hit a neighbor, and
substitutions use adjacent physical keys. The sampler retries errors that
leave the composed text unchanged or cannot be replayed, so realized rates
vary by layout. Timing covers only `Suggest`, after warmup.

From `src`, with Anaconda removed from PATH on Windows:

```sh
bazelisk test //ko_typo:corrector_test //hangul:engine_test --config=release_build
bazelisk run //ko_typo:evaluate --config=release_build | sed -n '/^layout,/,$p' > typo_metrics.csv
```

The CSV reports each domain, each synthetic error class and the pooled results.
Top-1 precision is correct first proposals divided by queries that showed
proposals on synthetic typos. Candidate precision divides correct results by
all proposed candidates. Top-1 and top-3 recall use all generated typos,
including those whose intended word is out of vocabulary. The clean
false-proposal rate counts every clean query with any proposal.

## Results

Windows x64 release build on an Intel Core Ultra 7 265KF. The vocabulary
contains 17,617 entries and occupies 229,415 bytes with its CC0 notice. The
line split held out 398 of 4,090 lines. For each layout, all 5,225 held-out
tokens round-tripped, 3,963 tokens were in vocabulary, and each token
produced one synthetic error.

| Layout | Top-1 precision | Candidate precision | Top-1 recall | Top-3 recall | Clean false proposals | Warm p95 | Warm p99 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 두벌식 | 89.84% | 70.55% | 69.01% | 74.03% | 8.08% | 1.017 ms | 1.531 ms |
| 세벌식 390 | 91.86% | 74.10% | 69.78% | 74.26% | 7.35% | 0.792 ms | 1.156 ms |

See [evaluation.csv](evaluation.csv) for per-domain and per-error results,
including separate clean and typo latencies. Both layouts meet the 2 ms
pooled p95 target and the 2 ms p95 target on typo inputs. The measured false
proposals motivate further calibration before any automatic use. TSF/session
integration, context-aware ranking, and evaluation on real keystrokes remain
future work.
