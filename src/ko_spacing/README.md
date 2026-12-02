# Korean word spacing

`//ko_spacing:spacing` exposes `SuggestBoundaries` for a UTF-8 span of up
to 64 precomposed Hangul syllables and 1,024 bytes. It returns proposed
ASCII space insertions as byte offsets into the original text. The caller
keeps all original bytes. Existing ASCII spaces force the corresponding
gaps to be spaced. Punctuation, digits and other characters split the
scoring runs. The library has no session dependencies.

The linear model uses local syllable n-grams and initial and final jamo
features. Training uses an averaged structured perceptron. The model
stores 262,144 hashed feature weights as signed 8-bit values, plus a bias
and four transition weights as little-endian signed 16-bit values. A
two-state Viterbi pass selects joins and spaces, with ties favoring
joins. Each suggested boundary carries the score difference between the
best path that spaces that gap and the best path that joins it, subject
to the user's existing spaces. This score has no probability
calibration.

## Reproduce

Run training from the repository root with CPython 3.14.0. It uses the
standard library, a fixed seed, sorted paths, and a SHA-256 pin over
corpus paths and UTF-8 text with normalized line endings.

```sh
python src/ko_spacing/train.py --output src/ko_spacing/model.bin
```

The expected size is 262,154 bytes (about 256 KiB) and the model SHA-256
is `68ccef3a190c6802f2cb1f4cf10efd9eaad3d05490d6f972cf1073fa1cbdcb2f`.
See [NOTICE](NOTICE) for the training data and weight dedication.

From `src`, after the Windows setup in
[build-windows-ko.md](../../docs/build-windows-ko.md), run the tests and
build the benchmark. Add `--repository_disable_download` when using a
populated Bazel cache for an offline run.

```powershell
bazelisk test //ko_spacing/... --config release_build --test_output=all
bazelisk build //ko_spacing:spacing_benchmark --config release_build
python ko_spacing/evaluate.py bazel-bin/ko_spacing/spacing_benchmark.exe
./bazel-bin/ko_spacing/spacing_benchmark.exe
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
measured p50 **1.60 µs**, p95 **2.60 µs** and p99 **12.30 µs**.
The benchmark rotates four 64-syllable unspaced strings and includes
UTF-8 decoding, inference and result construction.

Session integration, confidence threshold selection and typing-time
evaluation remain follow-up work. The annotated-expression result
indicates that the model still misplaces many of the intended difficult
boundaries.
