"""Train the quantized two-state Korean word-spacing model using CPython 3.14.0."""

import argparse
from array import array
import hashlib
from pathlib import Path
import random
import re
import struct
import sys

from spacing_dictionary import Dictionary, ENDING, PARTICLE


HERE = Path(__file__).resolve().parent
CORPUS = HERE.parent / 'ko_predict/corpus/cc0/authored'
# Split whole domains at a fixed interval across the numbered corpus.
HELD_OUT = frozenset({5, 10, 15, 20, 25, 30, 34})
CORPUS_SHA256 = 'b4f2eab43b2cd32790b69a513d2d74e182f33bfd3d41784342b9efe2eb033557'
EXTERNAL = HERE.parent / 'ko_predict/corpus/external'
EXTERNAL_SHA256 = '38d8f50c267d61654d1b384a6b2fb88e4bb1100d1470615f538ef4b7e4579f30'
DICTIONARY = HERE / 'dict.bin'
DICTIONARY_SHA256 = 'a1f18b3fff71925c0e6b0559c6cd8b4f177922603555bef020253ae9f94e5f15'
MAX_SYLLABLES = 64
TABLE_SIZE = 1 << 18
SCALE = 8
SEED = 724
EPOCHS = 8
RUN = re.compile(r'[가-힣]+(?: +[가-힣]+)*')


def read_corpus():
  """Read and pin both the training and the evaluation text."""
  domains = sorted((CORPUS / 'domains').glob('*.txt'))
  spacing = [CORPUS / 'spacing.tsv', *sorted((CORPUS / 'spacing.d').glob('*.tsv'))]
  digest = hashlib.sha256()
  contents = {}
  for path in domains + spacing:
    content = path.read_text(encoding='utf-8')
    digest.update(path.relative_to(CORPUS).as_posix().encode('ascii') + b'\0')
    digest.update(content.encode('utf-8') + b'\0')
    contents[path] = content.splitlines()
  actual = digest.hexdigest()
  if actual != CORPUS_SHA256:
    raise ValueError(f'Corpus digest mismatch: {actual}')
  train, held_out = [], []
  for domain in domains:
    split = held_out if int(domain.name.split('-')[0]) in HELD_OUT else train
    split.extend(contents[domain])
  hard = [line.split('\t') for path in spacing for line in contents[path]]

  digest = hashlib.sha256()
  external_lines = []
  for path in sorted(EXTERNAL.glob('*.txt')):
    content = path.read_text(encoding='utf-8')
    digest.update(path.name.encode('ascii') + b'\0')
    digest.update(content.encode('utf-8') + b'\0')
    external_lines.extend(content.splitlines())
  actual = digest.hexdigest()
  if actual != EXTERNAL_SHA256:
    raise ValueError(f'External corpus digest mismatch: {actual}')

  # Keep evaluation runs strictly out of the external training text.
  evaluation_texts = held_out + [row[-1] for row in hard]
  evaluation_runs = {text for text, _ in examples(evaluation_texts, None)}
  filtered = [line for line in external_lines
              if not any(run.replace(' ', '') in evaluation_runs
                         for run in RUN.findall(line))]
  train.extend(filtered)
  return train, held_out, hard


def examples(lines, max_syllables=MAX_SYLLABLES):
  """Yield unspaced Hangul runs and the original gap labels."""
  for line in lines:
    for run in RUN.findall(line):
      chars = []
      gaps = []
      boundary = False
      for char in run:
        if char == ' ':
          boundary = True
          continue
        if chars:
          gaps.append(int(boundary))
        chars.append(char)
        boundary = False
      # Match the inference limit. One syllable has no candidate gap.
      if len(chars) >= 2 and (max_syllables is None or len(chars) <= max_syllables):
        yield ''.join(chars), gaps


def feature_id(namespace, value):
  """Hash a named character feature into the table (also in spacing.cc)."""
  key = (namespace * 0x9e3779b9 + value) & 0xffffffff
  key = ((key ^ (key >> 16)) * 0x85ebca6b) & 0xffffffff
  return (key ^ (key >> 13)) & (TABLE_SIZE - 1)


def lexical_class(mask):
  if mask & (PARTICLE | ENDING):
    return 1
  if mask & 16:  # DEPENDENT
    return 2
  if mask & 32:  # COUNTER
    return 3
  if mask & 64:  # AFFIX
    return 4
  if mask & 2:  # STEM
    return 5
  if mask & 1:  # NOUN
    return 6
  return 0


def function_class(mask):
  return ((mask & PARTICLE) != 0) * 2 + ((mask & ENDING) != 0)


def features(text, dictionary=None):
  chars = [0, 0, 0, *(ord(char) - 0xac00 + 1 for char in text), 0, 0, 0]
  for i in range(4, len(text) + 3):
    a, b, c, d, e, f = chars[i - 3:i + 3]
    left = b * 11200 + c
    right = d * 11200 + e
    final = (c - 1) % 28
    onset = (d - 1) // 588
    values = [
        b, c, d, e,
        left, c * 11200 + d, right,
        (a * 11200 + b) * 11200 + c, left * 11200 + d,
        (c * 11200 + d) * 11200 + e, right * 11200 + f,
        left * 11200 * 11200 + right,
        final, onset, final * 19 + onset,
        final * 11200 + d, c * 19 + onset,
    ]
    row = [0, *(feature_id(j, value) + 1 for j, value in enumerate(values, 1))]
    if dictionary is not None:
      gap = i - 4 + 1
      left_mask, left_length = dictionary.ending_at(text, gap)
      right_mask, right_length = dictionary.starting_at(text, gap)
      dictionary_values = (
          lexical_class(left_mask) * 16 + left_length,
          lexical_class(right_mask) * 16 + right_length,
          function_class(left_mask),
          function_class(right_mask),
      )
      row.extend(feature_id(j, value) + 1
                 for j, value in enumerate(dictionary_values, 18))
    yield tuple(row)


def decode(rows, weights, transitions):
  """Viterbi for labels 0 (join) and 1 (space), with ties favoring join."""
  t00, t01, t10, t11 = transitions
  joined = 0
  spaced = sum(weights[key] for key in rows[0])
  parents = []
  for row in rows[1:]:
    join_from_space = spaced + t10 > joined + t00
    space_from_space = spaced + t11 > joined + t01
    parents.append((join_from_space, space_from_space))
    joined, spaced = (
        max(joined + t00, spaced + t10),
        max(joined + t01, spaced + t11) + sum(weights[key] for key in row),
    )
  state = spaced > joined
  labels = [state]
  for parent in reversed(parents):
    state = parent[state]
    labels.append(state)
  return labels[::-1]


def train(lines):
  """Average online structured-perceptron weights and quantize to int8."""
  dictionary_data = DICTIONARY.read_bytes()
  digest = hashlib.sha256(dictionary_data).hexdigest()
  if digest != DICTIONARY_SHA256:
    raise ValueError(f'Dictionary digest mismatch: {digest}')
  dictionary = Dictionary(dictionary_data)
  instances = [(list(features(text, dictionary)), labels) for text, labels in examples(lines)]
  weights = [0] * (TABLE_SIZE + 5)  # Bias, hashed features, four transitions.
  total = [0] * len(weights)
  last = [0] * len(weights)
  step = 0
  randomizer = random.Random(SEED)

  def update(index, delta):
    total[index] += (step - last[index]) * weights[index]
    last[index] = step
    weights[index] += delta

  for _ in range(EPOCHS):
    randomizer.shuffle(instances)
    for rows, gold in instances:
      prediction = decode(rows, weights, weights[-4:])
      for row, expected, predicted in zip(rows, gold, prediction):
        if expected != predicted:
          for index in row:
            update(index, expected - predicted)
      for i in range(1, len(gold)):
        expected = 2 * gold[i - 1] + gold[i]
        predicted = 2 * prediction[i - 1] + prediction[i]
        if expected != predicted:
          update(TABLE_SIZE + 1 + expected, 1)
          update(TABLE_SIZE + 1 + predicted, -1)
      step += 1

  def quantize(index):
    score = (total[index] + (step - last[index]) * weights[index]) * SCALE
    rounded = (abs(score) + step // 2) // step
    return min(127, rounded) if score >= 0 else -min(127, rounded)

  # Keep the unshared bias and transition terms at higher dynamic range.
  def global_weight(index):
    score = (total[index] + (step - last[index]) * weights[index]) * SCALE
    return (score + step // 2) // step

  globals_ = [global_weight(0)]
  globals_.extend(global_weight(i) for i in range(TABLE_SIZE + 1, len(weights)))
  table = array('b', (quantize(i) for i in range(1, TABLE_SIZE + 1)))
  return struct.pack('<5h', *globals_) + table.tobytes()


def main():
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument('--output', type=Path, required=True)
  args = parser.parse_args()
  if sys.implementation.name != 'cpython' or sys.version_info[:3] != (3, 14, 0):
    parser.error('Use CPython 3.14.0 for reproducible training')
  train_lines, _, _ = read_corpus()
  model = train(train_lines)
  args.output.write_bytes(model)
  print(f'{len(model)} bytes, sha256={hashlib.sha256(model).hexdigest()}')


if __name__ == '__main__':
  main()
