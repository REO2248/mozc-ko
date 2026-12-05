"""Exact Python mirror of the quantized spacing model used by evaluation tools."""

from dataclasses import dataclass
import struct

from train import TABLE_SIZE, features

BASE_MODEL_SIZE = 10 + TABLE_SIZE
CALIBRATION_MAGIC = b'KSC1'
CALIBRATION_BINS = 128
CALIBRATION_BIN_WIDTH = 4
CALIBRATION_TRAILER_SIZE = 4 + 1 + 2 + CALIBRATION_BINS


@dataclass(frozen=True)
class Inference:
  margin: int
  space: bool


class SpacingModel:
  """Decode the pinned quantized model without invoking the C++ benchmark."""

  def __init__(self, data):
    if len(data) < BASE_MODEL_SIZE:
      raise ValueError(f'Model is too short: {len(data)} bytes')
    self.data = bytes(data)
    self.bias, self.t00, self.t01, self.t10, self.t11 = struct.unpack(
        '<5h', self.data[:10])
    self.transitions = ((self.t00, self.t01), (self.t10, self.t11))
    trailer = self.data[BASE_MODEL_SIZE:]
    self.calibration = None
    if trailer:
      if (len(trailer) != CALIBRATION_TRAILER_SIZE or
          not trailer.startswith(CALIBRATION_MAGIC) or
          trailer[4] != CALIBRATION_BINS or
          struct.unpack('<H', trailer[5:7])[0] != CALIBRATION_BIN_WIDTH):
        raise ValueError('Invalid spacing calibration trailer')
      self.calibration = trailer[7:]

  def weight(self, index):
    value = self.data[10 + index]
    return value - 256 if value >= 128 else value

  def emission(self, row):
    return self.bias + sum(self.weight(index - 1) for index in row[1:])

  def infer(self, text, dictionary=None):
    """Return Viterbi space-minus-join margins for every gap in unspaced text."""
    rows = list(features(text, dictionary))
    count = len(rows)
    if count == 0:
      return []
    emissions = [self.emission(row) for row in rows]
    forward = [[0, 0] for _ in range(count)]
    forward[0] = [0, emissions[0]]
    for i in range(1, count):
      for label in (0, 1):
        forward[i][label] = max(
            forward[i - 1][0] + self.transitions[0][label],
            forward[i - 1][1] + self.transitions[1][label]) + (
                emissions[i] if label else 0)
    backward = [[0, 0] for _ in range(count)]
    for i in range(count - 2, -1, -1):
      for label in (0, 1):
        backward[i][label] = max(
            self.transitions[label][next_label] +
            (emissions[i + 1] if next_label else 0) +
            backward[i + 1][next_label]
            for next_label in (0, 1))
    result = []
    for i in range(count):
      join = forward[i][0] + backward[i][0]
      space = forward[i][1] + backward[i][1]
      result.append(Inference(space - join, space > join))
    return result

  def calibrated_error(self, confidence):
    """Return the calibrated error probability as a 0..255 scaled value."""
    if self.calibration is None:
      return 255
    bin_index = min(abs(confidence) // CALIBRATION_BIN_WIDTH,
                    CALIBRATION_BINS - 1)
    return self.calibration[bin_index]


def merge_pava_block(left, right):
  weight = left[0] + right[0]
  total = left[1] + right[1]
  return [weight, total, left[2], right[3]]


def isotonic_decreasing(values, weights):
  """Weighted pool-adjacent-violators fit constrained to be nonincreasing."""
  if len(values) != len(weights):
    raise ValueError('Mismatched isotonic inputs')
  # Fit -error as a nondecreasing sequence, then negate the result.
  blocks = []
  for index, (value, weight) in enumerate(zip(values, weights)):
    if weight <= 0:
      continue
    blocks.append([weight, -value * weight, index, index])
    while len(blocks) >= 2:
      right, left = blocks[-1], blocks[-2]
      if left[1] / left[0] <= right[1] / right[0]:
        break
      blocks[-2:] = [merge_pava_block(left, right)]
  fitted = {}
  for weight, total, start, end in blocks:
    for index in range(start, end + 1):
      fitted[index] = -total / weight
  occupied = sorted(fitted)
  result = []
  for index in range(len(values)):
    if index in fitted:
      result.append(fitted[index])
      continue
    before = [key for key in occupied if key < index]
    after = [key for key in occupied if key > index]
    if before and after:
      low, high = before[-1], after[0]
      ratio = (index - low) / (high - low)
      result.append(fitted[low] * (1 - ratio) + fitted[high] * ratio)
    elif before:
      result.append(fitted[before[-1]])
    elif after:
      result.append(fitted[after[0]])
    else:
      result.append(0.0)
  return result


def fit_calibration_table(model, cases, dictionary=None):
  """Fit error probability against absolute margin on binary gold gaps."""
  rows = []
  for text, gold in cases:
    inference = model.infer(text, dictionary)
    if len(inference) != len(gold):
      raise ValueError('Inference length mismatch')
    rows.extend((abs(item.margin), item.space != bool(label))
                for item, label in zip(inference, gold))
  sums = [0] * CALIBRATION_BINS
  counts = [0] * CALIBRATION_BINS
  for confidence, error in rows:
    index = min(confidence // CALIBRATION_BIN_WIDTH, CALIBRATION_BINS - 1)
    sums[index] += int(error)
    counts[index] += 1
  observed = [sums[i] / counts[i] if counts[i] else 0.0
              for i in range(CALIBRATION_BINS)]
  fitted = isotonic_decreasing(observed, counts)
  return bytes(round(max(0.0, min(1.0, fitted[i])) * 255)
               for i in range(CALIBRATION_BINS))


def with_calibration(model_bytes, table):
  if len(table) != CALIBRATION_BINS:
    raise ValueError('Invalid calibration table length')
  base = bytes(model_bytes[:BASE_MODEL_SIZE])
  trailer = (CALIBRATION_MAGIC + bytes([CALIBRATION_BINS]) +
             struct.pack('<H', CALIBRATION_BIN_WIDTH) + table)
  return base + trailer
