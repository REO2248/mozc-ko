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

  def test_respace_counts_only_wrong_commits_and_each_rank_separately(self):
    lines = ['가 나.', '다 라 마.', '바 사.']
    output = io.StringIO()
    with mock.patch.object(evaluate.subprocess, 'run') as run:
      run.return_value.stdout = '가나\t가 나\n다라마\t다 라마\t다 라 마\n바 사\t바사\n'.encode()
      with redirect_stdout(output):
        evaluate.evaluate_respace(Path('bench'), lines)
    self.assertIn('2 runs with spacing errors after Enter', output.getvalue())
    self.assertIn('First: 1/2', output.getvalue())
    self.assertIn('Second: 1/2', output.getvalue())
    self.assertIn('Either: 2/2', output.getvalue())

  def test_respace_does_not_double_count_same_boundary_candidates(self):
    lines = ['가 나.']
    output = io.StringIO()
    with mock.patch.object(evaluate.subprocess, 'run') as run:
      run.return_value.stdout = '가나\t가 나\t가  나\n'.encode()
      with redirect_stdout(output):
        evaluate.evaluate_respace(Path('bench'), lines)
    self.assertIn('1 runs with spacing errors after Enter', output.getvalue())
    self.assertIn('First: 1/1', output.getvalue())
    self.assertIn('Second: 1/1', output.getvalue())
    self.assertIn('Either: 1/1', output.getvalue())


if __name__ == '__main__':
  unittest.main()
