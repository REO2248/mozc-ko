"""Replay reviewed imports against pinned, locally archived third-party inputs."""

import argparse
from collections import Counter, defaultdict
import bz2
from hashlib import file_digest
from html.parser import HTMLParser
import json
from pathlib import Path
import re
import tarfile

from build_candidate import HERE, KOGL, TATOEBA, json_text, read_jsonl, write_text
from check_corpus import Checker, Deduplicator, normalize


def verify(path, digest):
    with path.open("rb") as stream:
        if file_digest(stream, "sha256").hexdigest() != digest:
            raise ValueError(f"Snapshot SHA-256 mismatch: {path.name}")
    return path


def tar_rows(path, member):
    with tarfile.open(path, "r|bz2") as archive:
        for info in archive:
            if info.name == member and info.isfile():
                with archive.extractfile(info) as stream:
                    for line in stream:
                        yield line.decode("utf-8").rstrip("\r\n").split("\t")
                return
        raise ValueError(f"Missing {member} in {path.name}")


def count_stage(report, stage, text):
    report[stage]["lines"] += 1
    report[stage]["eojeol"] += len(text.split())


def tatoeba_candidates(paths, checker, report):
    korean = {}
    cc0 = {int(fields[0]) for fields in tar_rows(paths["base.tar.bz2"], "sentences_base.csv")
           if fields[1] == "kor"}
    with bz2.open(paths["kor.bz2"], "rt", encoding="utf-8") as stream:
        for line in stream:
            sid, lang, text, author, added, modified = line.rstrip("\r\n").split("\t")
            if lang != "kor" or int(sid) in korean:
                raise ValueError("Invalid Tatoeba language or duplicate ID")
            korean[int(sid)] = (text, author, added)

    # Links do not encode translation direction. An older linked ID indicates
    # possible translation and disqualifies a row. Remaining rows need review.
    has_older_link = set()
    for left, right in tar_rows(paths["links.tar.bz2"], "links.csv"):
        newer, older = sorted((int(left), int(right)), reverse=True)
        if newer in korean and newer != older:
            has_older_link.add(newer)

    seen = Deduplicator()
    for sid, (raw, author, added) in korean.items():
        count_stage(report, "input", raw)
        # Inspect original formatting as well as the normalized text. Whitespace
        # and NFC changes are accepted after normalization, other flags persist.
        text = normalize(raw)
        issues = checker.issues(raw, third_party=True) - {"format", "spacing"}
        issues.update(checker.issues(text, third_party=True))
        for issue in issues:
            report["raw_flags"][issue] += 1
        if (sid in cc0 or sid in has_older_link or added == r"\N"
                or not re.fullmatch(r"[A-Za-z0-9_-]{1,80}", author)):
            continue
        count_stage(report, "eligible_for_review", text)
        if issues:
            continue
        count_stage(report, "passed_checker", text)
        if len(text.split()) < 4 or not text.endswith((".", "?", "!")) or not seen.add(text):
            continue
        count_stage(report, "screened_candidates", text)
        yield {"text": text, "id": str(sid), "author": author,
               "group": author, "source": "tatoeba", "license": TATOEBA,
               "url": f"https://tatoeba.org/en/sentences/show/{sid}"}


class ArticleParagraphs(HTMLParser):
    """Extract visible paragraphs within the policy article's view_cont container."""

    def __init__(self):
        super().__init__(convert_charrefs=True)
        self.depth = 0
        self.parts = None
        self.paragraphs = []

    def handle_starttag(self, tag, attrs):
        attributes = dict(attrs)
        if tag == "div":
            if self.depth:
                self.depth += 1
            elif "view_cont" in attributes.get("class", "").split():
                self.depth = 1
        if self.depth and tag == "p":
            self.parts = []

    def handle_endtag(self, tag):
        if self.depth and tag == "div":
            self.depth -= 1
        if tag == "p" and self.parts is not None:
            self.paragraphs.append(normalize("".join(self.parts)))
            self.parts = None

    def handle_data(self, data):
        if self.parts is not None:
            self.parts.append(data)


def kogl_candidates(path, work, checker, report):
    html = path.read_text(encoding="utf-8")
    if "open_type_01." not in html or "open_type_ai." in html:
        raise ValueError("Expected page-level KOGL Type 1 without an additional AI notice")
    parser = ArticleParagraphs()
    parser.feed(html)
    if not parser.paragraphs:
        raise ValueError("No article paragraphs found")
    for index, paragraph in enumerate(parser.paragraphs, 1):
        count_stage(report, "input", paragraph)
        issues = checker.issues(paragraph, third_party=True)
        for issue in issues:
            report["raw_flags"][issue] += 1
        if issues:
            continue
        count_stage(report, "passed_checker", paragraph)
        for number, sentence in enumerate(re.split(r"(?<=[.!?])\s+", paragraph), 1):
            if len(sentence.split()) < 4 or not sentence.endswith((".", "?", "!")):
                continue
            count_stage(report, "screened_candidates", sentence)
            yield {"text": sentence, "id": f"{work['id']}/p{index}/s{number}",
                   "group": work["id"], "source": "kogl", "license": KOGL,
                   "url": work["url"], "work_notice": work["notice"]}


def replay(candidates, reviewed, report):
    available = {row["id"]: row for row in candidates}
    seen = Deduplicator()
    for row in reviewed:
        source_row = available.get(row["id"])
        if (source_row != {k: v for k, v in row.items() if k != "split"}
                or not seen.add(row["text"])):
            raise ValueError(f"Reviewed row {row['id']} no longer matches the pinned source")
        count_stage(report, "reviewed", row["text"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", choices=["tatoeba", "kogl"])
    parser.add_argument("--snapshots", required=True, type=Path)
    parser.add_argument("--report", required=True, type=Path)
    parser.add_argument("--review-candidates", type=Path, help="local review JSONL outside the repository")
    args = parser.parse_args()
    manifest = json.loads((HERE / "sources.json").read_text(encoding="utf-8"))[args.source]
    paths = {name: verify(args.snapshots / name, item["sha256"])
             for name, item in manifest["files"].items()}
    report = defaultdict(Counter)
    checker = Checker()
    if args.source == "tatoeba":
        candidates = list(tatoeba_candidates(paths, checker, report))
    else:
        candidates = [row for work in manifest["works"]
                      for row in kogl_candidates(paths[work["file"]], work, checker, report)]
    if args.review_candidates:
        if args.review_candidates.resolve().is_relative_to(HERE.parents[2]):
            parser.error("Unreviewed candidates must be written outside the repository")
        with args.review_candidates.open("x", encoding="utf-8", newline="\n") as stream:
            for row in candidates:
                stream.write(json.dumps(row, ensure_ascii=False, sort_keys=True) + "\n")
    else:
        replay(candidates, read_jsonl(HERE / "reviewed" / f"{args.source}.jsonl"), report)
    write_text(args.report, json_text(report))


if __name__ == "__main__":
    main()
