"""Build and audit an opt-in Korean prediction bundle and its training corpus."""

import argparse
from collections import Counter, defaultdict
from hashlib import sha256
import json
from pathlib import Path
import re
import struct
import sys

from check_corpus import Checker, Deduplicator, audit, check_spacing_cases
from diversity import (
    AdjacentPairIndex, adjacent_pairs, diversity, diversity_failures, eojeol, lexical_failures,
)

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from build_model import WORD, build_model, bundle_model, count_lines, count_words, jamo_key

HERE = Path(__file__).resolve().parent
CC0 = "CC0-1.0"
TATOEBA = "CC-BY-2.0-FR"
KOGL = "KOGL-Type-1"
MIN_FREQUENCY = 5
MIN_DOCUMENTS = 3


def json_text(value):
    return json.dumps(value, ensure_ascii=False, indent=2, sort_keys=True) + "\n"


def write_text(path, body):
    path.write_text(body, encoding="utf-8", newline="\n")


def read_jsonl(path):
    return [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines()]


def expand_scenes(path):
    """Each block describes one scenario and uses independently authored clauses."""
    for block in path.read_text(encoding="utf-8").strip().split("\n\n"):
        heading, rest = block.split("\n", 1)
        scene, register = heading.removeprefix("# ").split(" | ")
        leads, endings = (part.splitlines() for part in rest.split("\n--\n"))
        for left, lead in enumerate(leads, 1):
            for right, ending in enumerate(endings, 1):
                if ending.startswith("| "):
                    separator = " " if lead.endswith(("?", "!", ".")) else ". "
                    if lead.endswith(("으니", "으니까", "니까", "아서", "어서", "려고", "면서")):
                        separator = ", "
                    ending = ending[2:]
                else:
                    separator = ", "
                yield {
                    "text": lead + separator + ending,
                    "id": f"{scene}/{left}/{right}", "group": scene,
                    "register": register, "license": CC0,
                    "source": "cc0", "split": "train",
                }


def cc0_rows():
    yield from expand_scenes(HERE / "cc0" / "scenes.txt")
    for i, line in enumerate((HERE / "cc0" / "messages.txt").read_text(encoding="utf-8").splitlines(), 1):
        yield {"text": line, "id": f"messages/{i}", "group": f"messages/{i}",
               "license": CC0, "source": "cc0", "split": "train"}


def authored_rows(root):
    for batch, directory in (("first_edition", "domains"), ("round2", "domains-round2")):
        folder = root / directory
        has_text = False
        for path in sorted(folder.glob("*.txt")):
            for i, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
                has_text |= bool(line.strip())
                yield {"text": line, "id": f"{path.stem}/{i}", "group": path.stem,
                       "batch": batch, "license": CC0, "source": "cc0", "split": "train"}
        if not has_text:
            raise ValueError(f"Required authored CC0 batch {batch} is missing or empty: {folder}")


def check_rows(rows, checker, *, training_overlap=None):
    seen = Deduplicator()
    report = defaultdict(lambda: {"input_lines": 0, "input_eojeol": 0, "lines": 0,
                                  "eojeol": 0, "categories": Counter(), "hits": []})
    clean = []
    for row in rows:
        source = row["source"]
        line = row["text"]
        summary = report[source]
        summary["input_lines"] += 1
        summary["input_eojeol"] += len(line.split())
        issues = checker.issues(line, third_party=source != "cc0")
        if not issues and not seen.add(line):
            issues.add("duplicate")
        if (not issues and row["split"] == "evaluation" and training_overlap is not None
                and training_overlap(line)):
            issues.add("near_duplicate")
        if issues:
            summary["categories"].update(issues)
            summary["hits"].append({"input_line": summary["input_lines"], "categories": sorted(issues)})
            continue
        summary["lines"] += 1
        summary["eojeol"] += len(line.split())
        clean.append(row)
    return clean, dict(report)


def pruned_counts(rows):
    groups = defaultdict(list)
    for row in rows:
        groups[row["source"], row["group"]].append(row["text"])

    words = Counter()
    word_docs = Counter()
    pairs = defaultdict(Counter)
    pair_docs = defaultdict(Counter)
    for lines in groups.values():
        unigrams, bigrams = count_lines(lines)
        words.update(unigrams)
        word_docs.update(unigrams.keys())
        for left, successors in bigrams.items():
            pairs[left].update(successors)
            pair_docs[left].update(successors.keys())

    words = Counter({word: count for word, count in words.items()
                     if count >= MIN_FREQUENCY and word_docs[word] >= MIN_DOCUMENTS})
    pairs = {left: Counter({right: count for right, count in successors.items()
                           if right in words and count >= MIN_FREQUENCY
                           and pair_docs[left][right] >= MIN_DOCUMENTS})
             for left, successors in pairs.items() if left in words}
    return words, pairs


def make_notice(rows, notice_path=HERE / "cc0" / "NOTICE", include_mecab=False):
    notice = notice_path.read_text(encoding="utf-8").strip()
    tatoeba = [row for row in rows if row["source"] == "tatoeba"]
    if tatoeba:
        notice += (
            "\n\nTatoeba Korean sentences. CC BY 2.0 France.\n"
            "https://creativecommons.org/licenses/by/2.0/fr/\n"
            "https://tatoeba.org/en/terms_of_use\n"
            "Selected and normalized to NFC and single spaces, filtered, deduplicated "
            "and aggregated into pruned surface-form statistics.\n"
        )
        for row in tatoeba:
            notice += f"\n{row['id']} | {row['author']} | {row['url']}"
    if include_mecab:
        notice += (
            "\n\nMorphological validation data: mecab-ko-dic 2.1.1-20180720\n"
            "Source: https://bitbucket.org/eunjeon/mecab-ko-dic/downloads/mecab-ko-dic-2.1.1-20180720.tar.gz\n"
            "License: Apache License 2.0. The upstream project states that its corpus\n"
            "training and part of the dictionary lists used results of the 21st Century\n"
            "Sejong Project. mozc-ko ships only compact corpus-observed stem/form counts\n"
            "validated against that dictionary; raw mecab-ko-dic CSV files are not committed.\n"
            "\n"
            "Morphology counts also use the normalized spacing-corpus extracts: Tatoeba Korean\n"
            "sentences (CC BY 2.0 France, contributed by Tatoeba project members), the\n"
            "Constitution of the Republic of Korea (Korean Copyright Act article 7), and\n"
            "selected 대한민국 정책브리핑 text (공공누리 제1유형 / article 24-2).\n"
        )
    work_notices = {row["work_notice"] for row in rows if row["source"] == "kogl"}
    if work_notices:
        notice += ("\n\nKOGL Type 1. https://www.kogl.or.kr/info/licenseType1.do\n"
                   "Normalized, selected, filtered, deduplicated and aggregated into "
                   "pruned surface-form statistics.\n\n" + "\n".join(sorted(work_notices)))
    return notice + "\n"


def decode_model(model):
    magic, node_count, size, pair_count, surface_bytes = struct.unpack_from("<4sIIII", model)
    if magic != b"KOP1" or not node_count:
        raise ValueError("Invalid KOP1 model")
    vocab_start = 20 + 12 * node_count + node_count - 1
    pair_start = vocab_start + 12 * size
    surface_start = pair_start + 4 * pair_count
    if len(model) < surface_start + surface_bytes:
        raise ValueError("Model size disagrees with header")
    extra = model[surface_start + surface_bytes:]
    if extra and not extra.startswith(b"KPM1"):
        raise ValueError("Unknown model suffix")
    metadata = list(struct.iter_unpack("<III", model[vocab_start:pair_start]))
    metadata.append((surface_bytes, 0, pair_count))
    targets = [n for (n,) in struct.iter_unpack("<I", model[pair_start:surface_start])]
    words = [model[surface_start+offset:surface_start+metadata[i+1][0]].decode("utf-8")
             for i, (offset, _, _) in enumerate(metadata[:-1])]
    successors = {
        word: [words[j] for j in targets[metadata[i][2]:metadata[i+1][2]]]
        for i, word in enumerate(words)
    }
    return words, successors, node_count


def audit_model(words, successors, checker, reviewed_external):
    external = {tuple(filter(WORD.fullmatch, re.findall(r"[가-힣]+", line)))
                for line in reviewed_external}
    audit_counts = Counter(words=len(words), pairs=sum(map(len, successors.values())))
    issues = Counter()
    for word in words:
        issues.update(checker.issues(word, third_party=True, model=True))
        for right in successors[word]:
            issues.update(checker.issues(f"{word} {right}", third_party=True, model=True))
        chain = [word]
        for _ in range(4):
            next_words = successors[chain[-1]]
            if not next_words or next_words[0] in chain:
                break
            chain.append(next_words[0])
            text = " ".join(chain)
            audit_counts["top_chains"] += 1
            issues.update(checker.issues(text, third_party=True, model=True))
            if len(chain) >= 3 and tuple(chain) in external:
                issues["external_sentence_reproduced"] += 1
    return {**audit_counts, "categories": dict(issues)}


def complete(words, prefix):
    key = jamo_key(prefix)
    return [word for word in words if word != prefix and jamo_key(word).startswith(key)][:5]


def measure(words, successors, lines):
    unigrams, pairs = count_lines(lines)
    tokens = list(unigrams.elements())
    covered = sum(word in successors for word in tokens)
    eligible = [word for word in tokens if len(word) > 1]
    cache = {word[:-1]: complete(words, word[:-1]) for word in set(eligible)}
    next_trials = sum(sum(values.values()) for values in pairs.values())
    next_covered = sum(sum(values.values()) for left, values in pairs.items() if successors.get(left))
    next_top3 = sum(count for left, values in pairs.items() for right, count in values.items()
                    if right in successors.get(left, [])[:3])
    return {"tokens": len(tokens), "vocab_hits": covered, "completion_trials": len(eligible),
            "completion_top1": sum(word in cache[word[:-1]][:1] for word in eligible),
            "completion_top3": sum(word in cache[word[:-1]][:3] for word in eligible),
            "next_trials": next_trials, "next_explicit_trials": next_covered,
            "next_explicit_top3": next_top3,
            "bigrams": sum(map(len, successors.values())),
            "left_words": sum(bool(values) for values in successors.values()),
            "sample_completions": {prefix: complete(words, prefix)
                                   for prefix in ("확인", "다시", "가져", "자료", "준비", "모르")},
            "sample_next_words": {left: successors.get(left, [])
                                  for left in ("다시", "먼저", "조금", "잠깐", "다음")}}


def load_external(source):
    rows = read_jsonl(HERE / "reviewed" / f"{source}.jsonl")
    license_id = TATOEBA if source == "tatoeba" else KOGL
    ids = set()
    group_splits = {}
    for row in rows:
        if (row["source"] != source or row["license"] != license_id
                or row["id"] in ids or row["split"] not in {"train", "evaluation"}
                or group_splits.setdefault(row["group"], row["split"]) != row["split"]):
            raise ValueError(f"Invalid source/license/id/split in {source} selection")
        if source == "tatoeba" and (
            row["group"] != row["author"] or not re.fullmatch(r"[A-Za-z0-9_-]{1,80}", row["author"])
            or not re.fullmatch(r"[0-9]+", row["id"])
            or row["url"] != "https://tatoeba.org/en/sentences/show/" + row["id"]
        ):
            raise ValueError("Invalid Tatoeba attribution")
        ids.add(row["id"])
    if not rows or not any(row["split"] == "train" for row in rows):
        raise ValueError(f"No reviewed training rows for {source}")
    return rows


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path, help="new output directory")
    parser.add_argument("--cc0-only", action="store_true")
    parser.add_argument("--with-kogl", action="store_true")
    parser.add_argument("--expand-cc0", action="store_true",
                        help="write the UTF-8 training text to --output instead of building")
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--authored-cc0", type=Path, default=HERE / "cc0" / "authored",
                        help="directory with both CC0 editions and annotated spacing cases")
    source.add_argument("--audit-legacy-cc0", action="store_true",
                        help="report acceptance metrics for the earlier combinatorial corpus")
    args = parser.parse_args(argv)
    if args.cc0_only and args.with_kogl:
        parser.error("--cc0-only and --with-kogl are mutually exclusive")
    if args.output.exists():
        parser.error("--output must name a new directory")

    checker = Checker()
    authored = None if args.audit_legacy_cc0 else args.authored_cc0
    try:
        rows = list(authored_rows(authored) if authored else cc0_rows())
    except ValueError as e:
        parser.error(str(e))
    original = "".join(row["text"] + "\n" for row in rows)
    if args.expand_cc0:
        write_text(args.output, original)
        return
    if not authored and original.encode("utf-8") != (HERE / "cc0" / "train.txt").read_bytes():
        parser.error("cc0/train.txt must match the expansion of scenes.txt and messages.txt")
    metrics = diversity([row["text"] for row in rows])
    batch_metrics = None
    if authored:
        batch_lines = defaultdict(list)
        for row in rows:
            batch_lines[row["batch"]].append(row["text"])
        batch_metrics = {batch: diversity(lines) for batch, lines in batch_lines.items()}
    domain_count = len({row["group"] for row in rows if authored or "register" in row})
    if not args.cc0_only:
        rows.extend(load_external("tatoeba"))
    if args.with_kogl:
        rows.extend(load_external("kogl"))
    training_pairs = AdjacentPairIndex()
    for row in rows:
        if row["split"] == "train":
            training_pairs.add(adjacent_pairs(tuple(eojeol(row["text"]))))
    clean, sources = check_rows(rows, checker, training_overlap=training_pairs.overlaps_training)
    seen = Deduplicator()
    for row in clean:
        seen.add(row["text"])
    auxiliary = [HERE / "cc0" / "evaluation.txt"]
    nextword_evaluation = HERE / "cc0" / "nextword-evaluation.txt"
    spacing = {"valid_cases": 0, "hits": []}
    if authored:
        auxiliary.append(nextword_evaluation)
        spacing = check_spacing_cases(authored, checker, seen)
    reports = audit(auxiliary, checker, seen, near_duplicate=training_pairs.overlaps_training)
    if not authored:
        reports.extend(audit([HERE / "cc0" / "spacing.txt"], checker, seen))
    train = [row for row in clean if row["split"] == "train"]
    evaluate = [row for row in clean if row["split"] == "evaluation"]
    evaluation_lines = (HERE / "cc0" / "evaluation.txt").read_text(encoding="utf-8").splitlines()
    written = Counter()
    for row in train:
        written[row["source"]] += len(row["text"].split())
    failures = diversity_failures(metrics, domain_count, spacing["valid_cases"],
                                  batches=batch_metrics)
    report = {"sources": sources, "training_eojeol": dict(written), "auxiliary": reports,
              "cc0_diversity": {**metrics, "domains": domain_count, "failed_checks": failures},
              "cc0_annotated_spacing": spacing}
    if batch_metrics is not None:
        report["cc0_batch_diversity"] = {
            batch: {**values, "failed_checks": lexical_failures(values)}
            for batch, values in batch_metrics.items()
        }
    args.output.mkdir(parents=True)
    report_path = args.output / "report.json"
    write_text(report_path, json_text(report))
    if (failures or spacing["hits"] or any(source["hits"] for source in sources.values())
            or any(f["flagged_lines"] for f in reports)):
        parser.exit(1, f"Candidate corpus failed the acceptance gate. See {report_path}\n")

    morph_path = HERE / "morph_stats.json"
    morph = None
    if morph_path.exists():
        morph = json.loads(morph_path.read_text(encoding="utf-8"))
    model = build_model(*pruned_counts(train), morph=morph)
    words, successors, nodes = decode_model(model)
    report["model_audit"] = audit_model(words, successors, checker,
                                       [row["text"] for row in clean if row["source"] != "cc0"])
    write_text(report_path, json_text(report))
    if report["model_audit"]["categories"]:
        parser.exit(1, f"Decoded candidate model failed the zero-hit gate. See {report_path}\n")

    notice_path = (authored or HERE / "cc0") / "NOTICE"
    notice = make_notice(train, notice_path, include_mecab=morph is not None)
    bundle = bundle_model(model, notice.encode("utf-8"))
    report["candidate"] = {"bundle_bytes": len(bundle), "model_bytes": len(model),
                           "nodes": nodes, "vocabulary": len(words),
                           "sha256": sha256(bundle).hexdigest(),
                           **measure(words, successors, evaluation_lines)}
    if authored:
        report["cc0_nextword_evaluation"] = measure(
            words, successors, nextword_evaluation.read_text(encoding="utf-8").splitlines()
        )
    if evaluate:
        report["tatoeba_evaluation"] = measure(words, successors, [row["text"] for row in evaluate])
    seed_words, seed_successors, _ = decode_model(build_model(*count_words(HERE.parent / "data" / "seed.txt")))
    report["default_seed"] = measure(seed_words, seed_successors, evaluation_lines)

    for source in sources:
        selected = [row for row in train if row["source"] == source]
        write_text(args.output / f"{source}.txt", "".join(row["text"] + "\n" for row in selected))
        provenance = [dict((k, v) for k, v in row.items() if k != "text") | {"line": i}
                      for i, row in enumerate(selected, 1)]
        write_text(args.output / f"{source}.provenance.jsonl",
                   "".join(json.dumps(row, ensure_ascii=False, sort_keys=True) + "\n" for row in provenance))
    if evaluate:
        write_text(args.output / "heldout.jsonl",
                   "".join(json.dumps(row, ensure_ascii=False, sort_keys=True) + "\n" for row in evaluate))
    write_text(args.output / "NOTICE", notice)
    (args.output / "korean_prediction_candidate.bin").write_bytes(bundle)
    write_text(report_path, json_text(report))


if __name__ == "__main__":
    main()
