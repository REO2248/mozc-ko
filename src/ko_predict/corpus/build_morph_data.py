"""Build compact stem+ending backoff statistics for ko_predict.

Inputs are the reviewed redistributable prediction corpus, the normalized
spacing-corpus extracts in `external/*.txt` when present, and the pinned
mecab-ko-dic archive. Raw dictionary CSV files are not committed. The output
contains only aggregated forms observed in the corpus.
"""

import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from build_model import count_lines
from extract_mecab_lexicon import extract

HERE = Path(__file__).resolve().parent
MAX_FORMS_PER_STEM = 8


def corpus_lines():
    root = HERE / 'cc0' / 'authored'
    for directory in ('domains', 'domains-round2'):
        for path in sorted((root / directory).glob('*.txt')):
            yield from path.read_text(encoding='utf-8').splitlines()
    for source in ('tatoeba', 'kogl'):
        path = HERE / 'reviewed' / f'{source}.jsonl'
        if not path.exists():
            continue
        for line in path.read_text(encoding='utf-8').splitlines():
            row = json.loads(line)
            if row.get('split') == 'train':
                yield row['text']
    for path in sorted((HERE / 'external').glob('*.txt')):
        yield from path.read_text(encoding='utf-8').splitlines()


def prefix_inventory(items):
    by_first = defaultdict(list)
    for item in items:
        if item:
            by_first[item[0]].append(item)
    for values in by_first.values():
        values.sort(key=len, reverse=True)
    return by_first


def prefix_match(text, inventory):
    for item in inventory.get(text[:1], ()):
        if text.startswith(item):
            return item
    return None


def build(lexicon, lines):
    stems = lexicon['stems']
    ending_prefixes = prefix_inventory(lexicon['endings'])
    particle_prefixes = prefix_inventory(lexicon['particles'] + ['이', '야'])
    unigrams, _ = count_lines(list(lines))
    found = defaultdict(Counter)
    for word, count in unigrams.items():
        for length in range(min(5, len(word) - 1), 0, -1):
            stem = word[:length]
            pos = stems.get(stem)
            if pos is None:
                continue
            suffix = word[length:]
            if len(suffix) > 5:
                break
            if pos in {'VV', 'VA', 'VX'}:
                cls = prefix_match(suffix, ending_prefixes)
            else:
                cls = prefix_match(suffix, particle_prefixes)
            if cls:
                found[stem][(word, cls)] += count
            break
    result = {}
    for stem, forms in sorted(found.items()):
        ranked = sorted(forms.items(), key=lambda item: (-item[1], item[0][0]))
        kept = [(form, cls, count) for (form, cls), count in ranked
                if count >= 2][:MAX_FORMS_PER_STEM]
        if kept:
            result[stem] = kept
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--archive', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    morph = build(extract(args.archive), corpus_lines())
    forms = sum(len(rows) for rows in morph.values())
    args.output.write_text(json.dumps(morph, ensure_ascii=False, indent=2, sort_keys=True) + '\n',
                           encoding='utf-8', newline='\n')
    print(f'stems={len(morph)} forms={forms} bytes={args.output.stat().st_size}')


if __name__ == '__main__':
    main()
