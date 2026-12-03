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

  def test_long_session_cases_are_retained(self):
    long_line = ('가나 ' * 75).strip()
    self.assertEqual(list(evaluate.examples([long_line])), [])
    [(text, gaps)] = list(evaluate.examples([long_line], max_syllables=None))
    self.assertEqual(len(text), 150)
    self.assertEqual(sum(gaps), 74)

  def test_stress_combines_runs_with_reference_spaces(self):
    self.assertEqual(list(evaluate.session_stress_lines(
        ['가 나.', '다라.', '마 바.'], target_syllables=4)), ['가 나 다라', '마 바'])


if __name__ == '__main__':
  unittest.main()
