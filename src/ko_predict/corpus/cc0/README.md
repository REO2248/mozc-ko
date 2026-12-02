# Original Korean text

This directory documents the earlier combinatorial experiment. The candidate builder now uses the [individually written batches](authored/README.md). Run the earlier measurement with `--audit-legacy-cc0`.

These UTF-8 files are offered under CC0 1.0 Universal. See [NOTICE](NOTICE).

- `train.txt` is the full training corpus. It contains one sentence or connected exchange per line.
- `scenes.txt` records the original clauses for 37 generic or fictional scenes. Each scene pairs ten lead clauses with ten follow-ups. `messages.txt` adds 50 independently written brief messages.
- `spacing.txt` contains 25 reference lines for 의존 명사, 보조 용언 and 단위 명사. Auxiliary verbs use the separated form where appropriate. Number plus unit spacing follows the allowances in the Korean orthography rules.
- `evaluation.txt` contains 30 independently drafted sentences for a small coverage check. Both auxiliary sets stay outside model training.

The scenes include 해요체, 합쇼체 and 반말, and cover dates and times, school activities without named schools, chat, work email, housework and travel. The clauses and reference lines were written for mozc-ko with AI assistance. The 100 combinations in each scene reuse wording and produce correlated counts. Treat frequencies as a starting point for a prototype. The candidate requires vocabulary and transitions to occur in at least three document groups before retaining them.

To regenerate the training text after an edit, run the following from the repo root. Use the [National Institute of Korean Language orthography rules](https://www.korean.go.kr/kornorms/m/m_regltn.do) for spacing review.

```sh
python src/ko_predict/corpus/build_candidate.py --audit-legacy-cc0 --expand-cc0 --output new-train.txt
```
