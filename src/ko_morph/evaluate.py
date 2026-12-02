# Copyright 2026, the mozc-ko Authors.
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

"""Score top-ranked lemma/POS sequences and Hanja candidate spans."""

import argparse
import hashlib
import importlib.metadata
import math
from pathlib import Path
import random
import subprocess
from tempfile import TemporaryDirectory
from time import perf_counter_ns
from typing import NamedTuple

from build_model import read_annotations, read_pos, surface, train, write_model


OUT_OF_DOMAIN = frozenset(('06', '14', '22', '29'))


def split_corpus(corpus, split):
  training = [sentence for sentence in corpus if sentence.split == 'train']
  if split == 'fixed':
    return training, [sentence for sentence in corpus if sentence.split == 'test']
  # Match the review's 93-sentence split, excluding the original cost-tuning
  # sample from the evaluation as well as all original fixed-test sentences.
  held_out = [sentence for sentence in training
              if sentence.domain in OUT_OF_DOMAIN and hashlib.sha256(
                  f'{sentence.domain}:{sentence.line}'.encode('ascii')).digest()[0] >= 26]
  return ([sentence for sentence in training if sentence.domain not in OUT_OF_DOMAIN],
          held_out)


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


class Counts(NamedTuple):
  words: int
  unknown: int
  morph_match: int
  morph_pred: int
  morph_gold: int
  exact: int
  positive_exact: int
  positive: int
  span_match: int
  span_pred: int
  span_gold: int


def score_word(gold, prediction):
  ref, ref_spans = gold
  hyp, hyp_spans = prediction
  exact = ref_spans == hyp_spans
  return Counts(1, any(tag == 'UNK' for _, tag in hyp),
                ordered_matches(ref, hyp), len(hyp), len(ref), exact,
                bool(ref_spans) and exact, bool(ref_spans),
                len(ref_spans & hyp_spans), len(hyp_spans), len(ref_spans))


def total_counts(rows):
  return Counts(*(sum(column) for column in zip(*rows)))


def rates(counts):
  return (f1(counts.morph_match, counts.morph_pred, counts.morph_gold),
          counts.exact / counts.words,
          counts.positive_exact / counts.positive if counts.positive else math.nan,
          f1(counts.span_match, counts.span_pred, counts.span_gold))


def report(name, rows, times=None):
  if not rows:
    print(f'{name}: no eojeols')
    return
  c = total_counts(rows)
  morph, exact, positive, spans = rates(c)
  positive_rate = f' = {positive:.2%}' if c.positive else ''
  print(f'{name}: {c.words} eojeols, {c.unknown} with UNK, '
        f'lemma+POS F1 {morph:.2%} '
        f'({c.morph_match} matches / {c.morph_pred} predicted / {c.morph_gold} gold); '
        f'Hanja exact {c.exact}/{c.words} = {exact:.2%}, '
        f'positive exact {c.positive_exact}/{c.positive}{positive_rate}; '
        f'span F1 {spans:.2%} '
        f'({c.span_match} matches / {c.span_pred} predicted / {c.span_gold} gold)')
  if times:
    p95 = sorted(times)[math.ceil(len(times) * .95) - 1] / 1000
    print(f'  p95 {p95:.2f} us ({len(times)} calls)')


def interval(values):
  ordered = sorted(value for value in values if not math.isnan(value))
  if not ordered:
    return '[NA]'
  last = len(ordered) - 1
  return f'[{ordered[round(last * .025)]:.2%}, {ordered[round(last * .975)]:.2%}]'


def report_intervals(results, sentence_lengths, repeats):
  if not repeats:
    return
  totals_by_sentence = []
  for _, counts in results:
    offset = 0
    totals = []
    for length in sentence_lengths:
      totals.append(total_counts(counts[offset:offset + length]))
      offset += length
    totals_by_sentence.append(totals)
  rng = random.Random(212730)
  samples = [[] for _ in results]
  for _ in range(repeats):
    indices = rng.choices(range(len(sentence_lengths)), k=len(sentence_lengths))
    for totals, scores in zip(totals_by_sentence, samples, strict=True):
      scores.append(rates(total_counts([totals[i] for i in indices])))
  print(f'95% sentence-bootstrap intervals ({repeats} draws, seed 212730)')
  labels = ('lemma+POS F1', 'Hanja exact', 'positive exact', 'span F1')
  for (name, _), scores in zip(results, samples, strict=True):
    print(f'  {name}: ' + '; '.join(f'{label} {interval(values)}'
          for label, values in zip(labels, zip(*scores), strict=True)))
  if len(samples) == 2:
    difference = interval(first[0] - second[0]
                          for first, second in zip(*samples, strict=True))
    print(f'  KMO1 − Kiwi paired lemma+POS F1 difference: {difference}')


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


def evaluate_split(name, training, held_out, pos, model, args):
  train_words = [word for sentence in training for word in sentence.words]
  test = [word for sentence in held_out for word in sentence.words]
  if not training or not test:
    raise ValueError(f'{name} evaluation requires training and held-out words')
  known_surfaces = set(map(surface, train_words))
  known_morphs = {(m.lemma, m.tag) for word in train_words for g in word for m in g.morphs}
  known_nouns = {(m.lemma, m.tag) for word in train_words for g in word for m in g.morphs
                 if m.hanja}
  inputs = list(map(surface, test))
  gold = list(map(gold_analysis, test))
  print(f'{name}: {len(training)} train sentences / {len(train_words)} eojeols, '
        f'{len(held_out)} held-out sentences / {len(test)} eojeols, '
        f'KMO1 {model.stat().st_size} bytes')
  negative = sum(not spans for _, spans in gold)
  print(f'  Empty Hanja-span baseline: {negative}/{len(test)} = {negative / len(test):.2%}')
  cohorts = {
      'seen surface': [i for i, word in enumerate(inputs) if word in known_surfaces],
      'unseen surface': [i for i, word in enumerate(inputs) if word not in known_surfaces],
      'contains unseen lemma+POS':
          [i for i, (morphs, _) in enumerate(gold) if not known_morphs.issuperset(morphs)],
  }
  results = []

  def report_analyzer(analyzer, predictions, times):
    scores = [score_word(ref, hyp) for ref, hyp in zip(gold, predictions, strict=True)]
    results.append((analyzer, scores))
    report(analyzer, scores, times)
    for label, indices in cohorts.items():
      report(f'  {label}', [scores[i] for i in indices])

  report_analyzer('KMO1', *run_native(args.program, model, inputs, args.repeats))
  if args.kiwi:
    report_analyzer('Kiwi + train Hanja lookup',
                    *run_kiwi(inputs, known_nouns, pos, args.repeats))
  report_intervals(results, [len(s.words) for s in held_out], args.bootstrap)


def main():
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument('--annotations', required=True, nargs='+', type=Path)
  parser.add_argument('--pos', required=True, type=Path)
  parser.add_argument('--program', required=True, type=Path)
  parser.add_argument('--model', type=Path, help='Optional prebuilt model for the fixed split')
  parser.add_argument('--split', choices=('fixed', 'out-of-domain', 'both'), default='fixed')
  parser.add_argument('--repeats', type=int, default=40)
  parser.add_argument('--bootstrap', type=int, default=20000)
  parser.add_argument('--kiwi', action='store_true')
  args = parser.parse_args()
  if args.repeats < 1 or args.bootstrap < 0:
    parser.error('repeats must be positive and bootstrap draws must be nonnegative')
  if args.split == 'out-of-domain' and args.model:
    parser.error('out-of-domain evaluation always retrains its model')
  pos = read_pos(args.pos)
  corpus = read_annotations(args.annotations, pos, check_fusion=True)
  if args.kiwi:
    kiwi_model = importlib.metadata.distribution('kiwipiepy_model')
    size = sum(kiwi_model.locate_file(p).stat().st_size for p in kiwi_model.files
               if p.parts[0] == 'kiwipiepy_model')
    print(f'Kiwi {importlib.metadata.version("kiwipiepy")}, '
          f'model {kiwi_model.version}, installed model package {size} bytes')
  splits = ('fixed', 'out-of-domain') if args.split == 'both' else (args.split,)
  with TemporaryDirectory() as tmp:
    for name in splits:
      training, held_out = split_corpus(corpus, name)
      if name == 'fixed' and args.model:
        model = args.model
      else:
        model = Path(tmp) / f'{name}.bin'
        write_model(model, pos, *train(training, pos))
      evaluate_split(name, training, held_out, pos, model, args)


if __name__ == '__main__':
  main()
