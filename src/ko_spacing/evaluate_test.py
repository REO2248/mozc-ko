"""Regression tests for the spacing evaluation driver."""

from contextlib import redirect_stdout
import io
from pathlib import Path
import unittest
from unittest import mock

import evaluate


class EvaluateTest(unittest.TestCase):

  def test_empty_near_only_case_set_does_not_start_batch_process(self):
    output = io.StringIO()
    with mock.patch.object(evaluate.subprocess, 'run') as run:
      with redirect_stdout(output):
        evaluate.evaluate(Path('bench'), 'near only', [], set())
    run.assert_not_called()
    self.assertEqual(output.getvalue(), 'near only: no cases to score\n')


if __name__ == '__main__':
  unittest.main()
