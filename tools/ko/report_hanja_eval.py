# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause
"""Summarize document-clustered results from korean_session_test's output."""

import argparse
from collections import defaultdict
from pathlib import Path
import random


def interval(pairs, seed=20261203, repetitions=10000):
    """Percentile interval for the paired percentage-point difference."""
    if len(pairs) < 2:
        return "n/a"
    rng = random.Random(seed)
    samples = []
    for _ in range(repetitions):
        chosen = rng.choices(pairs, k=len(pairs))
        samples.append(100 * sum(d for d, _ in chosen) / sum(n for _, n in chosen))
    samples.sort()
    return f"[{samples[249]:+.2f}, {samples[9749]:+.2f}] pp"


def report(rows):
    docs = defaultdict(list)
    for doc, flags in rows:
        docs[doc].append(flags)
    print(f"{len(rows)} sentences, {len(docs)} source documents")
    if not rows:
        return
    for idx, label in enumerate(("dictionary", "frequency", "context"), 1):
        hits = sum(flags[idx] for _, flags in rows)
        print(f"{label} top-1: {hits}/{len(rows)} ({100 * hits / len(rows):.1f}%)")
    for base, changed, label in ((1, 4, "dictionary"), (2, 5, "frequency")):
        promoted = sum(f[changed] for _, f in rows)
        wrong = sum(f[changed] and not f[3] for _, f in rows)
        lost = sum(f[base] and not f[3] for _, f in rows)
        won = sum(f[3] and not f[base] for _, f in rows)
        differences = [
            (sum(f[3] - f[base] for f in flags), len(flags))
            for flags in docs.values()
        ]
        print(f"vs {label}: {won} won, {lost} lost, {wrong}/{promoted} wrong "
              f"promotions, {100 * (won - lost) / len(rows):+.2f} pp "
              f"{interval(differences)}")
    print("top-3 dictionary/context: "
          f"{sum(f[6] for _,f in rows)}/{sum(f[7] for _,f in rows)}")
    print("first Hanja key resolved/correct: "
          f"{sum(f[8] for _,f in rows)}/{sum(f[9] for _,f in rows)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    args = parser.parse_args()
    rows = []
    for line in args.log.read_text(encoding="utf-8-sig").splitlines():
        if line.startswith("hanja_eval\t"):
            _, doc, _, _, *flags = line.split("\t")
            rows.append((doc, tuple(map(int, flags))))
    if not rows:
        parser.error("no hanja_eval rows in test output")
    for label, group in (
        ("Overall", rows),
        ("Known legacy cue", [row for row in rows if row[1][0]]),
        ("Unknown legacy cue", [row for row in rows if not row[1][0]]),
    ):
        print(label)
        report(group)


if __name__ == "__main__":
    main()
