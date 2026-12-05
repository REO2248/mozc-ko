"""Builds a Korean surface-form model, optionally bundled with a NOTICE."""

import argparse
import json
from collections import Counter, defaultdict
from pathlib import Path
import re
import struct
import unicodedata

WORD = re.compile(r"[가-힣]{1,32}")
NO_WORD = 0xFFFFFFFF
MAX_SUCCESSORS = 5


def jamo_key(word):
    # The L, V and T ranges are contiguous in the modern conjoining jamo block.
    return bytes(ord(ch) - 0x1100 for ch in unicodedata.normalize("NFD", word))


def count_words(path):
    return count_lines(path.read_text(encoding="utf-8").splitlines())


def count_lines(lines):
    unigrams = Counter()
    bigrams = defaultdict(Counter)
    for line in lines:
        previous = None
        for token in unicodedata.normalize("NFC", line).split():
            # Punctuation/non-Hangul breaks the bigram chain. Keep the
            # edge-stripped word where possible for unigram completion.
            word = token.strip(".,!?…:;\"'‘’“”()[]")
            if not WORD.fullmatch(word):
                previous = None
                continue
            unigrams[word] += 1
            if previous and token.startswith(word):
                bigrams[previous][word] += 1
            previous = word if token.endswith(word) else None
    return unigrams, bigrams


def bundle_model(model, notice):
    if not notice.decode("utf-8").strip():
        raise ValueError("NOTICE must contain nonempty UTF-8 text")
    # KPB1 envelope: magic, little-endian notice byte length, notice, KOP1 model.
    return struct.pack("<4sI", b"KPB1", len(notice)) + notice + model


def intern_string(value, pool, offsets):
    data = value.encode("utf-8")
    if data not in offsets:
        offsets[data] = len(pool)
        pool.extend(data)
    return offsets[data], len(data)


def build_morph_section(morph):
    """Serialize stem -> inflected-form backoff data as KPM1.

    morph maps a stem surface to (form, ending, count) triples. Forms are
    complete eojeol surfaces observed in the corpus; ending is the coarse
    surface class used for personalized reranking.
    """
    stems = sorted(morph)
    forms = []
    stem_rows = []
    endings = {}
    pool = bytearray()
    offsets = {}
    for stem in stems:
        stem_offset, stem_length = intern_string(stem, pool, offsets)
        ranked = sorted(morph[stem], key=lambda row: (-row[2], row[0], row[1]))
        start = len(forms)
        for form, ending, count in ranked:
            if ending not in endings:
                endings[ending] = len(endings)
            forms.append((form, endings[ending], count))
        stem_rows.append((stem_offset, stem_length, start, len(ranked)))
    ending_names = sorted(endings, key=endings.get)
    ending_rows = [intern_string(ending, pool, offsets) for ending in ending_names]
    form_rows = []
    for form, ending_id, count in forms:
        form_offset, form_length = intern_string(form, pool, offsets)
        form_rows.append((form_offset, form_length, ending_id, count))
    header = struct.pack("<4sIIII", b"KPM1", len(stem_rows), len(form_rows),
                         len(ending_rows), len(pool))
    return (header + b"".join(struct.pack("<IIII", *row) for row in stem_rows) +
            b"".join(struct.pack("<IIII", *row) for row in form_rows) +
            b"".join(struct.pack("<II", *row) for row in ending_rows) + bytes(pool))


def build_model(unigrams, bigrams, morph=None):
    words = sorted(unigrams, key=lambda word: (-unigrams[word], word))
    if not words:
        raise ValueError("No modern Hangul words in corpus")
    word_ids = {word: i for i, word in enumerate(words)}

    # Each node stores the first child edge, terminal word ID and minimum
    # word ID in its subtree (word IDs are ordered by descending frequency).
    children = [{}]
    terminals = [NO_WORD]
    best = [0]
    for word, word_id in word_ids.items():
        node = 0
        for label in jamo_key(word):
            if label not in children[node]:
                children[node][label] = len(children)
                children.append({})
                terminals.append(NO_WORD)
                best.append(word_id)
            node = children[node][label]
        terminals[node] = word_id

    nodes = bytearray()
    edges = bytearray()
    pending = [0]
    for node in pending:
        nodes += struct.pack("<III", len(edges), terminals[node], best[node])
        for label, child in sorted(children[node].items()):
            edges.append(label)
            pending.append(child)  # In breadth-first order, edge i leads to node i+1.

    vocabulary = bytearray()
    surfaces = bytearray()
    successors = bytearray()
    for word in words:
        vocabulary += struct.pack("<III", len(surfaces), unigrams[word], len(successors) // 4)
        surfaces += word.encode("utf-8")
        pairs = bigrams.get(word, {})
        ranked = sorted(
            (right for right, count in pairs.items() if count >= 2),
            key=lambda right: (-pairs[right], word_ids[right]),
        )
        for right in ranked[:MAX_SUCCESSORS]:
            successors += struct.pack("<I", word_ids[right])

    header = struct.pack("<4sIIII", b"KOP1", len(pending), len(words),
                         len(successors) // 4, len(surfaces))
    model = header + nodes + edges + vocabulary + successors + surfaces
    if morph:
        model += build_morph_section(morph)
    return model


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--notice", type=Path, help="UTF-8 NOTICE for a distribution bundle")
    parser.add_argument("--morph", type=Path, help="JSON stem backoff statistics")
    args = parser.parse_args()
    unigrams, bigrams = count_words(args.input)
    morph = None
    if args.morph is not None:
        morph = json.loads(args.morph.read_text(encoding="utf-8"))
    model = build_model(unigrams, bigrams, morph=morph)
    if args.notice is not None:
        model = bundle_model(model, args.notice.read_bytes())
    args.output.write_bytes(model)


if __name__ == "__main__":
    main()
