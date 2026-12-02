"""Compile libhangul data into the version 1 tables read by dictionary.cc."""

import argparse
from collections import defaultdict
from pathlib import Path
import struct
import unicodedata


SYMBOL_KEYS = set("ㄱㄴㄷㄹㅁㅂㅅㅇㅈㅊㅋㅌㅍㅎㄲㄸㅃㅆ")

# Dependent-noun readings from 한글 맞춤법 §§10–11. Include the
# corresponding glyph variants present in the source. This applies
# only to generated aliases, so an attested 이:理 or 연:年 stays intact.
WORD_INITIAL_EXCEPTIONS = {
    ("냥", "兩"),
    ("년", "年"),
    ("량", "輛"),
    ("량", "輌"),
    ("량", "辆"),
    ("리", "理"),
    ("리", "里"),
    ("리", "厘"),
    ("리", "釐"),
}

# Project-authored reading correspondence attested by §10. The pinned
# dictionary has 兩 under 량 and 양, but does not list the unit under 냥.
SUPPLEMENTAL_READINGS = (("냥", "兩"),)


def read_rows(path):
    with path.open(encoding="utf-8") as source:
        for line_number, line in enumerate(source, 1):
            line = line.removesuffix("\n")
            if not line or line.startswith("#"):
                continue
            fields = line.split(":", 2)
            if len(fields) != 3 or not fields[0] or not fields[1]:
                raise ValueError(f"{path}:{line_number}: expected reading:value:annotation")
            key, value, annotation = fields
            yield unicodedata.normalize("NFC", key), value, annotation


def pack_table(entries):
    keys = bytearray()
    data = bytearray()
    index = bytearray(struct.pack("<I", len(entries)))
    # UTF-8 preserves code point order. Within each key, keep source order.
    for key, candidates in sorted(entries.items()):
        index += struct.pack("<II", len(keys), len(data))
        keys += key.encode("utf-8")
        for value, annotation in candidates:
            value = value.encode("utf-8")
            annotation = annotation.encode("utf-8")
            # The v1 record uses a byte for each length. bytes() rejects overflow.
            data += bytes((len(value), len(annotation))) + value + annotation
    index += struct.pack("<II", len(keys), len(data))
    return index + keys + data


def word_initial_reading(reading):
    if len(reading) != 1 or not "가" <= reading <= "힣":
        return None
    # Apply the initial-consonant changes of 한글 맞춤법 §§10–12 while
    # keeping the final consonant, if any.
    syllable = ord(reading) - ord("가")
    base = chr(ord(reading) - syllable % 28)
    if base in "녀뇨뉴니":
        return chr(ord(reading) + ord("여") - ord("녀"))
    if base in "랴려례료류리":
        return chr(ord(reading) + ord("여") - ord("려"))
    if base in "라래로뢰루르":
        return chr(ord(reading) + ord("나") - ord("라"))
    return None


def is_ideograph(value):
    # Test the original scalar, including compatibility ideographs.
    return len(value) == 1 and unicodedata.name(value, "").startswith(
        ("CJK UNIFIED IDEOGRAPH-", "CJK COMPATIBILITY IDEOGRAPH-")
    )


def build_dictionary(path):
    readings = defaultdict(dict)
    annotations = defaultdict(list)
    for reading, value, annotation in read_rows(path):
        if value in readings[reading]:
            raise ValueError(f"{path}: duplicate reading and value: {reading}:{value}")
        readings[reading][value] = annotation
        if is_ideograph(value) and annotation:
            annotations[value].append((reading, annotation))

    for reading, value in SUPPLEMENTAL_READINGS:
        readings[reading].setdefault(value, "")

    aliases = defaultdict(dict)
    for reading, candidates in readings.items():
        initial = word_initial_reading(reading)
        if initial is None:
            continue
        primary = readings.get(initial, {})
        for value, annotation in candidates.items():
            if (
                is_ideograph(value)
                and value not in primary
                and (reading, value) not in WORD_INITIAL_EXCEPTIONS
            ):
                aliases[initial].setdefault(value, annotation)

    primary_table = pack_table({key: rows.items() for key, rows in readings.items()})
    alias_table = pack_table({key: rows.items() for key, rows in aliases.items()})
    annotation_table = pack_table(annotations)
    alias_start = 12 + len(primary_table)
    annotation_start = alias_start + len(alias_table)
    return (
        b"MKH1"
        + struct.pack("<II", alias_start, annotation_start)
        + primary_table
        + alias_table
        + annotation_table
    )


def build_symbols(path):
    symbols = defaultdict(list)
    for key, value, annotation in read_rows(path):
        symbols[key].append((value, annotation))
    if symbols.keys() != SYMBOL_KEYS:
        raise ValueError(f"{path}: expected exactly the 18 libhangul consonants")
    return b"MKS1" + pack_table(symbols)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind", choices=("hanja", "symbols"))
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build = build_dictionary if args.kind == "hanja" else build_symbols
    args.output.write_bytes(build(args.input))


if __name__ == "__main__":
    main()
