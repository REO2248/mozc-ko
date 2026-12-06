"""Fixed held-out evaluation for Korean prediction models.

KSS uses conjoining-jamo key units as an approximation of keystrokes. A word is
accepted when it first appears in the top five completions; acceptance costs one
additional key. The no-prediction cost is the full jamo sequence plus one key.
"""

import argparse
import json
from pathlib import Path
import re
import struct
import sys
import unicodedata

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_model import WORD, jamo_key

NO_WORD = 0xFFFFFFFF


def strip_bundle(data):
    if not data.startswith(b'KPB1'):
        return data
    size = struct.unpack_from('<I', data, 4)[0]
    return data[8 + size:]


def decode_model(data):
    data = strip_bundle(data)
    magic, node_count, size, pair_count, surface_bytes = struct.unpack_from('<4sIIII', data)
    if magic != b'KOP1':
        raise ValueError('not a KOP1 model')
    vocab_start = 20 + 12 * node_count + node_count - 1
    pair_start = vocab_start + 12 * size
    surface_start = pair_start + 4 * pair_count
    core_end = surface_start + surface_bytes
    if len(data) < core_end:
        raise ValueError('truncated model')
    metadata = list(struct.iter_unpack('<III', data[vocab_start:pair_start]))
    metadata.append((surface_bytes, 0, pair_count))
    targets = [n for (n,) in struct.iter_unpack('<I', data[pair_start:surface_start])]
    words = [data[surface_start+offset:surface_start+metadata[i+1][0]].decode('utf-8')
             for i, (offset, _, _) in enumerate(metadata[:-1])]
    successors = {
        word: [words[j] for j in targets[metadata[i][2]:metadata[i+1][2]]]
        for i, word in enumerate(words)
    }
    morph = {}
    extra = data[core_end:]
    if extra:
        magic, stem_count, form_count, ending_count, string_bytes = struct.unpack_from('<4sIIII', extra)
        if magic != b'KPM1':
            raise ValueError('unknown model suffix')
        stem_at = 20
        form_at = stem_at + 16 * stem_count
        ending_at = form_at + 16 * form_count
        strings_at = ending_at + 8 * ending_count
        if len(extra) != strings_at + string_bytes:
            raise ValueError('truncated morph section')
        strings = extra[strings_at:]

        def text(offset, size):
            return strings[offset:offset+size].decode('utf-8')

        forms = []
        for i in range(form_count):
            offset, size, ending, count = struct.unpack_from('<IIII', extra, form_at + 16 * i)
            forms.append((text(offset, size), ending, count))
        for i in range(stem_count):
            offset, size, begin, count = struct.unpack_from('<IIII', extra, stem_at + 16 * i)
            stem = text(offset, size)
            morph[stem] = forms[begin:begin+count]
    return words, successors, morph


def eojeols(lines):
    for line in lines:
        for token in unicodedata.normalize('NFC', line).split():
            word = token.strip('.,!?…:;"\'‘’“”()[]')
            if WORD.fullmatch(word):
                yield word


def complete(words, word_keys, morph, morph_keys, query):
    result = []
    for word, key in zip(words, word_keys):
        if key.startswith(query) and key != query:
            result.append(word)
            if len(result) == 5:
                return result
    for length in range(min(len(query), 15), 0, -1):
        stem = morph_keys.get(query[:length])
        if stem is None:
            continue
        for form, _, _ in morph.get(stem, ()):  # rows are already frequency-ranked
            key = jamo_key(form)
            if key.startswith(query) and key != query and form not in result:
                result.append(form)
                if len(result) == 5:
                    return result
        break
    return result


def measure(data, lines):
    words, successors, morph = decode_model(data)
    word_keys = [jamo_key(word) for word in words]
    morph_keys = {}
    for stem in morph:
        morph_keys[jamo_key(stem)] = stem
    items = list(eojeols(lines))
    trials = 0
    accepted = 0
    base_keys = 0
    used_keys = 0
    top1 = 0
    top3 = 0
    completion_trials = 0
    for word in items:
        key = jamo_key(word)
        full_cost = len(key) + 1
        base_keys += full_cost
        cost = full_cost
        hit = None
        for size in range(1, len(key)):
            rows = complete(words, word_keys, morph, morph_keys, key[:size])
            if word in rows:
                hit = rows.index(word) + 1
                cost = size + 1
                break
        trials += 1
        accepted += hit is not None
        used_keys += cost
        if len(word) > 1:
            rows = complete(words, word_keys, morph, morph_keys, jamo_key(word[:-1]))
            completion_trials += 1
            top1 += word in rows[:1]
            top3 += word in rows[:3]
    return {
        'eojeol': trials,
        'kss': (base_keys - used_keys) / base_keys if base_keys else 0,
        'acceptance': accepted / trials if trials else 0,
        'completion_top1': top1 / completion_trials if completion_trials else 0,
        'completion_top3': top3 / completion_trials if completion_trials else 0,
        'morph_stems': len(morph),
        'morph_forms': sum(len(rows) for rows in morph.values()),
        'vocabulary': len(words),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--before', type=Path)
    parser.add_argument('--after', type=Path, required=True)
    parser.add_argument('--evaluation', type=Path,
                        default=Path(__file__).parent / 'corpus' / 'cc0' / 'nextword-evaluation.txt')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    lines = args.evaluation.read_text(encoding='utf-8').splitlines()
    result = {'after': measure(args.after.read_bytes(), lines)}
    if args.before:
        result['before'] = measure(args.before.read_bytes(), lines)
    text = json.dumps(result, ensure_ascii=False, indent=2, sort_keys=True) + '\n'
    if args.output:
        args.output.write_text(text, encoding='utf-8', newline='\n')
    print(text, end='')


if __name__ == '__main__':
    main()
