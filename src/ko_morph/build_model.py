# Copyright 2026, the mozc-ko Authors.
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Build the standalone Korean morphology data from CC0 annotations."""

import argparse
from collections import Counter, defaultdict
from dataclasses import dataclass
from itertools import chain
import math
from pathlib import Path
import re
import struct
import unicodedata


@dataclass(frozen=True, order=True)
class Morph:
  lemma: str
  tag: str
  hanja: bool = False


@dataclass(frozen=True, order=True)
class Group:
  surface: str
  morphs: tuple[Morph, ...]


@dataclass(frozen=True)
class Sentence:
  domain: str
  line: int
  split: str
  words: tuple[tuple[Group, ...], ...]


def read_pos(path):
  labels = []
  for line in path.read_text(encoding='utf-8').splitlines():
    match = re.fullmatch(r'KO_POS\((\w+), (\w+)\)', line)
    if not match:
      raise ValueError(f'invalid POS line {line!r}')
    labels.append(match.groups())
  if (not labels or labels[0][0] != 'Boundary' or labels[-1][0] != 'UNK'
      or len(labels) >= 64):
    raise ValueError('invalid POS definition')
  if len(set(tag for tag, _ in labels)) != len(labels):
    raise ValueError('duplicate POS')
  return dict(labels)


def valid_text(value):
  return (value and len(value.encode('utf-8')) <= 255
          and value == unicodedata.normalize('NFC', value)
          and not any(c.isspace() or unicodedata.category(c) == 'Cc' for c in value))


def unescape(value):
  # Escape syntax characters (e.g. \u002C for a literal comma).
  return re.sub(r'\\u([0-9A-Fa-f]{4})', lambda m: chr(int(m[1], 16)), value)


def parse_word(text, pos, *, check_fusion=False):
  groups = []
  for group in text.split(','):
    surface, equal, expansion = group.partition('=')
    if not equal:
      expansion = surface
      surface = surface.partition(':')[0].removesuffix('!')
    surface = unescape(surface)
    morphs = []
    for item in expansion.split('+'):
      lemma, colon, tag = item.partition(':')
      hanja = lemma.endswith('!')
      lemma = unescape(lemma.removesuffix('!'))
      if not colon:
        tag = 'NNG'
      if (not valid_text(lemma) or tag not in pos or tag in ('Boundary', 'UNK')
          or (hanja and tag not in ('NNG', 'NNP', 'NNB'))):
        raise ValueError(f'invalid morpheme {item!r}')
      morphs.append(Morph(lemma, tag, hanja))
    if not valid_text(surface) or len(morphs) > 255 or (not equal and len(morphs) != 1):
      raise ValueError(f'invalid surface {surface!r}')
    if any(m.hanja for m in morphs) and (
        len(morphs) != 1 or morphs[0].lemma != surface
    ):
      raise ValueError(f'Hanja requires a replaceable noun span: {group!r}')
    if check_fusion and len(morphs) > 1 and surface == ''.join(m.lemma for m in morphs):
      raise ValueError(f'split unchanged morphemes into separate groups: {group!r}')
    groups.append(Group(surface, tuple(morphs)))
  return tuple(groups)


def surface(word):
  return ''.join(g.surface for g in word)


def read_annotations(paths, pos, corpus=None, *, check_fusion=False):
  if isinstance(paths, Path):
    paths = (paths,)
  originals = {}
  if corpus is not None:
    files = sorted(corpus.glob('[0-9][0-9]*.txt')) if isinstance(corpus, Path) else corpus
    for path in files:
      domain = path.name[:2]
      if domain in originals or not re.fullmatch(r'\d{2}', domain):
        raise ValueError(f'invalid or duplicate source domain: {path}')
      originals[domain] = path.read_text(encoding='utf-8').splitlines()
  seen_ids = set()
  seen_text = set()
  result = []
  rows = chain.from_iterable(p.read_text(encoding='utf-8').splitlines()
                             for p in paths)
  for row in rows:
    if not row or row.startswith('#'):
      continue
    key, annotation = row.split('|')
    domain, number, split = key.split()
    line = int(number)
    if (split not in ('train', 'test') or (domain, line) in seen_ids
        or not re.fullmatch(r'\d{2}', domain) or line < 1):
      raise ValueError(f'invalid or duplicate sentence id {key}')
    try:
      words = tuple(parse_word(w, pos, check_fusion=check_fusion)
                    for w in annotation.split())
      if any(not valid_text(surface(word)) for word in words):
        raise ValueError('word exceeds the model input limit')
    except ValueError as error:
      raise ValueError(f'{key.strip()}: {error}') from error
    sentence = ' '.join(map(surface, words))
    if not words or sentence in seen_text:
      raise ValueError(f'empty or duplicate sentence {key}')
    if corpus is not None:
      lines = originals.get(domain, ())
      if line > len(lines) or sentence != ' '.join(lines[line - 1].split()):
        raise ValueError(f'{key.strip()}: surface differs from source: {sentence}')
    seen_ids.add((domain, line))
    seen_text.add(sentence)
    result.append(Sentence(domain, line, split, words))
  return result


def cost(probability):
  return round(-100 * math.log(probability))


def connection_costs(bigrams, pos):
  """Return costs in Mozc's [previous rid][next lid] order."""
  coarse = defaultdict(Counter)
  row_totals = Counter()
  class_size = Counter(pos.values())
  for (rid, lid), count in bigrams.items():
    row_totals[rid] += count
    coarse[pos[rid]][pos[lid]] += count
  matrix = {}
  for rid, rid_class in pos.items():
    row = coarse[rid_class]
    total = sum(row.values())
    for lid, lid_class in pos.items():
      prior = (row[lid_class] + 1) / (total + len(class_size))
      prior /= class_size[lid_class]
      probability = (bigrams[rid, lid] + 5 * prior) / (row_totals[rid] + 5)
      matrix[rid, lid] = cost(probability)
  matrix['Boundary', 'Boundary'] = 0
  return matrix


def train(sentences, pos, hanja_nouns=()):
  bigrams = Counter()
  counts = Counter()
  for sentence in sentences:
    if sentence.split != 'train':
      continue
    for word in sentence.words:
      counts.update(word)
      tags = ['Boundary', *(m.tag for g in word for m in g.morphs), 'Boundary']
      bigrams.update(zip(tags, tags[1:]))
  if not counts:
    raise ValueError('training data is empty')
  for noun in hanja_nouns:
    if not valid_text(noun) or not re.fullmatch('[가-힣]+', noun):
      raise ValueError(f'invalid Hanja noun: {noun!r}')
    counts.setdefault(Group(noun, (Morph(noun, 'NNG', True),)), 1)
  matrix = connection_costs(bigrams, pos)
  totals = Counter()
  vocabulary = Counter()
  for group, count in counts.items():
    tag = group.morphs[0].tag
    totals[tag] += count
    vocabulary[tag] += 1
  lexicon = []
  for group in sorted(counts):
    lid = group.morphs[0].tag
    rid = group.morphs[-1].tag
    wcost = cost((counts[group] + 0.5) / (totals[lid] + 0.5 * vocabulary[lid]))
    wcost += sum(matrix[a.tag, b.tag] for a, b in zip(group.morphs, group.morphs[1:]))
    if wcost >= 30000:
      raise ValueError(f'word cost outside Mozc range: {group}')
    lexicon.append((group, lid, rid, wcost))
  return matrix, lexicon


def write_model(path, pos, matrix, lexicon):
  ids = dict(zip(pos, range(len(pos))))
  model = bytearray(struct.pack('<4sHI', b'KMO1', len(ids), len(lexicon)))
  for rid in pos:
    for lid in pos:
      model.extend(struct.pack('<H', matrix[rid, lid]))
  for group, lid, rid, wcost in lexicon:
    key = group.surface.encode('utf-8')
    model.extend(struct.pack('<BBBH', len(key), ids[lid], ids[rid], wcost))
    model.extend(key)
    model.append(len(group.morphs))
    for morph in group.morphs:
      lemma = morph.lemma.encode('utf-8')
      model.extend(struct.pack('<BBB', len(lemma), ids[morph.tag], morph.hanja))
      model.extend(lemma)
  path.write_bytes(model)


def export_mozc(directory, pos, matrix, lexicon):
  """Export ID, connection, and dictionary TSV generator inputs."""
  directory.mkdir(parents=True, exist_ok=True)
  ids = dict(zip(pos, range(len(pos))))
  (directory / 'id.def').write_text(
      ''.join(f'{i} {tag}\n' for tag, i in ids.items()), encoding='utf-8')
  (directory / 'connection.def').write_text(
      f'{len(ids)}\n' + ''.join(f'{matrix[r, l]}\n' for r in pos for l in pos),
      encoding='utf-8')
  # Keep each POS pair. Only analyses with identical TSV fields other than
  # cost can be combined here. KMO1 also keeps internal parts and Hanja flags.
  tokens = {}
  for group, lid, rid, wcost in lexicon:
    token = (group.surface, ids[lid], ids[rid])
    tokens[token] = min(tokens.get(token, wcost), wcost)
  (directory / 'dictionary.tsv').write_text(
      ''.join(f'{key}\t{lid}\t{rid}\t{wcost}\t{key}\n'
              for (key, lid, rid), wcost in sorted(tokens.items())), encoding='utf-8')
  package = Path(__file__).absolute().parent
  notices = (package / 'corpus/NOTICE',
             package.parent / 'ko_predict/corpus/cc0/authored/NOTICE')
  (directory / 'NOTICE').write_text(
      '\n\n'.join(path.read_text(encoding='utf-8').rstrip() for path in notices)
      + '\n', encoding='utf-8')


def main():
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument('--annotations', type=Path, nargs='+', required=True)
  parser.add_argument('--pos', type=Path, required=True)
  sources = parser.add_mutually_exclusive_group()
  sources.add_argument('--corpus', type=Path, help='Source domains directory')
  sources.add_argument('--source-files', type=Path, nargs='+',
                       help='Individual source domain files')
  parser.add_argument('--output', type=Path, required=True)
  parser.add_argument('--hanja-nouns', type=Path)
  parser.add_argument('--hanja-examples', type=Path)
  parser.add_argument('--export-mozc', type=Path)
  args = parser.parse_args()
  pos = read_pos(args.pos)
  sentences = read_annotations(args.annotations, pos, args.corpus or args.source_files,
                               check_fusion=True)
  nouns = set()
  if args.hanja_nouns:
    nouns.update(args.hanja_nouns.read_text(encoding='utf-8').split())
  if args.hanja_examples:
    nouns.update(line.split('\t')[0]
                 for line in args.hanja_examples.read_text(encoding='utf-8').splitlines()
                 if line and not line.startswith('#'))
  matrix, lexicon = train(sentences, pos, nouns)
  write_model(args.output, pos, matrix, lexicon)
  if args.export_mozc:
    export_mozc(args.export_mozc, pos, matrix, lexicon)


if __name__ == '__main__':
  main()
