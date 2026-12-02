# Copyright 2026, the mozc-ko Authors.
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Select and compare a blind, source-aligned second annotation pass."""

import argparse
from collections import defaultdict
import hashlib
from pathlib import Path

from build_model import parse_word, read_annotations, read_pos, surface


def select(sentences):
  by_domain = defaultdict(list)
  for sentence in sentences:
    for i, word in enumerate(sentence.words, 1):
      key = (sentence.domain, sentence.line, i)
      by_domain[sentence.domain].append((key, word, sentence))
  quotas = {domain: len(rows) // 10 for domain, rows in by_domain.items()}
  remaining = (sum(map(len, by_domain.values())) + 9) // 10 - sum(quotas.values())
  priority = sorted(by_domain, key=lambda d: (-(len(by_domain[d]) % 10), d))
  for domain in priority[:remaining]:
    quotas[domain] += 1
  sample = []
  for domain, rows in by_domain.items():
    def order(row):
      key = '/'.join(map(str, row[0]))
      return hashlib.sha256(f'ko-morph-review-v1/{key}'.encode()).digest()
    sample.extend(sorted(rows, key=order)[:quotas[domain]])
  return sorted(sample)


def read_review(path, pos):
  review = {}
  for row in path.read_text(encoding='utf-8').splitlines():
    if not row or row.startswith('#'):
      continue
    key, word = row.split('|')
    domain, line, index = key.split()
    key = (domain, int(line), int(index))
    if key in review:
      raise ValueError(f'duplicate review {key}')
    review[key] = parse_word(word.strip(), pos)
  return review


def spans(word):
  result = set()
  offset = 0
  for group in word:
    end = offset + len(group.surface)
    if group.morphs[0].hanja:
      result.add((offset, end))
    offset = end
  return result


def main():
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument('--annotations', type=Path, required=True)
  parser.add_argument('--pos', type=Path, required=True)
  parser.add_argument('--review', type=Path)
  args = parser.parse_args()
  pos = read_pos(args.pos)
  sample = select(read_annotations(args.annotations, pos))
  if not args.review:
    for (domain, line, index), word, sentence in sample:
      context = ' '.join(map(surface, sentence.words))
      print(f'{domain} {line} {index} | {surface(word)} | {context}')
    return
  review = read_review(args.review, pos)
  if review.keys() != {key for key, _, _ in sample}:
    raise ValueError('review does not cover the selected sample')
  exact = hanja = 0
  for key, word, _ in sample:
    second = review[key]
    if surface(word) != surface(second):
      raise ValueError(f'review surface differs at {key}')
    exact += word == second
    hanja += spans(word) == spans(second)
    if word != second:
      print(f'{key}: {word!r} -> {second!r}')
  print(f'Exact analysis agreement: {exact}/{len(sample)}')
  print(f'Hanja span agreement: {hanja}/{len(sample)}')


if __name__ == '__main__':
  main()
