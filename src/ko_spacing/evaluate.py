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


def dubeolsik(text):
  initial = ('r', 'R', 's', 'e', 'E', 'f', 'a', 'q', 'Q', 't', 'T', 'd',
             'w', 'W', 'c', 'z', 'x', 'v', 'g')
  vowel = ('k', 'o', 'i', 'O', 'j', 'p', 'u', 'P', 'h', 'hk', 'ho', 'hl',
           'y', 'n', 'nj', 'np', 'nl', 'b', 'm', 'ml', 'l')
  final = ('', 'r', 'R', 'rt', 's', 'sw', 'sg', 'e', 'f', 'fr', 'fa', 'fq',
           'ft', 'fx', 'fv', 'fg', 'a', 'q', 'qt', 't', 'T', 'd', 'w', 'c',
           'z', 'x', 'v', 'g')
  keys = []
  for char in text:
    lv, t = divmod(ord(char) - ord('가'), 28)
    l, v = divmod(lv, 21)
    keys.append(initial[l] + vowel[v] + final[t])
  return ''.join(keys)


def session_stress_lines(lines, target_syllables=160):
  """Concatenate held-out runs with explicit reference spaces."""
  runs = []
  length = 0
  for text, gaps in examples(lines, max_syllables=None):
    words = [text[0]]
    for char, gap in zip(text[1:], gaps, strict=True):
      if gap:
        words.append(' ')
      words.append(char)
    runs.append(''.join(words))
    length += len(text)
    if length >= target_syllables:
      yield ' '.join(runs)
      runs, length = [], 0
  if runs:
    yield ' '.join(runs)


def boundary_offsets(rendered):
  offset = 0
  result = set()
  for word in rendered.split()[:-1]:
    offset += len(word)
    result.add(offset)
  return result


def evaluate_session(binary, lines):
  cases = [(i, text, gaps) for i, line in enumerate(lines)
           for text, gaps in examples([line], max_syllables=None)]
  if not cases:
    raise ValueError('No scorable Hangul runs')
  keys = '\n'.join(f'{dubeolsik(text)}\t{"".join(map(str, gaps))}'
                   for _, text, gaps in cases) + '\n'
  output = subprocess.run(
      [str(binary.resolve())], input=keys.encode('ascii'),
      stdout=subprocess.PIPE, check=True,
  ).stdout.decode('utf-8')
  final_differences = [0] * len(lines)
  splits = joins = already_committed = 0
  assisted_edits = navigation = assisted_remaining = rollovers = churn = 0
  for (i, text, gaps), reply in zip(cases, output.splitlines(), strict=True):
    (committed, preedit, cuts, changed, edited_committed, edited_preedit,
     edit_keys, navigation_keys) = reply.split('\t')
    rendered = committed + preedit
    corrected = edited_committed + edited_preedit
    if rendered.replace(' ', '') != text or corrected.replace(' ', '') != text:
      raise ValueError(f'Dubeolsik round trip failed: {text!r} -> {rendered!r}')
    prediction = boundary_offsets(rendered)
    gold = {index for index, gap in enumerate(gaps, 1) if gap}
    missing, extra = gold - prediction, prediction - gold
    splits += len(missing)
    joins += len(extra)
    final_differences[i] += len(missing) + len(extra)
    committed_length = len(committed.replace(' ', ''))
    already_committed += sum(gap <= committed_length for gap in missing | extra)
    assisted_differences = gold ^ boundary_offsets(corrected)
    edited_length = len(edited_committed.replace(' ', ''))
    if any(gap > edited_length for gap in assisted_differences):
      raise ValueError(f'Correction sequence left editable errors in {text!r}')
    assisted_remaining += len(assisted_differences)
    assisted_edits += int(edit_keys)
    navigation += int(navigation_keys)
    rollovers += int(cuts)
    churn += int(changed)
  print(f'Held-out session: {len(lines)} sentences, {len(cases)} Hangul runs')
  print(f'  {sum(final_differences) / len(lines):.4f} final boundary differences per sentence '
        f'({splits} splits, {joins} joins, {already_committed} in committed prefixes)')
  print(f'  {final_differences.count(0)} sentences with the exact reference spacing')
  print(f'  {max(len(text) for _, text, _ in cases)} syllables in the longest run, '
        f'{rollovers} partial commits, {churn} preview boundary changes')
  print(f'  Simulated user: {assisted_edits} edit keys, {navigation} navigation keys, '
        f'{assisted_remaining} errors in committed prefixes')


def evaluate_respace(binary, lines):
  cases = list(examples(lines, max_syllables=None))
  if not cases:
    raise ValueError('No scorable Hangul runs')
  keys = '\n'.join(f'{dubeolsik(text)}\t{"".join(map(str, gaps))}'
                   for text, gaps in cases) + '\n'
  output = subprocess.run(
      [str(binary.resolve()), '--respace'], input=keys.encode('ascii'),
      stdout=subprocess.PIPE, check=True,
  ).stdout.decode('utf-8')
  wrong = 0
  exact = [0, 0]
  either = 0
  for (text, gaps), reply in zip(cases, output.splitlines(), strict=True):
    committed, *candidates = reply.split('\t')
    if (any(value.replace(' ', '') != text for value in [committed, *candidates])
        or len(candidates) > 2 or len(set([committed, *candidates])) != len(candidates) + 1):
      raise ValueError(f'Invalid reconversion of {text!r}: {reply!r}')
    gold = {index for index, gap in enumerate(gaps, 1) if gap}
    if boundary_offsets(committed) == gold:
      continue
    wrong += 1
    matched = [boundary_offsets(candidate) == gold for candidate in candidates]
    for index, hit in enumerate(matched):
      exact[index] += hit
    either += any(matched)
  print(f'Held-out reconversion: {len(lines)} sentences, {len(cases)} Hangul runs, '
        f'{wrong} runs with spacing errors after Enter')
  for label, count in [('First', exact[0]), ('Second', exact[1]),
                       ('Either', either)]:
    print(f'  {label}: {count}/{wrong} boundary repairs ({count / max(1, wrong):.2%})')


def main():
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument('benchmark_binary', type=Path)
  parser.add_argument('--session', action='store_true',
                      help='use the Korean no-space session benchmark')
  parser.add_argument('--respace', action='store_true',
                      help='measure exact candidate repairs after Enter in session mode')
  parser.add_argument('--held-out-file', type=Path,
                      help='use a UTF-8 sentence list for session evaluation')
  parser.add_argument('--long', action='store_true',
                      help='concatenate held-out runs for long-input stress testing')
  args = parser.parse_args()
  train, held_out, hard = read_corpus()
  if args.session:
    if args.held_out_file:
      held_out = [line for line in args.held_out_file.read_text(
          encoding='utf-8').splitlines() if line.strip() and not line.startswith('#')]
    if args.long:
      held_out = list(session_stress_lines(held_out))
    if args.respace:
      evaluate_respace(args.benchmark_binary, held_out)
    else:
      evaluate_session(args.benchmark_binary, held_out)
    return
  if args.held_out_file or args.long or args.respace:
    parser.error('--held-out-file, --long and --respace require --session')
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
