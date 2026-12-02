# Individually written Korean corpus draft

The numbered UTF-8 files in `domains/` each cover one everyday or work domain. Each line was written independently. The records use fictional or generic situations and include casual messages, polite conversation and formal instructions. See [NOTICE](NOTICE) for the CC0 dedication.

`spacing.tsv` stores the article number, the expression being tested, and the full corrected sentence as three tab-separated fields. Each expression has a specific spacing decision under Chapter 5 of the Korean orthography rules. The annotated sentences stay outside model training. [National Institute of Korean Language orthography rules](https://www.korean.go.kr/kornorms/regltn/popup/regltnNtfcView.do?ntfc_hist_no=1001&ntfc_no=6&regltn_code=0001)

## Candidate requirements

The acceptance report requires 50,000 normalized 어절 tokens, 15,000 distinct 어절 types, a type/token ratio of at least 25%, at least 30 domains, and at least 1,000 distinct annotated spacing cases. Each punctuation-delimited clause may occur at most twice. Exact and case-folded canonical copies, one-token edits of longer lines, and adjacent-token-pair Jaccard matches of at least 80% contribute to the near-duplicate rate. A rate above 1% prevents export. The existing checker also rejects duplicate lines and flagged input. The report includes the most frequent exact five-token span to expose repeated phrasing between punctuation boundaries. Clause splitting is punctuation-based. Proofreading must cover unmarked clause boundaries and confirm that each spacing annotation applies to its example.

From the repository root, write the report to a new directory.

```sh
python src/ko_predict/corpus/build_candidate.py --output authored-review
```

The current draft fails the volume gates. When more lines are added, proofread each batch for grammar, spacing and repeated wording before measuring again. Use `--expand-cc0` to write a flat training file from the reviewed batches. Passing the corpus checks permits an opt-in candidate bundle for review. The normal Bazel target continues to use the seed.
