# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause
"""Extract dictionary-compatible noun counts from the official NIKL archive."""

import argparse
from collections import Counter, defaultdict
from pathlib import Path
import re
import zipfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("dictionary", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()

    candidates = defaultdict(set)
    for line in args.dictionary.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        reading, spelling, _ = line.split(":", 2)
        if re.fullmatch("[가-힣]{2,}", reading):
            candidates[reading].add(spelling)

    counts = defaultdict(Counter)
    with zipfile.ZipFile(args.archive, metadata_encoding="cp949") as archive:
        index = archive.read("단어_빈도색인.txt").decode("cp949", errors="replace")
    for line in index.splitlines()[1:]:
        _, item, spelling, pos, count, *_ = line.split("\t")
        reading = re.sub(r"[0-9]+$", "", item.strip())
        options = candidates.get(reading, ())
        spelling = spelling.strip()
        if (pos.strip() == "명" and len(options) > 1 and spelling in options
                and len(spelling) == len(reading)
                and re.fullmatch("[一-鿿]+", spelling)):
            counts[reading][spelling] += int(count.replace(",", ""))

    with args.output.open("w", encoding="utf-8", newline="\n") as output:
        output.write("# NIKL 현대 국어 사용 빈도 조사 (2002), KOGL Type 1. See context_NOTICE.\n")
        output.write("# reading\tspelling\tnoun count\n")
        for reading, senses in sorted(counts.items()):
            if len(senses) == 1 and max(senses.values()) < 50:
                continue
            for spelling, count in sorted(senses.items()):
                output.write(f"{reading}\t{spelling}\t{count}\n")


if __name__ == "__main__":
    main()
