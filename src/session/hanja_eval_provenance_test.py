# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

from pathlib import Path
import unittest


def rows(path):
    for line in path.read_text(encoding="utf-8").splitlines():
        if line and not line.startswith("#"):
            yield line.split("\t")


class HanjaEvalProvenanceTest(unittest.TestCase):
    def test_source_documents_are_disjoint_from_training(self):
        root = Path(__file__).parent.parent
        authored = root / "ko_predict/corpus/cc0/authored"
        # The domain filegroup is the source input of //ko_morph:model.
        domains = sorted((authored / "domains").glob("*.txt"))
        self.assertTrue(domains)
        training_docs = {doc.resolve() for doc in domains}
        training_sentences = {
            sentence for doc in domains
            for sentence in doc.read_text(encoding="utf-8").splitlines()
            if sentence
        }
        for name in ("context_examples.tsv", "context_expansion.tsv"):
            training_sentences.update(
                sentence.replace("[", "").replace("]", "")
                for _, _, sentence in rows(root / "hanja" / name)
            )
        for _, _, source in rows(root / "hanja/cc0_frequency.tsv"):
            document, _, _ = source.split(":")
            path = authored / "domains" / document
            self.assertTrue(path.is_file())
            training_docs.add(path.resolve())

        sources = {}
        refs = set()
        for document, line, _, _, marked in rows(
            root / "session/testdata/hanja_document_eval.tsv"
        ):
            with self.subTest(document=document, line=line):
                path = authored / document
                self.assertNotIn(path.resolve(), training_docs)
                index = int(line) - 1
                self.assertGreaterEqual(index, 0)
                ref = (path.resolve(), index)
                self.assertNotIn(ref, refs)
                refs.add(ref)
                if path not in sources:
                    sentences = [
                        source_line.split("\t")[-1]
                        for source_line in path.read_text(
                            encoding="utf-8"
                        ).splitlines()
                    ]
                    self.assertFalse(training_sentences.intersection(sentences))
                    sources[path] = sentences
                self.assertEqual(
                    sources[path][index], marked.replace("{", "").replace("}", "")
                )
        self.assertGreaterEqual(len(refs), 300)


if __name__ == "__main__":
    unittest.main()
