# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

"""Builds typo word counts and a per-domain held-out token list from CC0."""

import argparse
from collections import Counter
import hashlib
from pathlib import Path
import re
import unicodedata


def words(line):
    for token in line.split():
        word = token.strip(".,!?…:;\"'‘’“”()[]")
        if re.fullmatch(r"[가-힣]{1,32}", word):
            yield word


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--notice", type=Path)
    parser.add_argument("--vocabulary", type=Path)
    parser.add_argument("--evaluation", type=Path)
    parser.add_argument("domains", nargs="+", type=Path)
    args = parser.parse_args()
    if not args.vocabulary and not args.evaluation:
        parser.error("specify --vocabulary or --evaluation")
    if args.vocabulary and not args.notice:
        parser.error("--vocabulary requires --notice")

    counts = Counter()
    held_out = []
    for path in sorted(args.domains, key=lambda path: path.name):
        lines = [unicodedata.normalize("NFC", line.strip())
                 for line in path.read_text(encoding="utf-8").splitlines()
                 if line.strip()]
        # Content-based split keeps identical lines in the same partition.
        for line in lines:
            digest = hashlib.sha256(line.encode("utf-8")).digest()
            if int.from_bytes(digest[:4], "big") % 10 == 0:
                if args.evaluation:
                    held_out.extend(f"{path.stem}\t{word}\n" for word in words(line))
            elif args.vocabulary:
                counts.update(words(line))

    if args.vocabulary:
        notice = args.notice.read_text(encoding="utf-8").splitlines()
        with args.vocabulary.open("w", encoding="utf-8", newline="\n") as out:
            out.writelines(f"# {line}\n" if line else "#\n" for line in notice)
            out.write("# Per-eojeol frequencies from the authored CC0 training split.\n")
            out.writelines(f"{word}\t{counts[word]}\n" for word in sorted(counts))
    if args.evaluation:
        args.evaluation.write_text("".join(held_out), encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
