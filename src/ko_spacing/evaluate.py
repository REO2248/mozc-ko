"""Measure Korean spacing quality, streaming decisions and calibration."""

import argparse
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path
import re
import subprocess

from train import RUN, examples, read_corpus

SPACE_REQUIRED = 'S'
JOIN_REQUIRED = 'J'
BOTH_ALLOWED = 'B'
STYLE_DEPENDENT = 'D'
FLEXIBLE_RULES = {'47', '49', '50'}
K_VALUES = (0, 1, 2, 3, 5, 8, None)


@dataclass
class Counts:
  tp: int = 0
  fp: int = 0
  fn: int = 0
  tn: int = 0

  def add(self, gold, prediction):
    self.tp += len(gold & prediction)
    self.fp += len(prediction - gold)
    self.fn += len(gold - prediction)

  def add_binary(self, gold, prediction):
    self.tp += bool(gold and prediction)
    self.fp += bool((not gold) and prediction)
    self.fn += bool(gold and not prediction)
    self.tn += bool((not gold) and (not prediction))

  def values(self):
    precision = self.tp / max(1, self.tp + self.fp)
    recall = self.tp / max(1, self.tp + self.fn)
    f1 = 2 * self.tp / max(1, 2 * self.tp + self.fp + self.fn)
    return precision, recall, f1

  def __str__(self):
    precision, recall, f1 = self.values()
    return (f'P={precision:.4f} R={recall:.4f} F1={f1:.4f} '
            f'(TP={self.tp}, FP={self.fp}, FN={self.fn}, TN={self.tn})')

  def false_space_rate(self):
    return self.fp / max(1, self.fp + self.tn)


@dataclass
class GapCase:
  text: str
  gaps: list[int]
  scored: set[int]
  source: int
  rule: str = ''
  expression: str = ''
  line: str = ''
  flexible: set[int] = field(default_factory=set)


def gold_labels(case):
  """Return SPACE/JOIN/BOTH/STYLE labels for each 1-based gap position."""
  labels = {}
  for index, gap in enumerate(case.gaps, 1):
    labels[index] = SPACE_REQUIRED if gap else JOIN_REQUIRED
  if case.rule in FLEXIBLE_RULES:
    for index in case.flexible & case.scored:
      labels[index] = BOTH_ALLOWED
  return labels


def strict_positions(labels):
  return {index for index, label in labels.items()
          if label in {SPACE_REQUIRED, JOIN_REQUIRED}}


def eojeol_spans(length, boundaries):
  spans = []
  start = 0
  for end in sorted(boundaries) + [length]:
    spans.append((start, end))
    start = end
  return set(spans)


def evaluate(binary, label, cases, training_runs):
  if not cases:
    print(f'{label}: no cases to score')
    return None
  inputs = '\n'.join(case.text for case in cases) + '\n'
  output = subprocess.run(
      [str(binary.resolve()), '--batch'],
      input=inputs.encode('utf-8'),
      stdout=subprocess.PIPE,
      check=True,
  ).stdout.decode('ascii')
  model, baseline, eojeol = Counts(), Counts(), Counts()
  flexible_counts = {BOTH_ALLOWED: [0, 0], STYLE_DEPENDENT: [0, 0]}
  gap_count = strict_gap_count = seen = 0
  exact_sources = defaultdict(lambda: True)
  sources = set()
  predictions = []
  for case, reply in zip(cases, output.splitlines(), strict=True):
    offsets = [int(value) for value in reply.split()]
    if offsets != sorted(set(offsets)) or any(
        offset % 3 != 0 or not 0 < offset < len(case.text) * 3
        for offset in offsets):
      raise ValueError(f'Invalid suggestions for {case.text!r}: {offsets}')
    prediction = {offset // 3 for offset in offsets}
    labels = gold_labels(case)
    positions = strict_positions(labels) & case.scored
    gold = {index for index in positions if labels[index] == SPACE_REQUIRED}
    for index in positions:
      model.add_binary(index in gold, index in prediction)
      baseline.add_binary(index in gold,
                          index in set(range(3, len(case.text), 3)))
    for kind in flexible_counts:
      flexible = {index for index, value in labels.items()
                  if value == kind and index in case.scored}
      flexible_counts[kind][0] += len(flexible)
      flexible_counts[kind][1] += len(flexible & prediction)
    reference = {index for index, gap in enumerate(case.gaps, 1) if gap}
    exact_sources[case.source] &= prediction == reference
    sources.add(case.source)
    predictions.append((case, prediction, reference))
    gold_spans = eojeol_spans(len(case.text), reference)
    prediction_spans = eojeol_spans(len(case.text), prediction)
    correct = len(gold_spans & prediction_spans)
    eojeol.tp += correct
    eojeol.fp += len(prediction_spans) - correct
    eojeol.fn += len(gold_spans) - correct
    gap_count += len(case.scored)
    strict_gap_count += len(positions)
    seen += case.text in training_runs
  exact = sum(exact_sources[source] for source in sources)
  print(f'{label}: {len(cases)} runs, {gap_count} gaps, '
        f'{strict_gap_count} strict gaps, '
        f'{seen} exact unspaced runs also in training')
  print(f'  C++ model strict:    {model}')
  print(f'  Every 3 syllables:   {baseline}')
  print(f'  Eojeol spans:        {eojeol}')
  print(f'  False-space insertion rate: {model.false_space_rate():.4f}')
  print(f'  Sentence exact match: {exact}/{len(sources)} '
        f'({exact / max(1, len(sources)):.4f})')
  for kind, name in [(BOTH_ALLOWED, 'Both-allowed'),
                     (STYLE_DEPENDENT, 'Style-dependent')]:
    total, spaces = flexible_counts[kind]
    print(f'  {name}: {total} gaps, predicted space in {spaces} '
          f'({spaces / max(1, total):.4f})')
  return predictions


def analyze_batches(binary, texts):
  inputs = '\n'.join(texts) + '\n'
  output = subprocess.run(
      [str(binary.resolve()), '--analyze-batch'],
      input=inputs.encode('utf-8'),
      stdout=subprocess.PIPE,
      check=True,
  ).stdout.decode('ascii')
  result = {}
  for text, reply in zip(texts, output.splitlines(), strict=True):
    decisions = {}
    for token in reply.split():
      offset, space, decided, confidence, error = map(int, token.split(':'))
      decisions[offset // 3] = (bool(space), bool(decided), confidence, error)
    result[text] = decisions
  return result


def analyze_prefixes(binary, cases):
  prefixes = set()
  for case in cases:
    for end in range(2, len(case.text) + 1):
      prefixes.add(case.text[:end])
  return analyze_batches(binary, sorted(prefixes))


def evaluate_k_curve(label, cases, analysis):
  print(f'  Right-context boundary quality for {label}:')
  for k in K_VALUES:
    counts = Counts()
    for case in cases:
      labels = gold_labels(case)
      positions = strict_positions(labels) & case.scored
      for position in positions:
        end = len(case.text) if k is None else min(
            len(case.text), position + 1 + k)
        row = analysis[case.text[:end]].get(position)
        if row is None:
          raise ValueError('Missing analysis row for a Hangul gap')
        space, _, _, _ = row
        counts.add_binary(labels[position] == SPACE_REQUIRED, space)
    precision, recall, f1 = counts.values()
    name = 'inf' if k is None else str(k)
    print(f'    k={name}: P={precision:.4f} R={recall:.4f} F1={f1:.4f} '
          f'false-space={counts.false_space_rate():.4f}')


def evaluate_numeric_units(binary, hard):
  """Report Arabic-numeral unit gaps separately as style-dependent labels."""
  cases = []
  for rule, expression, _ in hard:
    if rule != '43' or not re.search(r'\d', expression):
      continue
    compact = expression.replace(' ', '')
    boundaries = [match.start() + 1
                  for match in re.finditer(r'\d[가-힣]', compact)]
    if boundaries:
      cases.append((compact, boundaries))
  if not cases:
    print('  Arabic-numeral unit gaps: none annotated')
    return
  output = subprocess.run(
      [str(binary.resolve()), '--batch'],
      input=('\n'.join(text for text, _ in cases) + '\n').encode('utf-8'),
      stdout=subprocess.PIPE,
      check=True,
  ).stdout.decode('ascii')
  total = spaces = 0
  for (text, boundaries), reply in zip(cases, output.splitlines(), strict=True):
    offsets = {int(value) for value in reply.split()}
    byte_positions = []
    chars = 0
    for index, char in enumerate(text):
      if index in boundaries:
        byte_positions.append(chars)
      chars += len(char.encode('utf-8'))
    total += len(byte_positions)
    spaces += len(set(byte_positions) & offsets)
  print(f'  Arabic-numeral unit gaps (style-dependent): {total}, '
        f'model inserted space in {spaces} ({spaces / max(1, total):.4f})')


def evaluate_replay_policy(cases, analysis, threshold=1, max_right=3):
  """Replay streaming no-space input at syllable-completion boundaries."""
  def simulate(policy):
    latency = []
    flicker = 0
    first_wrong = final_wrong = decided = boundaries = 0
    for case in cases:
      text = case.text
      cumulative = [0]
      for syllable in text:
        cumulative.append(cumulative[-1] + len(dubeolsik(syllable)))
      labels = gold_labels(case)
      for position in sorted(strict_positions(labels) & case.scored):
        boundaries += 1
        states = []
        for end in range(position + 1, len(text) + 1):
          row = analysis[text[:end]].get(position)
          if row is None:
            continue
          space, _, _, calibrated_error = row
          right = end - (position + 1)
          if policy == 'fixed5':
            is_decided = right >= 5
          else:
            is_decided = (right >= max_right or
                          calibrated_error <= threshold)
          if is_decided:
            states.append((end, space))
        if not states:
          continue
        decided += 1
        first_end, first_label = states[0]
        latency.append(cumulative[first_end] - cumulative[position + 1])
        flicker += sum(states[index][1] != states[index - 1][1]
                       for index in range(1, len(states)))
        gold = labels[position] == SPACE_REQUIRED
        first_wrong += first_label != gold
        final_wrong += states[-1][1] != gold
    return {
        'latency': sum(latency) / max(1, len(latency)),
        'flicker': flicker / max(1, boundaries),
        'first_wrong': first_wrong / max(1, decided),
        'final_wrong': final_wrong / max(1, decided),
        'decided': decided / max(1, boundaries),
    }

  print('  No-space streaming replay:')
  for policy, name in [('fixed5', 'before fixed k=5'),
                       ('calibrated', 'calibrated confidence')]:
    row = simulate(policy)
    print(f'    {name}: decision latency {row["latency"]:.2f} keys, '
          f'flicker {row["flicker"]:.4f}/boundary, '
          f'wrong-stable first {row["first_wrong"]:.4f}, '
          f'final {row["final_wrong"]:.4f}, '
          f'decided {row["decided"]:.4f}')


def annotation_sets(line, expression):
  """Yield gap positions whose adjacent syllables lie inside an expression."""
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
      flexible = {
          i for i in scored
          if any(start <= positions[i - 1] and positions[i] < end and
                 ' ' in line[positions[i - 1] + 1:positions[i]]
                 for start, end in spans)
      }
      if scored:
        yield text, gaps, scored, flexible


def cases_from_lines(lines):
  result = []
  for source, line in enumerate(lines):
    for text, gaps in examples([line]):
      result.append(GapCase(text, gaps, set(range(1, len(text))), source,
                            line=line))
  return result


def hard_cases(hard):
  result = []
  for source, (rule, expression, line) in enumerate(hard):
    flexible = dict()
    for text, _, scored, flexible_only in annotation_sets(line, expression):
      flexible[text] = flexible_only
    for text, gaps in examples([line]):
      result.append(GapCase(text, gaps, set(range(1, len(text))), source,
                            rule, expression, line,
                            flexible.get(text, set())))
  return result


def annotated_gaps(hard):
  """Score only gaps whose two adjacent syllables lie inside the expression."""
  for source, (rule, expression, line) in enumerate(hard):
    for text, gaps, scored, flexible in annotation_sets(line, expression):
      yield GapCase(text, gaps, scored, source, rule, expression, line,
                    flexible)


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
  held_cases = cases_from_lines(held_out)
  hard_sentence_cases = hard_cases(hard)
  annotated_cases = list(annotated_gaps(hard))
  evaluate(args.benchmark_binary, 'Held-out domains', held_cases,
           training_runs)
  evaluate(args.benchmark_binary, 'Hard-case sentences',
           hard_sentence_cases, training_runs)
  evaluate(args.benchmark_binary, 'Hard-case annotated expressions',
           annotated_cases, training_runs)
  analysis = analyze_prefixes(args.benchmark_binary, held_cases)
  evaluate_k_curve('held-out domains', held_cases, analysis)
  evaluate_replay_policy(held_cases, analysis)
  evaluate_numeric_units(args.benchmark_binary, hard)


if __name__ == '__main__':
  main()
