# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause
"""Summarize document-clustered results from korean_session_test's output."""

import argparse
from collections import defaultdict
import math
from pathlib import Path
import random


def percentile(samples, repetitions):
    samples.sort()
    low = math.ceil(repetitions * 0.025) - 1
    high = math.ceil(repetitions * 0.975) - 1
    return samples[low], samples[high]


def interval(pairs, seed=20261203, repetitions=10000):
    """Percentile interval for the paired percentage-point difference."""
    if len(pairs) < 2:
        return "n/a"
    rng = random.Random(seed)
    samples = []
    for _ in range(repetitions):
        chosen = rng.choices(pairs, k=len(pairs))
        samples.append(100 * sum(d for d, _ in chosen) / sum(n for _, n in chosen))
    low, high = percentile(samples, repetitions)
    return f"[{low:+.2f}, {high:+.2f}] pp"


def accuracy_interval(docs, index, seed=20261203, repetitions=10000):
    """Percentile interval for one arm, resampling whole source documents."""
    if len(docs) < 2:
        return "n/a"
    rng = random.Random(seed)
    samples = []
    for _ in range(repetitions):
        chosen = rng.choices(docs, k=len(docs))
        hits = sum(sum(flags[index] for flags in group) for group in chosen)
        total = sum(len(group) for group in chosen)
        samples.append(100 * hits / total)
    low, high = percentile(samples, repetitions)
    return f"[{low:.1f}, {high:.1f}]%"


def wilson(hits, total):
    if not total:
        return "n/a"
    z = 1.96
    p = hits / total
    denominator = 1 + z * z / total
    center = (p + z * z / (2 * total)) / denominator
    margin = z * math.sqrt(p * (1 - p) / total + z * z / (4 * total**2))
    margin /= denominator
    return f"[{100 * (center - margin):.1f}, {100 * (center + margin):.1f}]%"


def report(rows):
    docs = defaultdict(list)
    for doc, flags in rows:
        docs[doc].append(flags)
    groups = list(docs.values())
    print(f"{len(rows)} sentences, {len(docs)} source documents")
    if not rows:
        return
    for idx, label in ((1, "dictionary"), (11, "master adjacent surface"),
                       (2, "frequency"), (3, "context")):
        hits = sum(flags[idx] for _, flags in rows)
        print(f"{label} top-1: {hits}/{len(rows)} ({100 * hits / len(rows):.1f}%), "
              f"Wilson {wilson(hits, len(rows))}, document bootstrap 95% "
              f"{accuracy_interval(groups, idx)}")
    for base, changed, label in ((1, 4, "dictionary"),
                                 (11, 12, "master adjacent surface"),
                                 (2, 5, "frequency")):
        promoted = sum(f[changed] for _, f in rows)
        wrong = sum(f[changed] and not f[3] for _, f in rows)
        lost = sum(f[base] and not f[3] for _, f in rows)
        won = sum(f[3] and not f[base] for _, f in rows)
        differences = [
            (sum(f[3] - f[base] for f in flags), len(flags))
            for flags in docs.values()
        ]
        print(f"vs {label}: {won} won, {lost} lost, {wrong}/{promoted} wrong "
              f"promotions (Wilson {wilson(wrong, promoted)}), "
              f"{100 * (won - lost) / len(rows):+.2f} pp "
              f"{interval(differences)} paired document bootstrap")
    print(f"top-3 dictionary: {sum(f[6] for _, f in rows)}/{len(rows)}, "
          f"context: {sum(f[7] for _, f in rows)}/{len(rows)}")
    print(f"first Hanja key resolved: {sum(f[8] for _, f in rows)}/{len(rows)}, "
          f"correct: {sum(f[9] for _, f in rows)}/{len(rows)}")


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
        ("Known surface cue", [row for row in rows if row[1][0]]),
        ("Unknown surface cue", [row for row in rows if not row[1][0]]),
        ("Known legacy cue", [row for row in rows if row[1][10]]),
        ("Unknown legacy cue", [row for row in rows if not row[1][10]]),
    ):
        print(label)
        report(group)


if __name__ == "__main__":
    main()
