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
to the fixed gaps. This score has no probability calibration. Rule-based
insertions carry a zero score.

Complete mode scores the full run. Preview mode holds back any gap with
fewer than five syllables to its right. Its path score for each visible
gap uses earlier preview decisions and fixed right context. Appending
Hangul leaves its decision and margin stable while the existing
constraints and automatic protection stay the same. Complete mode
scores the remaining gaps and enables mixed-script edge suggestions.

## Reproduce

Run training from the repository root with CPython 3.14.0. It uses the
standard library, a fixed seed, sorted paths, and a SHA-256 pin over
corpus paths and UTF-8 text with normalized line endings.

```sh
python src/ko_spacing/train.py --output src/ko_spacing/model.bin
```

The expected size is 262,154 bytes (about 256 KiB) and the model SHA-256
is `68ccef3a190c6802f2cb1f4cf10efd9eaad3d05490d6f972cf1073fa1cbdcb2f`.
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

The training set has 3,254 lines in 27 domains. Held-out domains are
05 transit, 10 drawing, 15 calendar, 20 customer service, 25 packaging,
30 photo and 34 chat. All 1,067 rows in `spacing.tsv` and
`spacing.d/*.tsv` form a separate test set. Neither test set shares an
exact unspaced scoring run with training.

The evaluator removes spaces in each Hangul run and micro-averages
boundary precision, recall and F1 over gaps between Hangul syllables.
The baseline inserts a space after each third syllable within a run.
The annotated-expression row scores only gaps inside the expression
while retaining the surrounding context for decoding. Fifteen hard
cases have no scorable Hangul-to-Hangul gap in their expression, mostly
because the expression contains digits. Scores use the reference
spelling in the TSVs, including where another spacing is permissible.

| Evaluation set | Runs | Gaps | Model P / R / F1 | Baseline P / R / F1 |
| --- | ---: | ---: | --- | --- |
| Held-out domains (836 lines) | 985 | 28,132 | 0.9682 / 0.9670 / 0.9676 | 0.3520 / 0.3315 / 0.3415 |
| Hard-case sentences | 1,097 | 27,611 | 0.9419 / 0.9274 / 0.9346 | 0.3579 / 0.3313 / 0.3441 |
| Hard-case annotated expressions | 1,054 | 4,222 | 0.7357 / 0.6981 / 0.7164 | 0.2813 / 0.3231 / 0.3008 |

On Windows 11 x64 with an Intel Core Ultra 7 265KF, Bazel 9.0.2 and
clang-cl 23.1.6 in `release_build`, 20,000 calls after 1,000 warmups
measured p50 **2.00 µs**, p95 **2.50 µs** and p99 **3.80 µs** in complete
mode and p50 **1.90 µs**, p95 **2.40 µs** and p99 **3.80 µs** in preview.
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
inference once five finalized syllables follow them. Recent gaps are provisional.
Use left Alt and left Ctrl for the shortcuts. The editing chords can be
disabled or switched to **Home / End / Page Up / Page Down** with the same
modifiers.

| Key | Action |
| --- | --- |
| Left / Right | Focus the previous or next segment. |
| Shift+Left / Shift+Right | Shrink or extend the focused segment by one syllable. |
| Ctrl+Alt+Shift+F7 / F8 | Move the split caret left or right inside the focused segment. |
| Ctrl+Alt+Shift+F10 / F12 | Split at the caret or join with the next segment. |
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
