# Korean word spacing

`//ko_spacing:spacing` exposes `SuggestBoundaries` for a UTF-8 span of up
to 64 precomposed Hangul syllables and 1,024 bytes. It returns proposed
ASCII space insertions as byte offsets into the original text. The caller
keeps all original bytes. Existing ASCII spaces force the corresponding
gaps to be spaced. Punctuation, digits and other characters split the
scoring runs. The library has no session dependencies.

Caller-supplied protected spans are nonempty half-open UTF-8 byte ranges
in the original snapshot, sorted without overlaps and aligned to code
point boundaries. Automatic protection keeps URL, email and path
interiors intact, including quoted paths and paths with escaped spaces.
Complete mode can suggest spacing next to a structured token when its
edge is identifiable, such as a URI scheme after Hangul or an
angle-bracketed address. An ambiguous, unquoted structured token stays
intact. Use caller spans for field-specific parsing, including paths
with unescaped internal spaces.

Mixed Hangul and Latin/digit expressions can receive insertions at word
edges. A small set of rules keeps recognizable particles attached and
uses the allowed compact form for a digit followed by a counter, such
as `3개월`. Written quantities such as `한 개` and `삼십오 그램` use a
space in clear standalone cases. The rules also separate units after
a Hangul magnitude (`5만 원`) and the dependent noun `만` in elapsed-time
expressions (`3개월 만에`). [National Institute of Korean Language, articles 41–44](https://korean.go.kr/kornorms/regltn/regltnView.do)

For a user-fixed join, supply the original UTF-8 byte offset of the
right code point in `fixed_joins`. The offsets are strictly increasing
and must point between non-whitespace characters with precomposed
Hangul on at least one side. User joins and existing spaces take
precedence over rules and constrain Viterbi.

The linear model uses local syllable n-grams and initial and final jamo
features. Training uses an averaged structured perceptron. The model
stores 262,144 hashed feature weights as signed 8-bit values, plus a bias
and four transition weights as little-endian signed 16-bit values. A
two-state Viterbi pass selects joins and spaces, with ties favoring
joins. Each suggested boundary carries the score difference between the
best path that spaces that gap and the best path that joins it, subject
to the fixed gaps. Rule-based insertions carry a zero score.

A 128-entry calibration trailer maps the absolute Viterbi margin, in bins
of four model units, to an error probability scaled to 0..255. The table
is fitted on the held-out domains with weighted isotonic regression by
`calibrate.py`; it adds 135 bytes to the weight file.

Complete mode scores the full run. Preview mode decides a free gap when
its calibrated error is at most 1/255 (about 0.4%), or once three
syllables are available to its right. The threshold and maximum wait were
chosen from the right-context curve and replay measurements below: F1 is
flat after k=3, while the calibrated rule reduces decision latency with
only a small amount of flicker. Appending Hangul can revise a preview
decision, so callers that commit text must freeze decisions they have
already written. Complete mode scores the remaining gaps and enables
mixed-script edge suggestions.

## Correct committed text on Windows

With Hangul input active, select Korean text or place the caret inside its
Hangul phrase and press **Ctrl+Alt+Shift+F11**. The caret search stops at
punctuation, other scripts, or a line break. The candidate list excludes
the current spacing. Press **1** or **2** to apply that
candidate, **Enter** to apply the highlighted candidate, or **Esc** to
close the list. With no-space mode enabled, the application's TSF
reconversion command also offers spacing candidates when applicable.

With a collapsed selection, **Ctrl+Alt+Shift+Page Up** inserts one space
between two Hangul syllables and **Ctrl+Alt+Shift+Page Down** removes one
space next to the caret between two syllables by default. In Korean
settings, these editing chords can be switched to **F7 / F8 / F10 / F12**
or disabled so host shortcuts such as Visual Studio's **Ctrl+Alt+Shift+F12**
pass through. These keys continue to edit the focused segment when a
no-space composition is active.

Windows caps the selected or caret-expanded range at 256 UTF-16 code
units, including spaces and punctuation. The model accepts up to 128
modern Hangul syllables and reconsiders only gaps between consecutive
Hangul syllables. It preserves multiple spaces, punctuation, and line
breaks. The UI requires a writable text field with an eligible input
scope and no active composition. Applying a candidate edits only the
changed spaces.

TSF uses `ITfFnReconversion` for host-initiated candidate queries and
finalization. [Microsoft TSF documentation](https://learn.microsoft.com/en-us/windows/win32/api/ctffunc/nn-ctffunc-itffnreconversion)

Run `KoreanTsfTest.ReportsSpacingReconversionLatencyAndEnforcesLengthLimit`
in a fresh `korean_tsf_test` process to measure F11 from key dispatch
through candidate paint. The test records the first completed
128-syllable request, then p95 and p99 over 100 completed requests per
warm case. It reports interruptions that prevented a paint. It
exercises both scope enumeration and the ACP fallback at 64 and 128
syllables, and grants the queued lock as soon as the test host
observes it in the synchronous-refusal case.

On a Core Ultra 7 265KF with a Windows Bazel `fastbuild`, the TSF
test host measured the following warm latencies with all 500 requests
painted. In a fresh test process, the first 128-syllable request took
282.8 ms. The same process reported 24 interruptions over 524 warm
attempts before collecting 500 paints.

| Hangul syllables | Scope check | Lock path | p95 (ms) | p99 (ms) |
| ---: | --- | --- | ---: | ---: |
| 64 | Enumeration | Synchronous | 62.0 | 63.2 |
| 64 | ACP fallback | Synchronous | 61.6 | 62.5 |
| 128 | Enumeration | Synchronous | 65.9 | 67.6 |
| 128 | ACP fallback | Synchronous | 64.9 | 69.7 |
| 128 | ACP fallback | Synchronous refusal, then queued grant | 68.3 | 73.5 |

For Fcitx5, the frontend would need surrounding text with a valid cursor
and selection anchor. Before replacing text, it would need to revalidate
focus and contents, translate the range to character offsets relative to
the cursor, and use `deleteSurroundingText` and `commitString` where the
client supports both operations. [Fcitx5 InputContext API](https://github.com/fcitx/fcitx5/blob/master/src/lib/fcitx/inputcontext.h)

The implementation uses the repository's model and candidate session.
Input behavior references include [libhangul](https://github.com/libhangul/libhangul),
[IBus Hangul](https://github.com/libhangul/ibus-hangul),
[kime](https://github.com/Riey/kime), [Nabi](https://github.com/libhangul/nabi),
the [날개셋 manual](https://www.geocities.ws/tinyduckn/TTA_hangeul/ngs/TTAjunggugeo_hangeul_seolmyeongseo_2-3.pdf)
and [팥알's layout notes](https://pat.im/1090).

## Reproduce

Run training from the repository root with CPython 3.14.0. It uses the
standard library, a fixed seed, sorted paths, and a SHA-256 pin over
corpus paths and UTF-8 text with normalized line endings.

```sh
python src/ko_spacing/train.py --output src/ko_spacing/model.bin
```

Training writes the 262,154-byte (about 256 KiB) weight table with SHA-256
`552faf3deb29ab6eaabf0b5fa982ad76b0ba5cf97d44e81c43c079ae9d778725`.
Regenerate the calibration trailer after training or replacing the model:

```sh
python src/ko_spacing/calibrate.py --model src/ko_spacing/model.bin
```

The calibrated model is 262,289 bytes and its SHA-256 is
`77adef86355a4af583cebf45b56ff8ff480a76011037330d114fd4391740866c`.
The C++ library checks a pinned 64-bit FNV-1a checksum on the actual
embedded bytes once, before returning its first result. See
[NOTICE](NOTICE) for the source license, data and weight dedication.

From `src`, after the Windows setup in
[build-windows-ko.md](../../docs/build-windows-ko.md), run the tests and
build the benchmark. Add `--repository_disable_download` when using a
populated Bazel cache for an offline run.

```powershell
bazelisk test //ko_spacing/... --config release_build --test_output=all
bazelisk build //ko_spacing:spacing_benchmark --config release_build
python ko_spacing/evaluate.py bazel-bin/ko_spacing/spacing_benchmark.exe
./bazel-bin/ko_spacing/spacing_benchmark.exe
./bazel-bin/ko_spacing/spacing_benchmark.exe --preview
```

## Boundary evaluation

The training set has the original 3,254 CC0 lines in 27 domains plus 15,140 normalized external lines: 14,733 Tatoeba Korean sentences (CC BY 2.0 FR), 288 constitutional/legal lines (Korean Copyright Act article 7), and 119 정책브리핑 lines (공공누리 제1유형). `fetch_external_corpus.py` downloads, checksum-verifies, normalizes, deduplicates and domain-labels those sources; the redistributable normalized text and manifest are committed. Exact unspaced evaluation runs are filtered out of external training lines. A 44,048-entry hashed mecab-ko-dic subset (440,488 bytes, Apache-2.0) supplies longest-match and coarse POS features. Held-out domains are
05 transit, 10 drawing, 15 calendar, 20 customer service, 25 packaging,
30 photo and 34 chat. All 1,087 rows in `spacing.tsv` and
`spacing.d/*.tsv` form a separate test set. Neither test set shares an
exact unspaced scoring run with training.

The evaluator removes spaces in each Hangul run and micro-averages
boundary precision, recall and F1 over gaps between Hangul syllables.
Gold gaps are SPACE_REQUIRED or JOIN_REQUIRED for the standard score,
BOTH_ALLOWED where the annotated rule explicitly permits either form
(auxiliary verbs under article 47, proper nouns under article 49 and
technical terms under article 50), or STYLE_DEPENDENT for presentation
choices such as Arabic numerals before unit nouns under article 43. Only
strict gaps enter the standard F1; flexible gaps are reported separately.
The annotated-expression row scores only gaps inside the expression
while retaining the surrounding context for decoding. Rule 49 and 50
rows are in `spacing.d/g9.tsv`; their sentences are original CC0 text.
Arabic-numeral unit gaps cross a digit/Hangul boundary, so the evaluator
reports them in their own style-dependent row rather than as Hangul-only
boundaries.

To measure reconversion, replay the same held-out no-space input and
press Enter in the session benchmark. Among runs whose committed
spacing was wrong, the evaluator counts matching sets of spacing
boundaries at each rank. The combined count includes each repaired run
once. Build `//session:korean_no_space_benchmark` with the worktree's
Windows Bazel startup settings, then run the evaluator from `src`.

```powershell
bazelisk --bazelrc=D:/bz/respace/user.bazelrc build --jobs=4 //session:korean_no_space_benchmark
python ko_spacing/evaluate.py bazel-bin/session/korean_no_space_benchmark.exe --session --respace
```

Among 985 Hangul runs from 836 held-out sentences, 390 had a spacing
error after Enter. The first candidate matched all reference boundaries
in 159 runs (40.77%). The second candidate matched in 63 runs (16.15%).
At least one candidate matched in 222 runs (56.92%).

| Evaluation set | Runs | Strict gaps | Model P / R / F1 | Baseline P / R / F1 |
| --- | ---: | ---: | --- | --- |
| Held-out domains (836 lines) | 985 | 28,132 | 0.9746 / 0.9681 / 0.9713 | 0.3520 / 0.3315 / 0.3415 |
| Hard-case sentences (1,087 rows) | 1,117 | 26,968 | 0.9519 / 0.9307 / 0.9412 | 0.3507 / 0.3317 / 0.3410 |
| Hard-case annotated expressions | 1,074 | 4,053 | 0.7350 / 0.6949 / 0.7144 | 0.2324 / 0.3223 / 0.2701 |

The current model's additional fixed measurements are: held-out eojeol
F1 0.9304, sentence exact match 483/836 (0.5778), false-space insertion
rate 0.0131; hard-sentence eojeol F1 0.8600, exact match 411/1,087
(0.3781), false-space rate 0.0241. The 271 both-allowed gaps receive a
space in 76.75% of model outputs. Eight Arabic-numeral unit boundaries
are style-dependent; the compact model inserts no space at them.

| Right syllables k | P | R | F1 | False-space rate |
| ---: | ---: | ---: | ---: | ---: |
| 0 | 0.9892 | 0.7329 | 0.8419 | 0.0042 |
| 1 | 0.9606 | 0.9687 | 0.9646 | 0.0206 |
| 2 | 0.9748 | 0.9669 | 0.9709 | 0.0130 |
| 3 | 0.9745 | 0.9681 | 0.9712 | 0.0132 |
| 5 | 0.9746 | 0.9681 | 0.9713 | 0.0131 |
| 8 | 0.9746 | 0.9681 | 0.9713 | 0.0131 |
| inf | 0.9746 | 0.9681 | 0.9713 | 0.0131 |

The no-space streaming replay measures a gap from the key completing its
right syllable. Flicker counts changes between decided labels;
wrong-stable uses the first or final decided label.

| Policy | Decision latency | Flicker / boundary | Wrong first | Wrong final | Decided |
| --- | ---: | ---: | ---: | ---: | ---: |
| Fixed k=5 | 12.54 keys | 0.0000 | 0.0233 | 0.0233 | 0.8260 |
| Calibrated, max k=3 | 1.71 keys | 0.0064 | 0.0231 | 0.0188 | 0.9889 |

Ablating the learned weights for the two dictionary feature groups on the
held-out strict boundaries gives: full model F1 0.9713, without lexical
match features 0.9590, without particle/ending features 0.9610, and
without all dictionary features 0.9559. Both groups are retained.

On Windows 11 x64 with an Intel Core Ultra 7 265KF, Bazel 9.0.2 and
clang-cl 23.1.6 in `release_build`, 20,000 calls after 1,000 warmups
measured p50 **12.40 µs**, p95 **12.80 µs** and p99 **27.80 µs** in complete
mode and p50 **13.40 µs**, p95 **14.20 µs** and p99 **22.20 µs** in preview.
The benchmark rotates four 64-syllable unspaced strings and includes
UTF-8 decoding, inference and result construction.

The reviewer's mixed-text probe removes and scores spaces between
Latin letters, digits and Hangul in 30 sentences. Narrowed protection
and the new edge rules score precision 0.9765 and recall 0.9708
(166 true positives, 4 false positives and 5 false negatives).

| Evaluation set | F1 before protection | F1 with broad protection | F1 with narrowed protection |
| --- | ---: | ---: | ---: |
| Held-out domains | 0.9676 | 0.9676 | 0.9676 |
| Hard-case sentences | 0.9346 | 0.9346 | 0.9346 |
| Hard-case annotated expressions | 0.7164 | 0.7164 | 0.7164 |
| Reviewer's 230 sentences, Hangul runs | 0.9260 | 0.9260 | 0.9260 |
| Reviewer's 30 mixed-text sentences | 0.8449 | 0.3349 | 0.9736 |

## Windows no-space input

Enable **Start Korean input in no-space mode** in the Korean settings. The
setting defaults to off. You can assign **Ctrl+Alt+Shift+F6** or
**Ctrl+Alt+Shift+Insert** as a per-field toggle. The toggle is unassigned by
default. Proposed spaces appear between Mozc preedit
segments, with the focused segment highlighted. Older gaps use preview-mode
inference once their calibrated confidence is high enough, or once three
finalized syllables follow them. Recent gaps are provisional and may still
change until the session freezes or commits them.
Use left Alt and left Ctrl for the shortcuts. The editing chords default
to **Home / End / Page Up / Page Down** and can be switched to **F7 / F8 /
F10 / F12** or disabled with the same modifiers.

| Key | Action |
| --- | --- |
| Left / Right | Focus the previous or next segment. |
| Shift+Left / Shift+Right | Shrink or extend the focused segment by one syllable. |
| Ctrl+Alt+Shift+Home / End | Move the split caret left or right inside the focused segment. |
| Ctrl+Alt+Shift+Page Up / Page Down | Split at the caret or join with the next segment. |
| Space | Apply the proposed spaces and commit. |
| Enter | Commit the displayed text. |
| Esc | Remove the displayed spaces and keep the original Hangul in preedit. |
| 한자 | Open Hanja candidates for the focused segment. Selecting one commits the preedit with that segment converted. |

Edits pin split and join decisions while the affected text is still in
preedit. At 128 complete syllables the IME commits a prefix of 24–48
syllables, leaving at least 80 syllables editable. Within that cut range it
prefers the last pinned split, then the last stable model boundary. If neither
is available, it cuts after 24 syllables without adding a separator.
Already-stable gaps keep their displayed decisions across the cut.
If the host refuses to reopen the composition, the tail stays in the IME
until it can be displayed again or explicitly committed. Esc applies to the
editable remainder. Space restores and accepts the proposal after Esc. Enter
commits the unspaced remainder and follows the configured standalone-jamo
commit form. The mode runs only in ordinary text scopes.

From `src`, replay Dubeolsik keys for the held-out CC0 sentences through the
session and count the splits and joins needed to match the reference:

```powershell
bazelisk build //session:korean_no_space_benchmark --config release_build
python ko_spacing/evaluate.py --session bazel-bin/session/korean_no_space_benchmark.exe
python ko_spacing/evaluate.py --session --long bazel-bin/session/korean_no_space_benchmark.exe
```

The baseline compares the final boundaries with the references and reports
changes to previously visible gaps and differences in committed prefixes. A
second replay uses focus and caret motion, resize, split and join after each
partial commit and at the end. It reports editing and navigation keys
separately and checks that only already-committed errors remain. The
`--long` run concatenates held-out Hangul runs into paragraphs of about 160
syllables. Add `--held-out-file` to replay a separate UTF-8 sentence list.
The benchmark includes the session state copy, spacing model and preedit
segment construction. `//win32/tip:korean_tsf_test` also measures the
synchronous key path against a test TSF text store.

| Held-out replay | Lines | Longest run | Partial commits | Final boundary differences per line | Editing / navigation keys | Remaining committed errors |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Original sentences | 836 | 53 | 0 | 0.7428 | 510 / 3,395 | 0 |
| Concatenated stress paragraphs, 64-syllable baseline | 164 | 200 | 490 | 6.2866 | 367 / 1,459 | 655 |
| Concatenated stress paragraphs, 128-syllable window | 164 | 200 | 264 | 6.2866 | 607 / 6,575 | 291 |

The longer window reduced unassisted errors in committed prefixes from 824
to 443. Total unassisted boundary differences stayed the same. The simulated
editor could reach more errors before commit and used more navigation keys
to reach them from the end of the editable text.
