# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

"""Builds reproducible ANSI 두벌식 typo inputs and clean controls."""

import argparse
import hashlib
from pathlib import Path
import random
import unicodedata

from build_vocabulary import words


ONSETS = "r R s e E f a q Q t T d w W c z x v g".split()
MEDIALS = "k o i O j p u P h hk ho hl y n nj np nl b m ml l".split()
CODAS = ("", *"r R rt s sw sg e f fr fa fq ft fx fv fg a q qt t T d w c z x v g".split())
JAMO = dict(zip("ㄱㄲㄴㄷㄸㄹㅁㅂㅃㅅㅆㅇㅈㅉㅊㅋㅌㅍㅎ", ONSETS))
JAMO.update(zip("ㅏㅐㅑㅒㅓㅔㅕㅖㅗㅘㅙㅚㅛㅜㅝㅞㅟㅠㅡㅢㅣ", MEDIALS))

# Conventional touch-typing fingers, left pinky through right pinky.
FINGERS = {key: finger for finger, group in enumerate(
    ("qaz", "wsx", "edc", "rfvtgb", "yhnujm", "ik", "ol", "p")
) for key in group}
POSITIONS = {key: (4 * col + stagger, row)
             for row, (stagger, keys) in enumerate(
                 ((0, "qwertyuiop"), (1, "asdfghjkl"), (3, "zxcvbnm")))
             for col, key in enumerate(keys)}


def stroke_parts(syllable):
    index = ord(syllable) - ord("가")
    lead, rest = divmod(index, 21 * 28)
    vowel, tail = divmod(rest, 28)
    return ONSETS[lead], MEDIALS[vowel], CODAS[tail]


def encode(text):
    return "".join("".join(stroke_parts(c)) if "가" <= c <= "힣" else
                   JAMO.get(c, c) for c in text)


def held_out_words(domains):
    for path in sorted(domains, key=lambda path: path.name):
        for raw in path.read_text(encoding="utf-8").splitlines():
            line = unicodedata.normalize("NFC", raw.strip())
            digest = hashlib.sha256(line.encode("utf-8")).digest()
            if int.from_bytes(digest[:4], "big") % 10 == 0:
                yield from words(line)


def boundary_positions(word):
    """Onsets where a premature medial can pull the preceding coda forward."""
    offset = 0
    has_coda = False
    for syllable in word:
        lead, vowel, tail = stroke_parts(syllable)
        if has_coda:
            yield offset
        has_coda = bool(tail)
        offset += len(lead) + len(vowel) + len(tail)


def across_hands(a, b):
    return (FINGERS[a.lower()] < 4) != (FINGERS[b.lower()] < 4)


def alternatives(word, keys, family):
    if family == "missed-shift":
        for i, key in enumerate(keys):
            if key in "REQTW":
                yield keys[:i] + key.lower() + keys[i + 1:], 1
        return
    if family == "adjacent":
        for i, key in enumerate(keys):
            letter = key.lower()
            x, row = POSITIONS[letter]
            for other, (other_x, other_row) in POSITIONS.items():
                dx, dy = abs(other_x - x), abs(other_row - row)
                if (dy == 0 and dx == 4) or (dy == 1 and dx <= 3):
                    replacement = other.upper() if key.isupper() else other
                    weight = 3 if FINGERS[letter] == FINGERS[other] else 1
                    yield keys[:i] + replacement + keys[i + 1:], weight
        return
    boundaries = set(boundary_positions(word))
    for i, (a, b) in enumerate(zip(keys, keys[1:])):
        if family == "boundary-omission":
            if i in boundaries:
                yield keys[:i] + keys[i + 1:], 1
        elif across_hands(a, b) and (
                (family == "boundary-transpose") == (i in boundaries)):
            yield keys[:i] + b + a + keys[i + 2:], 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pool", type=Path, required=True)
    parser.add_argument("--controls", type=Path, required=True)
    parser.add_argument("domains", type=Path, nargs="+")
    args = parser.parse_args()
    randomizer = random.Random(20261203)
    clean = sorted({word for word in held_out_words(args.domains)
                    if len(encode(word)) <= 32})
    with args.pool.open("w", encoding="utf-8", newline="\n") as out:
        for word in clean:
            out.write(f"clean:held-out\t{word}\t{encode(word)}\t{encode(word)}\n")
        for line in args.controls.read_text(encoding="utf-8").splitlines():
            if not line or line.startswith("#"):
                continue
            group, *tokens = line.split()
            for word in tokens:
                keys = encode(word)
                out.write(f"clean:{group}\t{word}\t{keys}\t{keys}\n")
        for family in ("missed-shift", "boundary-omission", "boundary-transpose",
                       "cross-hand-transpose", "adjacent"):
            randomizer.shuffle(clean)
            for word in clean:
                keys = encode(word)
                choices = list(alternatives(word, keys, family))
                if choices:
                    variants, weights = zip(*choices)
                    typed, = randomizer.choices(variants, weights=weights)
                    out.write(f"{family}\t{word}\t{keys}\t{typed}\n")


if __name__ == "__main__":
    main()
