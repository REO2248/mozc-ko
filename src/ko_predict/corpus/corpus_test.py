import bz2
from collections import Counter, defaultdict
from contextlib import redirect_stderr
from hashlib import sha256
import io
import json
from pathlib import Path
import struct
import tarfile
import tempfile
import unittest
from unittest.mock import patch

import build_candidate
from build_candidate import (
    HERE, TATOEBA, audit_model, authored_rows, build_model, bundle_model, cc0_rows,
    check_rows, decode_model, make_notice, pruned_counts,
)
from check_corpus import Checker, Deduplicator, audit, check_spacing_cases, normalize
from diversity import diversity, diversity_failures
from import_sources import kogl_candidates, replay, tatoeba_candidates, verify


def archive(path, member, text):
    data = text.encode("utf-8")
    with tarfile.open(path, "w:bz2") as output:
        info = tarfile.TarInfo(member)
        info.size = len(data)
        output.addfile(info, io.BytesIO(data))


class CheckerTest(unittest.TestCase):
    def setUp(self):
        self.checker = Checker()

    def test_sensitive_patterns(self):
        examples = {
            "phone": "번호는 ０１０-００００-００００입니다.",
            "resident_number": "번호는 000000 １００００００입니다.",
            "email_or_handle": "회신은 nowhere＠example.invalid로 보내요.",
            "url": "주소는 https：//example.invalid 입니다.",
            "address": "가상종이길 999에 있는 모형입니다.",
            "school_grade": "종이구름초등학교 삼 학년 교실이에요.",
            "name": "홍길동에게 종이를 맡겼습니다.",
            "profanity": "시​발 같은 말을 적지 마요.",
        }
        for category, text in examples.items():
            with self.subTest(category=category):
                self.assertIn(category, self.checker.issues(text))

    def test_spacing_and_normalization(self):
        self.assertEqual(normalize("종이\t세  장"), "종이 세 장")
        for text in ("지금은 갈수 없어요.", "종이를  세 장 샀어요.", "나사 두개를 봐요."):
            self.assertIn("spacing", self.checker.issues(text))
        self.assertFalse(self.checker.issues("책 두 권을 4월 4일에 가져가도 될까요?"))

    def test_cross_file_near_duplicates_and_redacted_audit(self):
        with tempfile.TemporaryDirectory() as temp:
            paths = [Path(temp) / name for name in ("a.txt", "b.txt")]
            paths[0].write_text("어제 만들었던 작은 그릇을 물에 씻어서 마른 수건으로 닦았어.\n", encoding="utf-8")
            paths[1].write_text("어제 만들었던 둥근 그릇을 물에 씻어서 마른 수건으로 닦았어!\n"
                                "홍길동은 종이를 잘랐습니다.\n", encoding="utf-8")
            results = audit(paths, self.checker)
        self.assertEqual(results[1]["categories"], {"duplicate": 1, "name": 1})
        self.assertNotIn("홍길동", str(results))


class PipelineTest(unittest.TestCase):
    def test_candidate_rejects_training_line_extended_in_evaluation(self):
        training = "어제 작업실에서 새로 만든 작은 종이 상자를 선반에 올려 두고 사진도 한 장 찍었어요."
        evaluation = "오늘 꼭 " + training
        # The longer prefix gives Jaccard similarity below 80%, but the
        # training line's full pair set is still contained in the evaluation.
        contained = "공사가 끝난 다음 날 잠깐 들렀어요. " + training
        external = "그건 " + training.replace("찍었어요.", "남겼어요.")
        self.assertEqual(len(training.split()), 14)
        seen = Deduplicator()
        self.assertTrue(seen.add(training))
        self.assertTrue(seen.add(evaluation))
        self.assertTrue(seen.add(contained))
        self.assertTrue(seen.add(external))
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            cc0 = root / "cc0"
            authored = cc0 / "authored"
            for directory, line in (
                ("domains", training),
                ("domains-round2", "젖은 수건은 창문 가까이 펼쳐 놓아요."),
            ):
                path = authored / directory / f"{directory}.txt"
                path.parent.mkdir(parents=True)
                path.write_text(line + "\n", encoding="utf-8")
            (authored / "spacing.tsv").touch()
            (cc0 / "evaluation.txt").write_text("옆문을 돌면 낮은 계단이 보여요.\n", encoding="utf-8")
            (cc0 / "nextword-evaluation.txt").write_text(
                f"{evaluation}\n{contained}\n", encoding="utf-8"
            )
            out = root / "candidate"
            held_out = {"text": external, "source": "tatoeba", "split": "evaluation"}
            with (patch.object(build_candidate, "HERE", root),
                  patch.object(build_candidate, "diversity_failures", return_value=[]),
                  patch.object(build_candidate, "load_external", return_value=[held_out]),
                  redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as error):
                build_candidate.main(["--output", str(out)])
            self.assertEqual(error.exception.code, 1)
            report = json.loads((out / "report.json").read_text(encoding="utf-8"))
            self.assertEqual(
                report["auxiliary"][1]["hits"],
                [{"line": 1, "categories": ["near_duplicate"]},
                 {"line": 2, "categories": ["near_duplicate"]}],
            )
            self.assertEqual(
                report["sources"]["tatoeba"]["hits"],
                [{"input_line": 1, "categories": ["near_duplicate"]}],
            )
            self.assertFalse((out / "korean_prediction_candidate.bin").exists())

    def test_candidate_requires_round2_for_default_and_custom_roots(self):
        for empty_file in (False, True):
            with self.subTest(empty_file=empty_file), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                authored = root / "cc0" / "authored"
                first = authored / "domains" / "first.txt"
                first.parent.mkdir(parents=True)
                first.write_text("작은 종이 상자를 접어요.\n", encoding="utf-8")
                if empty_file:
                    round2 = authored / "domains-round2" / "empty.txt"
                    round2.parent.mkdir()
                    round2.touch()
                out = root / "candidate"
                for source_args in ([], ["--authored-cc0", str(authored)]):
                    stderr = io.StringIO()
                    with (patch.object(build_candidate, "HERE", root), redirect_stderr(stderr),
                          self.assertRaises(SystemExit) as error):
                        build_candidate.main(["--output", str(out), *source_args])
                    self.assertEqual(error.exception.code, 2)
                    self.assertIn("Required authored CC0 batch round2 is missing or empty", stderr.getvalue())
                    self.assertFalse(out.exists())

    def test_authored_batches_keep_domain_provenance(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            for directory, name in (("domains", "01-example"), ("domains-round2", "35-example")):
                domain = root / directory / f"{name}.txt"
                domain.parent.mkdir()
                domain.write_text("한 줄을 써요.\n", encoding="utf-8")
            rows = list(authored_rows(root))
        self.assertEqual(
            [(row["batch"], row["group"], row["id"]) for row in rows],
            [("first_edition", "01-example", "01-example/1"), ("round2", "35-example", "35-example/1")],
        )
        _, sources = check_rows(rows, Checker())
        self.assertEqual(sources["cc0"]["categories"], {"duplicate": 1})

    def test_batch_lexical_thresholds_keep_global_reuse_gates(self):
        first = {"eojeol_tokens": 54_000, "eojeol_types": 18_000, "type_token_ratio": 1 / 3}
        second = {"eojeol_tokens": 60_000, "eojeol_types": 15_600, "type_token_ratio": 0.26}
        combined = {
            "eojeol_tokens": 114_000, "eojeol_types": 27_360, "type_token_ratio": 0.24,
            "max_clause_reuse": 2, "near_duplicate_rate": 0,
        }
        batches = {"first_edition": first, "round2": second}
        self.assertEqual(diversity_failures(combined, 50, 1000), ["type_token_ratio"])
        self.assertEqual(diversity_failures(combined, 50, 1000, batches=batches), [])

        batches["round2"] = {**second, "eojeol_types": 14_400, "type_token_ratio": 0.24}
        combined.update(max_clause_reuse=3, near_duplicate_rate=0.02)
        self.assertEqual(
            diversity_failures(combined, 50, 1000, batches=batches),
            ["round2.eojeol_types", "round2.type_token_ratio", "max_clause_reuse", "near_duplicate_rate"],
        )

    def test_corpus_diversity_detects_reused_clauses_and_near_duplicates(self):
        rows = [
            "수레 아래에 있던 종이가 바람에 세게 날려서, 장갑을 주웠어요.",
            "수레 아래에 있던 종이가 바람에 세게 날려서, 창문을 닫았습니다.",
            "수레 아래에 있던 종이가 바람에 세게 날려서, 바구니가 엎어졌어.",
            "처음 만든 그릇을 깨끗한 물에 씻어서 마른 수건으로 닦았어요.",
            "처음 만든 그릇을 깨끗한 물에 씻어서 젖은 수건으로 닦았어요.",
        ]
        metrics = diversity(rows)
        self.assertEqual(metrics["max_clause_reuse"], 3)
        self.assertEqual(metrics["clauses_used_more_than_twice"], 1)
        self.assertEqual(metrics["near_duplicate_lines"], 1)
        self.assertIn("near_duplicate_rate", diversity_failures(metrics, 32, 1000))

    def test_eojeol_type_normalization_and_boundaries(self):
        metrics = diversity(["같이 가요!", "같이 가요?", "2.8리터씩 써요."])
        self.assertEqual(metrics["eojeol_tokens"], 6)
        self.assertEqual(metrics["eojeol_types"], 4)
        self.assertEqual(metrics["max_clause_reuse"], 2)
        self.assertEqual(metrics["near_duplicate_lines"], 1)

    def test_spacing_case_annotations_and_duplicates(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "spacing.tsv"
            path.write_text(
                "42\t쓸 수\t어제 남은 도구를 쓸 수 있어요.\n"
                "43\t세 장\t종이 두 장을 꺼냈어요.\n"
                "41\t어제\t어제 남은 도구를 쓸 수 있어요.\n"
                "99\t오늘\t오늘 들어와요.\n", encoding="utf-8")
            shard = path.parent / "spacing.d" / "g1.tsv"
            shard.parent.mkdir()
            shard.write_text("42\t쓸 수\t그 도구는 내일도 쓸 수 있대요.\n", encoding="utf-8")
            report = check_spacing_cases(path.parent, Checker(), Deduplicator())
        self.assertEqual(report["rules"], {"42": 1})
        self.assertEqual([hit["categories"] for hit in report["hits"]],
                         [["annotation_target"], ["duplicate"], ["rule_annotation"],
                          ["duplicate_expression"]])
        self.assertEqual(report["hits"][-1]["file"], "spacing.d/g1.tsv")

    def test_cc0_expansion_and_provenance(self):
        rows = list(cc0_rows())
        raw = b"".join((row["text"] + "\n").encode("utf-8") for row in rows)
        self.assertEqual(raw, (HERE / "cc0" / "train.txt").read_bytes())
        self.assertEqual(len({row["id"] for row in rows}), len(rows))
        clean, report = check_rows(rows, Checker())
        self.assertEqual(len(clean), len(rows))
        self.assertGreaterEqual(report["cc0"]["eojeol"], 50_000)

    def test_pinned_tatoeba_originality_and_license_filters(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            paths = {name: root / name for name in ("kor.bz2", "base.tar.bz2", "links.tar.bz2")}
            rows = (
                "20\tkor\t종이는 모두 다 마른 상태예요.\tfixture_user\t2026-01-01\t2026-01-02\n"
                "21\tkor\t새 상자를 맨 아래에 뒀어요.\tfixture_user\t2026-01-01\t2026-01-02\n"
                "22\tkor\t모서리에는 구멍이 하나 나 있어요.\tfixture_user\t2026-01-01\t2026-01-02\n"
                "23\tkor\t홍길동이 먼저 문을 닫았어요.\tfixture_user\t2026-01-01\t2026-01-02\n"
            )
            paths["kor.bz2"].write_bytes(bz2.compress(rows.encode("utf-8")))
            archive(paths["base.tar.bz2"], "sentences_base.csv", "22\tkor\t모서리에는 구멍이 하나 나 있어요.\n")
            archive(paths["links.tar.bz2"], "links.csv", "21\t19\n20\t29\n")
            report = defaultdict(Counter)
            candidates = list(tatoeba_candidates(paths, Checker(), report))
            self.assertEqual([r["id"] for r in candidates], ["20"])
            self.assertEqual(report["raw_flags"]["name"], 1)
            self.assertEqual(candidates[0]["license"], TATOEBA)
            reviewed = [dict(candidates[0], split="train")]
            replay(candidates, reviewed, report)
            reviewed[0]["author"] = "changed"
            with self.assertRaisesRegex(ValueError, "no longer matches"):
                replay(candidates, reviewed, report)
            sha = sha256(paths["kor.bz2"].read_bytes()).hexdigest()
            verify(paths["kor.bz2"], sha)
            with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                verify(paths["kor.bz2"], "0" * 64)

    def test_kogl_scope_and_additional_terms(self):
        with tempfile.TemporaryDirectory() as temp:
            snapshot = Path(temp) / "work.html"
            source = (
                '<p>페이지 바깥에 쓰인 내용입니다.</p><div class="view_cont">'
                '<p>자료를 다시 읽기 좋게 두 줄로 나눴습니다.</p>'
                '<p>담당자의 연락처: 010-0000-0000입니다.</p></div>'
                '<img src="open_type_01.png">'
            )
            snapshot.write_text(source, encoding="utf-8")
            work = {"id": "fixture", "url": "https://example.invalid", "notice": "Fixture"}
            candidates = list(kogl_candidates(snapshot, work, Checker(), defaultdict(Counter)))
            self.assertEqual([row["id"] for row in candidates], ["fixture/p1/s1"])
            snapshot.write_text(source + '<img src="open_type_ai.png">', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "without an additional AI notice"):
                list(kogl_candidates(snapshot, work, Checker(), defaultdict(Counter)))

    def test_model_group_pruning_and_notice(self):
        rows = [{"group": str(i % 3), "source": "cc0", "text": "종이 묶음 남았어요."}
                for i in range(5)]
        rows += [{"group": "one", "source": "cc0", "text": "상자 확인했어요."}] * 5
        model = build_model(*pruned_counts(rows))
        words, pairs, _ = decode_model(model)
        self.assertNotIn("상자", words)
        self.assertEqual(pairs["종이"], ["묶음"])
        self.assertFalse(audit_model(words, pairs, Checker(), [])["categories"])
        credits = [{"source": "tatoeba", "id": "123", "author": "fixture_user",
                    "url": "https://tatoeba.org/en/sentences/show/123"}]
        notice = make_notice(credits).encode("utf-8")
        full = bundle_model(model, notice)
        self.assertEqual(struct.unpack_from("<4sI", full), (b"KPB1", len(notice)))
        self.assertIn(b"123 | fixture_user", full[8:8+len(notice)])
        self.assertEqual(full[8+len(notice):], model)


if __name__ == "__main__":
    unittest.main()
