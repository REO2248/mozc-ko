"""Measure boundary precision, recall and F1 using the C++ spacing executable."""

import argparse
from dataclasses import dataclass
from pathlib import Path
import re
import subprocess

from train import RUN, examples, read_corpus


@dataclass
class Counts:
  tp: int = 0
  fp: int = 0
  fn: int = 0

  def add(self, gold, prediction):
    self.tp += len(gold & prediction)
    self.fp += len(prediction - gold)
    self.fn += len(gold - prediction)

  def __str__(self):
    precision = self.tp / max(1, self.tp + self.fp)
    recall = self.tp / max(1, self.tp + self.fn)
    f1 = 2 * self.tp / max(1, 2 * self.tp + self.fp + self.fn)
    return (f'P={precision:.4f} R={recall:.4f} F1={f1:.4f} '
            f'(TP={self.tp}, FP={self.fp}, FN={self.fn})')


def evaluate(binary, label, cases, training_runs):
  if not cases:
    print(f'{label}: no cases to score')
    return
  inputs = '\n'.join(text for text, _, _ in cases) + '\n'
  output = subprocess.run(
      [str(binary.resolve()), '--batch'],
      input=inputs.encode('utf-8'),
      stdout=subprocess.PIPE,
      check=True,
  ).stdout.decode('ascii')
  model, baseline = Counts(), Counts()
  gap_count = 0
  seen = 0
  for (text, gaps, scored), reply in zip(cases, output.splitlines(), strict=True):
    offsets = [int(value) for value in reply.split()]
    if offsets != sorted(set(offsets)) or any(
        offset % 3 != 0 or not 0 < offset < len(text) * 3 for offset in offsets
    ):
      raise ValueError(f'Invalid suggestions for {text!r}: {offsets}')
    gold = {i for i, gap in enumerate(gaps, 1) if gap} & scored
    model.add(gold, {offset // 3 for offset in offsets} & scored)
    baseline.add(gold, set(range(3, len(text), 3)) & scored)
    gap_count += len(scored)
    seen += text in training_runs
  print(f'{label}: {len(cases)} runs, {gap_count} gaps, '
        f'{seen} exact unspaced runs also in training')
  print(f'  C++ model:           {model}')
  print(f'  Every 3 syllables:   {baseline}')


def all_gaps(lines):
  return [(text, gaps, set(range(1, len(text)))) for text, gaps in examples(lines)]


def annotated_gaps(hard):
  """Score only gaps whose two adjacent syllables lie inside the expression."""
  for _, expression, line in hard:
    spans = [match.span() for match in re.finditer(re.escape(expression), line)]
    if not spans:
      raise ValueError(f'Annotated expression missing from sentence: {expression!r}')
    for match in RUN.finditer(line):
      positions = [i for i in range(*match.span()) if line[i] != ' ']
      for text, gaps in examples([match.group()]):
        scored = {
            i for i in range(1, len(positions))
            if any(start <= positions[i - 1] and positions[i] < end
                   for start, end in spans)
        }
        if scored:
          yield text, gaps, scored


def main():
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument('benchmark_binary', type=Path)
  args = parser.parse_args()
  train, held_out, hard = read_corpus()
  training_runs = {text for text, _ in examples(train)}
  print(f'Held-out source lines: {len(held_out)}; hard case rows: {len(hard)}')
  evaluate(args.benchmark_binary, 'Held-out domains', all_gaps(held_out),
           training_runs)
  evaluate(args.benchmark_binary, 'Hard-case sentences',
           all_gaps(line for _, _, line in hard), training_runs)
  evaluate(args.benchmark_binary, 'Hard-case annotated expressions',
           list(annotated_gaps(hard)), training_runs)


if __name__ == '__main__':
  main()
