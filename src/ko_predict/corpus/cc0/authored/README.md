# Individually written Korean corpus

The numbered UTF-8 files in `domains/` (first edition) and `domains-round2/` (next-word expansion) each cover one everyday or work domain. Each line was individually authored, and adjacent lines can form a conversation. The records use fictional or generic situations and include casual messages, polite conversation, email, and work requests. The prediction build uses both editions. See [NOTICE](NOTICE) for the CC0 dedication.

`spacing.tsv` and `spacing.d/*.tsv` store the article number, the expression being tested, and the full corrected sentence as three tab-separated fields. Each expression has a specific spacing decision under Chapter 5 of the Korean orthography rules. The checker reads `spacing.tsv` first, then the shards by filename, and rejects repeated normalized expressions across the full set. The annotated sentences stay outside model training. [National Institute of Korean Language orthography rules](https://www.korean.go.kr/kornorms/regltn/popup/regltnNtfcView.do?ntfc_hist_no=1001&ntfc_no=6&regltn_code=0001)

## Candidate requirements

Each edition must have at least 50,000 normalized 어절 tokens, 15,000 distinct 어절 types, and a type/token ratio of at least 25%. The pooled corpus must have at least 30 domains. Each punctuation-delimited clause may occur at most twice across the pooled corpus. Exact and case-folded canonical copies, one-token edits of longer lines, and adjacent-token-pair Jaccard matches of at least 80% count toward the pooled near-duplicate rate. A rate above 1% prevents export. The checker also rejects duplicate lines and flagged input across editions. The report includes the most frequent exact five-token span to expose repeated phrasing between punctuation boundaries. At least 1,000 distinct annotated spacing cases must pass validation. Proofreading must cover unmarked clause boundaries and confirm that each spacing annotation applies to its example.

From the repository root, write the report to a new directory.

```sh
python src/ko_predict/corpus/build_candidate.py --output authored-review
```

See [the integration review](REVIEW.md) for corpus metrics and the comparison with the seed. Use `--expand-cc0` to write a flat training file from the reviewed batches.
