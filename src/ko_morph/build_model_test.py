# Copyright 2026, the mozc-ko Authors.
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

from collections import Counter
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
import unittest

from build_model import (connection_costs, export_mozc, parse_word,
                         read_annotations, read_pos, train, write_model)


class BuildModelTest(unittest.TestCase):

  def setUp(self):
    source = Path(__file__).parent
    self.pos = read_pos(source / 'pos.def')
    self.sentences = read_annotations(source / 'testdata/annotations.txt', self.pos)

  def test_fused_expansion_and_hanja_constraint(self):
    groups = parse_word('학교!,에서:JKB,갔=가:VV+았:EP', self.pos)
    self.assertTrue(groups[0].morphs[0].hanja)
    self.assertEqual([m.tag for m in groups[-1].morphs], ['VV', 'EP'])
    punctuation = parse_word(r'\u002C:SP,\u0021:SF', self.pos)
    self.assertEqual([g.surface for g in punctuation], [',', '!'])
    for invalid in ('학교!:VV', '학교=학교!+이:JKS', '가:', '가+나', '한:XYZ', '가:UNK'):
      with self.subTest(invalid=invalid), self.assertRaises(ValueError):
        parse_word(invalid, self.pos)

  def test_validates_source_and_split_leakage(self):
    with TemporaryDirectory() as temp:
      path = Path(temp)
      annotations = path / 'annotations.txt'
      source = path / '01-test.txt'
      source.write_text('학교에서\n다음\n', encoding='utf-8')
      annotations.write_text('01 1 train | 학교!,에서:JKB\n', encoding='utf-8')
      self.assertEqual(len(read_annotations(annotations, self.pos, path)), 1)
      self.assertEqual(len(read_annotations(annotations, self.pos, [source])), 1)
      annotations.write_text('01 2 train | 학교!,에서:JKB\n', encoding='utf-8')
      with self.assertRaisesRegex(ValueError, 'surface differs'):
        read_annotations(annotations, self.pos, [source])
      annotations.write_text('01 1 train | 학교!\n', encoding='utf-8')
      second = path / 'second.txt'
      second.write_text('01 2 test | 학교!\n', encoding='utf-8')
      with self.assertRaisesRegex(ValueError, 'duplicate sentence'):
        read_annotations([annotations, second], self.pos)

  def test_minimal_fusion_check(self):
    with self.assertRaisesRegex(ValueError, 'split unchanged morphemes'):
      parse_word('이에요=이:VCP+에요:EF', self.pos, check_fusion=True)
    self.assertEqual(len(parse_word('이:VCP,에요:EF', self.pos, check_fusion=True)), 2)
    self.assertEqual(len(parse_word('예요=이:VCP+에요:EF', self.pos, check_fusion=True)), 1)

  def test_backoff_and_direction(self):
    bigrams = Counter({('NNG', 'JKB'): 7, ('VV', 'EF'): 3})
    matrix = connection_costs(bigrams, self.pos)
    self.assertLess(matrix['NNG', 'JKB'], matrix['JKB', 'NNG'])
    self.assertLess(matrix['NNP', 'JKB'], matrix['NNP', 'VV'])
    self.assertTrue(all(0 <= value < 30000 for value in matrix.values()))

  def test_no_held_out_lexicon_entries(self):
    matrix, lexicon = train(self.sentences, self.pos)
    self.assertNotIn('모형', {group.surface for group, *_ in lexicon})
    self.assertNotIn('JKG', {rid for _, _, rid, _ in lexicon})
    self.assertEqual(matrix, train(self.sentences[:3], self.pos)[0])

  def test_deterministic_binary_and_mozc_text(self):
    matrix, lexicon = train(self.sentences, self.pos)
    with TemporaryDirectory() as temp:
      path = Path(temp)
      write_model(path / 'a.bin', self.pos, matrix, lexicon)
      write_model(path / 'b.bin', self.pos, *train(self.sentences[::-1], self.pos))
      data = (path / 'a.bin').read_bytes()
      self.assertEqual(data, (path / 'b.bin').read_bytes())
      self.assertEqual(struct.unpack_from('<4sHI', data),
                       (b'KMO1', len(self.pos), len(lexicon)))

      export_mozc(path, self.pos, matrix, lexicon)
      ids = (path / 'id.def').read_text(encoding='utf-8').splitlines()
      self.assertEqual(ids[0], '0 Boundary')
      text = (path / 'connection.def').read_text(encoding='utf-8').splitlines()
      binary = struct.unpack_from('<' + 'H' * len(matrix), data, 10)
      self.assertEqual(int(text[0]), len(ids))
      self.assertEqual(tuple(map(int, text[1:])), binary)
      dictionary = (path / 'dictionary.tsv').read_text(encoding='utf-8').splitlines()
      ga_pos = set()
      for row in dictionary:
        key, lid, rid, wc, value = row.split('\t')
        self.assertEqual(key, value)
        self.assertTrue(0 < int(lid) < len(ids))
        self.assertTrue(0 < int(rid) < len(ids))
        self.assertTrue(0 <= int(wc) < 30000)
        if key == '가':
          ga_pos.add((ids[int(lid)].split()[1], ids[int(rid)].split()[1]))
      self.assertEqual(ga_pos, {('JKS', 'JKS'), ('VV', 'VV')})
      notice = (path / 'NOTICE').read_text(encoding='utf-8')
      self.assertIn('Korean eojeol annotations for mozc-ko', notice)
      self.assertIn('Original Korean text for mozc-ko', notice)


if __name__ == '__main__':
  unittest.main()
