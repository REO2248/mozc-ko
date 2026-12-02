# Copyright 2026, the mozc-ko Authors.
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Score a standalone model, optionally comparing a local Kiwi installation."""

import argparse
from collections import Counter
import importlib.metadata
import math
from pathlib import Path
import subprocess
from time import perf_counter_ns

from build_model import read_annotations, read_pos, surface


def gold_analysis(word):
  tags, spans = [], set()
  begin = 0
  for group in word:
    end = begin + len(group.surface.encode('utf-8'))
    for morph in group.morphs:
      tags.append((morph.lemma, morph.tag))
      if morph.hanja:
        spans.add((begin, end))
    begin = end
  return tags, spans


def ordered_matches(gold, predicted):
  """Longest common subsequence of (lemma, POS) pairs within an eojeol."""
  counts = [0] * (len(predicted) + 1)
  for ref in gold:
    previous = 0
    for i, hyp in enumerate(predicted, 1):
      current = counts[i]
      counts[i] = previous + 1 if ref == hyp else max(current, counts[i - 1])
      previous = current
  return counts[-1]


def f1(matched, predicted, gold):
  return 2 * matched / (predicted + gold) if predicted + gold else 0


def report(name, gold, predictions, times):
  morph_matches = morph_ref = morph_hyp = span_matches = span_ref = span_hyp = 0
  exact = positive_exact = positive = unknown = 0
  for (ref, ref_spans), (hyp, hyp_spans) in zip(gold, predictions, strict=True):
    morph_matches += ordered_matches(ref, hyp)
    morph_ref += len(ref)
    morph_hyp += len(hyp)
    span_matches += len(ref_spans & hyp_spans)
    span_ref += len(ref_spans)
    span_hyp += len(hyp_spans)
    exact += ref_spans == hyp_spans
    positive_exact += bool(ref_spans) and ref_spans == hyp_spans
    positive += bool(ref_spans)
    unknown += any(tag == 'UNK' for _, tag in hyp)
  p95 = sorted(times)[math.ceil(len(times) * .95) - 1] / 1000
  print(f'{name}: {len(gold)} eojeols, {unknown} with UNK, '
        f'morpheme F1 {f1(morph_matches, morph_hyp, morph_ref):.2%} '
        f'({morph_matches} matches / {morph_hyp} predicted / {morph_ref} gold); '
        f'Hanja exact {exact}/{len(gold)} = {exact / len(gold):.2%}, '
        f'positive exact {positive_exact}/{positive}; '
        f'span F1 {f1(span_matches, span_hyp, span_ref):.2%} '
        f'({span_matches} matches / {span_hyp} predicted / {span_ref} gold); '
        f'p95 {p95:.2f} us ({len(times)} calls)')


def run_native(program, model, words, repeats):
  # Burn in with a full pass over the same workload. Parsing and I/O are
  # outside the timed region in the native driver.
  output = subprocess.run([program, model],
                          input=('\n'.join(words * (repeats + 1)) + '\n').encode(),
                          capture_output=True, check=True).stdout.decode()
  lines = output.splitlines()[len(words):]
  if len(lines) != len(words) * repeats:
    raise ValueError('native driver returned a different number of analyses')
  times = []
  predictions = []
  for i, line in enumerate(lines):
    time, *fields = line.split('\t')
    times.append(int(time))
    if i >= len(words):
      continue
    tags, spans = [], set()
    for begin, end, tag, hanja, lemma in zip(
        *(iter(fields),) * 5, strict=True
    ):
      tags.append((lemma, tag))
      if hanja == '1':
        spans.add((int(begin), int(end)))
    predictions.append((tags, spans))
  return predictions, times


def run_kiwi(words, known_nouns, pos, repeats):
  from kiwipiepy import Kiwi  # Optional local benchmark dependency.

  analyzer = Kiwi(num_workers=1)
  for word in words:
    analyzer.tokenize(word)
  predictions = []
  times = []
  coda = 'ㄱㄲㄳㄴㄵㄶㄷㄹㄺㄻㄼㄽㄾㄿㅀㅁㅂㅄㅅㅆㅇㅈㅊㅋㅌㅍㅎ'
  mapping = str.maketrans({chr(0x11A8 + i): c for i, c in enumerate(coda)})
  for repeat in range(repeats):
    for word in words:
      start = perf_counter_ns()
      tokens = analyzer.tokenize(word)
      times.append(perf_counter_ns() - start)
      if repeat != 0:
        continue
      tags, spans = [], set()
      for token in tokens:
        tag = token.tag.split('-')[0]
        if tag in ('SSO', 'SSC', 'SC', 'SE', 'SO', 'SW'):
          tag = 'SY'
        tag = tag if tag in pos else 'UNK'
        lemma = token.form.translate(mapping)
        tags.append((lemma, tag))
        if (lemma, tag) in known_nouns and word[token.start:token.end] == lemma:
          spans.add((len(word[:token.start].encode()),
                     len(word[:token.end].encode())))
      predictions.append((tags, spans))
  return predictions, times


def main():
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument('--annotations', required=True, nargs='+', type=Path)
  for option in ('pos', 'model', 'program'):
    parser.add_argument(f'--{option}', required=True, type=Path)
  parser.add_argument('--repeats', type=int, default=40)
  parser.add_argument('--kiwi', action='store_true')
  args = parser.parse_args()
  pos = read_pos(args.pos)
  corpus = read_annotations(args.annotations, pos)
  words_by_split = Counter()
  test = []
  known_nouns = set()
  for sentence in corpus:
    words_by_split[sentence.split] += len(sentence.words)
    if sentence.split == 'test':
      test.extend(sentence.words)
    else:
      for word in sentence.words:
        known_nouns.update((m.lemma, m.tag) for g in word for m in g.morphs
                           if m.hanja)
  if not test or args.repeats < 1:
    raise ValueError('evaluation requires held-out words and a positive repeat count')
  inputs = list(map(surface, test))
  gold = list(map(gold_analysis, test))
  print(f'{len(corpus)} sentences, {len({s.domain for s in corpus})} domains, '
        f'{words_by_split["train"]} train, {len(test)} test, '
        f'KMO1 {args.model.stat().st_size} bytes')
  report('KMO1', gold, *run_native(args.program, args.model, inputs, args.repeats))
  if args.kiwi:
    model = importlib.metadata.distribution('kiwipiepy_model')
    model_bytes = sum(model.locate_file(p).stat().st_size for p in model.files
                      if p.parts[0] == 'kiwipiepy_model')
    print(f'Kiwi {importlib.metadata.version("kiwipiepy")}, '
          f'model {model.version}, installed model package {model_bytes} bytes')
    report('Kiwi + train Hanja lookup', gold,
           *run_kiwi(inputs, known_nouns, pos, args.repeats))


if __name__ == '__main__':
  main()
