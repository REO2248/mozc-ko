# Copyright 2026, the mozc-ko Authors.
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

from pathlib import Path
import unittest

from build_model import read_annotations, read_pos
from evaluate import OUT_OF_DOMAIN, split_corpus


class EvaluateTest(unittest.TestCase):
  def test_review_split_leaves_out_domains_and_prior_development_rows(self):
    root = Path(__file__).parent
    paths = [root / 'corpus/annotations.txt', *sorted((root / 'data/annotated').glob('g*.txt'))]
    corpus = read_annotations(paths, read_pos(root / 'pos.def'), check_fusion=True)

    fixed_train, fixed_test = split_corpus(corpus, 'fixed')
    self.assertEqual((len(fixed_train), len(fixed_test)), (809, 34))
    self.assertEqual(sum(len(s.words) for s in fixed_test), 348)

    train, test = split_corpus(corpus, 'out-of-domain')
    self.assertEqual((len(train), len(test)), (711, 93))
    self.assertEqual(sum(len(s.words) for s in test), 1145)
    self.assertFalse({s.domain for s in train} & OUT_OF_DOMAIN)
    self.assertEqual({s.domain for s in test}, OUT_OF_DOMAIN)
    self.assertTrue(all(s.split == 'train' for s in train + test))
    omitted = set(fixed_train) - set(train) - set(test)
    self.assertEqual(len(omitted), 5)
    self.assertEqual(sum(len(s.words) for s in omitted), 73)


if __name__ == '__main__':
  unittest.main()
