# ANSI 두벌식 typing benchmark

[typos.tsv](typos.tsv) has 1,250 distinct intended words, 250 per error
family. Each record has the intended and committed typo text and both
effective keystroke sequences. Letters encode US physical key labels,
with uppercase indicating a Shift-modified stroke. The original corpus
and the generated typo pairs are CC0, as are the independently authored
[clean controls](clean.txt). See [NOTICE](NOTICE).

| Error family | Perturbation |
| --- | --- |
| Adjacent | Replace one letter with a physically adjacent key on the same Shift layer. Sample same-finger neighbors at three times the weight of other neighbors. |
| Cross-hand transpose | Reverse successive strokes assigned to opposite hands, excluding the boundary case below. |
| Missed Shift | Drop Shift from one of the five tense consonants ㄲ, ㄸ, ㅃ, ㅆ, ㅉ. |
| Boundary omission | Drop the next onset after a syllable with a coda. The following vowel can pull the preceding coda into the new syllable. |
| Boundary transpose | Type the following vowel before that onset, allowing the preceding coda to move forward before the late onset arrives. |

The hand and finger assumptions are motivated by observations of English
transcription typing, including the prevalence of across-hand transpositions
among skilled typists. The five families have equal quotas for diagnostic
coverage. The 3:1 weight and the family proportions are benchmark choices.
[Grudin, *Error Patterns in Novice and Skilled Transcription Typing*, 1983](https://gwern.net/doc/design/typography/1983-grudin.pdf)

In the last two families the error is a key omission or swap. 도깨비불 is
the normal transient coda-to-onset reanalysis in 두벌식 which can amplify
the surface effect of that slip. The model records order only and does
not infer which intermediate composition a person saw. Shift omissions
are an explicit stress case based on the standard keymap.
[Kim and Kim, *Formal Description and Analysis of the Dubeolsik Hangul Input Method*, 2016](https://www.dbpia.co.kr/journal/articleDetail?nodeId=NODE09474884) ·
[National Hangeul Museum, 두벌식 and 세벌식](https://www.hangeul.go.kr/news/newsDetail.do?bbs_id=1&bbs_no=770&curr_menu_cd=0106010100&pageIndex=43&search_text=&search_type=)

The seed words are unique within the held-out sentence split from
[`build_vocabulary.py`](../build_vocabulary.py). Sampling does not filter
on vocabulary membership. The generator tries the Shift family first
because it has the fewest eligible words and reserves each selected word
for just one family. It validates both sequences with the production
Hangul engine and skips unchanged corruptions. The clean queries include
the deduplicated held-out words and separate names, place names, honorifics,
dialect, chat, intentional jamo, Hangul-plus-digit, and punctuation controls.
The held-out split shares corpus source and vocabulary with training.
The separate controls are hand-picked examples without representative
population weights.

From `src`, using the Windows setup documented in
[build-windows-ko.md](../../../docs/build-windows-ko.md):

```powershell
bazelisk "--bazelrc=$env:LOCALAPPDATA\mozc-ko\shared.bazelrc" run //ko_typo:evaluate_typing --config=release_build -- --generate "$env:TEMP\mozc-typing-cases.tsv"
bazelisk "--bazelrc=$env:LOCALAPPDATA\mozc-ko\shared.bazelrc" run //ko_typo:evaluate_typing --config=release_build > typing_metrics.csv
```

The first command regenerates the checked-in pairs. The second replays
each recorded clean and typo sequence and outputs the comparison as CSV.
`bazelisk test //ko_typo:evaluate_typing_data_test` checks that each
record agrees with its generated error family and keystrokes, and that
each clean group has its expected size.
`standalone` runs `Search` with three candidates and its 2 ms budget.
`live` runs the session's `SearchUnknown` gate for a matching displayed
string and an out-of-vocabulary original, using two candidates and the
session's 1,125 µs share of its budget. Latency covers these search
calls. The denominator for recall includes out-of-vocabulary targets
and timeouts. Top-1 precision on typo queries divides exact first
proposals by all typo queries with a proposal. A false proposal is any
proposal on a clean query.

## Results

Windows x64, Intel Core Ultra 7 265KF, optimized clang-cl build.
Both input sequences round-tripped for every one of the 1,250 typo pairs.
The vocabulary contains the intended word in 786 pairs and the typed word
in 20. The clean set contains 3,477 held-out words and 198 independently
authored controls.

| Policy | Margin (bits) | Typo top-1 precision | Top-1 recall | Top-k recall | Held-out false proposals | All clean false proposals |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| live | 0 | 88.43% | 46.48% | 48.40% | 134/3477 | 160/3675 |
| live | 1 | 88.76% | 36.00% | 37.12% | 72/3477 | 96/3675 |
| live | 2.25 | 89.47% | 27.20% | 27.76% | 28/3477 | 51/3675 |
| live | 3 | 91.91% | 22.72% | 23.04% | 16/3477 | 39/3675 |
| live | 4 | 92.45% | 19.60% | 19.84% | 7/3477 | 30/3675 |
| live | 5 | 94.83% | 17.60% | 17.84% | 1/3477 | 24/3675 |
| standalone | 0 | 87.82% | 47.28% | 50.00% | 327/3477 | 353/3675 |
| standalone | 1 | 88.18% | 36.40% | 37.84% | 189/3477 | 213/3675 |
| standalone | 2.25 | 88.66% | 27.52% | 28.24% | 73/3477 | 96/3675 |
| standalone | 3 | 91.43% | 23.04% | 23.44% | 44/3477 | 67/3675 |
| standalone | 4 | 92.19% | 19.84% | 20.16% | 22/3477 | 45/3675 |
| standalone | 5 | 94.87% | 17.76% | 18.08% | 4/3477 | 27/3675 |

The touch-typing prior reranks candidates that pass the same flat-cost
margin. At 2.25 bits on the live path, top-1 recall increased from
335/1,250 to 340/1,250 and top-2 recall increased
from 343/1,250 to 347/1,250. Both runs proposed
replacements on the same number of clean inputs, 51/3,675. The observed
timeouts were 11 and 3 on typo queries, so
the live gain includes timing variation. The standalone runs had 342
and 344 exact first proposals, both with 96 false proposals.

| Family at 2.25 bits, live | Intended in vocabulary | Top-1 hits (flat → touch) | Top-2 hits (flat → touch) |
| --- | ---: | ---: | ---: |
| adjacent | 171/250 | 45 → 46 | 48 → 48 |
| cross-hand-transpose | 175/250 | 162 → 162 | 164 → 164 |
| missed-shift | 128/250 | 39 → 41 | 41 → 42 |
| boundary-omission | 152/250 | 19 → 19 | 19 → 20 |
| boundary-transpose | 160/250 | 70 → 72 | 71 → 73 |

With flat ranking at 2.25 bits, deduplicating equivalent Shift strokes
reduced live typo p95 from 974 to 696 µs. Typo
timeouts fell from 44 to 11 out of 1,250. Both runs
had 51 clean false proposals. These are wall-clock measurements from
separate runs on a shared build machine. See [metrics.csv](metrics.csv)
for the complete final run and [flat-before-dedup.csv](flat-before-dedup.csv)
for the original flat-ranking measurement.

## Recommended default

Automatic display is **off by default**. Opt-in session suggestions use
**3.0 bits**. Compared with 2.25 bits that removes 12 of the 28
false proposals on held-out words and yields 22.720% top-1
recall. At 3 bits, the clean stress set still yielded proposals on 13/25
intentional jamo and 10/20 punctuated tokens. The other 153 stress controls
yielded zero proposals. The modern-Hangul margin leaves those jamo and
punctuation cases subject to the existing eligibility rule. With the
held-out clean rate and a hypothetical 1% or 5% typo prevalence, expected
first-proposal precision is approximately 32% or 68%,
respectively.

The benchmark measures complete ANSI two-set input histories. Evaluation
with consenting typists, early prefixes, Backspace and revision,
Latin-mixed input, JIS/ISO and other layouts, and full TSF classification
and display remains open.
