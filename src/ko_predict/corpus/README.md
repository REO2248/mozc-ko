# Korean prediction corpus

The corpus builds a candidate for the `src/ko_predict` predictor. The reviewed build with CC0, Tatoeba and KOGL Type 1 is bundled by `//ko_predict:data`. The bundle uses the KOP1 model format and embeds the redistribution NOTICE in the KPB1 envelope.

The candidate build reads the [individually written CC0 batches](cc0/authored/README.md). The first edition and round 2 must both be present and nonempty, including when selecting a source root with `--authored-cc0`. The earlier combinatorial corpus can be measured with `--audit-legacy-cc0`.

## Build and check

Use Python 3.11+ from the repository root. Each build takes a new output directory so a failed check cannot leave an older candidate at the expected output path.

```sh
python -m unittest discover -s src/ko_predict/corpus -p "*_test.py"
python src/ko_predict/corpus/build_candidate.py --output corpus-candidate
python src/ko_predict/corpus/build_candidate.py --with-kogl --output corpus-candidate-kogl
python src/ko_predict/corpus/build_candidate.py --cc0-only --output corpus-candidate-cc0
```

The outputs include source-specific UTF-8 text, corresponding per-line `*.provenance.jsonl`, held-out Tatoeba rows, a `NOTICE`, `report.json` and `korean_prediction_candidate.bin`. Recognized Hangul words contribute to the model. Punctuation and numeric or other non-Hangul tokens break bigram adjacency. The candidate requires at least five occurrences across at least three domain, author or work groups for each word or pair. A group can contribute its observations to one split.

The candidate applies the lexical thresholds independently to the first edition and round 2. Distinct words accumulate more slowly than total words as a corpus grows, so pooling the editions lowers the type/token ratio even when both contain diverse text. The report shows each edition's lexical checks in `cc0_batch_diversity` and the pooled figures in `cc0_diversity`. The pooled corpus must still pass PII, near-duplicate, and clause-reuse checks before all of its eligible text is used for training.

The stem+ending backoff uses compact corpus-observed counts in `morph_stats.json` from the prediction corpus and the normalized spacing-corpus extracts, validated against mecab-ko-dic 2.1.1-20180720 (Apache-2.0; upstream states that part of the dictionary used 21st Century Sejong Project results). Raw mecab-ko-dic CSV files are not committed. The pinned archive SHA-256 is `fd62d3d6d8fa85145528065fabad4d7cb20f6b2201e71be4081a4e9701a5b330`; refresh the aggregate with `python src/ko_predict/corpus/build_morph_data.py --archive /path/to/mecab-ko-dic-2.1.1-20180720.tar.gz --output src/ko_predict/corpus/morph_stats.json`.

To refresh the bundled model after reviewing a successful `--with-kogl` build, copy `korean_prediction_candidate.bin` to `src/ko_predict/korean_prediction_bundle.bin` and `NOTICE` to `src/ko_predict/data/NOTICE`. The report compares the candidate with the original seed and records the bundle's SHA-256. For authored builds, `cc0_nextword_evaluation` reports accuracy on a separate 72-line CC0 evaluation set of chat, correspondence and work requests. The scorer counts explicit model transitions across adjacent Hangul words and completions with the last syllable hidden.

The checker rejects evaluation lines with at least 80% adjacent-eojeol-pair Jaccard similarity to a training line or where one line's pair set contains the other's. Both checks require at least six distinct pairs in each line. Reports identify flagged lines by number and reason.

The build fails on any flagged corpus or model entry. The checker looks for listed names and Korean name shapes next to titles or honorifics, school and grade combinations, email and account markers, phone and resident numbers, addresses, profanity, sensitive context in external text, suspicious whitespace, punctuation placement, unsupported characters, exact normalized duplicates and one-token edits in longer sentences. Detection uses raw and normalized views where appropriate. Raw reports include counts by reason and candidate reports also include affected line numbers. Review the retained external rows and generated candidate vocabulary alongside these heuristic checks. Name coverage is limited and the spacing checks cover selected patterns. The checker supports a configurable threshold for standalone audits.

```sh
python src/ko_predict/corpus/check_corpus.py src/ko_predict/corpus/cc0/train.txt src/ko_predict/corpus/cc0/spacing.txt --max-hits 0 --report cc0-check.json
```

## External sources

The [source manifest](sources.json) pins the downloaded artifacts and licence evidence by SHA-256. The repository contains only the reviewed selections. Keep the raw downloads, unreviewed extracts and source-policy snapshots in a restricted directory outside the checkout. Rebuilds use the versioned reviewed extracts. Use the archived snapshots to replay the import and confirm text, identifiers and attribution against the original exports.

```sh
python src/ko_predict/corpus/import_sources.py tatoeba --snapshots /path/to/snapshots --report tatoeba-import.json
python src/ko_predict/corpus/import_sources.py kogl --snapshots /path/to/snapshots --report kogl-import.json
```

- **Tatoeba**, CC BY 2.0 France. The Korean detailed dump provides sentence, contributor and timestamp. The separate base and link dumps help exclude CC0 and possible translations. Rows with a direct link to an older sentence ID are excluded. Link order is a screening heuristic because the export lacks translation direction. The final allowlist is a small selection checked for natural language, suspicious quotation or copying, names, contact details and sensitive topics. The source URL and contributor handle travel with each line and in the bundle's NOTICE. Held-out contributors occur only in evaluation. [Tatoeba terms](https://tatoeba.org/en/terms_of_use) · [CC BY 2.0 France](https://creativecommons.org/licenses/by/2.0/fr/)
- **KOGL Type 1**, optional. The selection uses four paragraphs or sentences of policy text from the two named government policy news pages. The extractor checks the licence marker and rejects a page with additional AI terms. The allowlist keeps relevant editorial body text. Each record includes its article, paragraph and sentence identifiers plus the agency, date, title and URL. Photographs, captions, third-party quotes, attachments and contacts are excluded. [KOGL Type 1 terms](https://www.kogl.or.kr/info/licenseType1.do)
- **CC0 1.0**, original Korean training and spacing text. See the [production notes and notice](cc0/README.md).

Before public redistribution, verify the CC0 dedication, the retained Tatoeba rows' provenance and attribution, and the terms for downstream distribution of the selected KOGL articles. Korean-language review of context and spacing, and evaluation with independent input across more domains, remain open.
