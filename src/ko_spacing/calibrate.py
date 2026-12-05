"""Append the held-out isotonic confidence calibration table to model.bin."""

import argparse
import hashlib
from pathlib import Path

from spacing_eval_model import SpacingModel, fit_calibration_table, with_calibration
from train import DICTIONARY, examples, read_corpus
from spacing_dictionary import Dictionary


def main():
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument('--model', type=Path, required=True)
  parser.add_argument('--output', type=Path)
  args = parser.parse_args()
  model_bytes = args.model.read_bytes()
  model = SpacingModel(model_bytes)
  _, held_out, _ = read_corpus()
  table = fit_calibration_table(model, examples(held_out), Dictionary(DICTIONARY.read_bytes()))
  calibrated = with_calibration(model_bytes, table)
  output = args.output or args.model
  output.write_bytes(calibrated)
  print(f'{len(calibrated)} bytes, sha256={hashlib.sha256(calibrated).hexdigest()}')


if __name__ == '__main__':
  main()
