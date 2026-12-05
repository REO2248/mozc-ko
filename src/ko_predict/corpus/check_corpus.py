"""Check UTF-8 Korean corpus text. Reports contain counts and line numbers only."""

import argparse
from collections import Counter
import json
from pathlib import Path
import re
import unicodedata

HERE = Path(__file__).resolve().parent
LETTERS = re.compile(r"[가-힣]")
CORPUS_CHARS = re.compile(r"""[가-힣0-9 .,!?…:;()·%\-–“”‘’"']+""")
PII = {
    "phone": re.compile(r"(?<!\d)(?:\+?82[\s.()-]*|0)(?:1[016789]|2|[3-6][1-5]|70|80)[\s.()-]*\d{3,4}[\s.()-]*\d{4}(?!\d)"),
    "resident_number": re.compile(r"(?<!\d)\d{6}[\s.-]*[1-8]\d{6}(?!\d)"),
    "email_or_handle": re.compile(r"@|\b[a-z\d._+-]+\s*(?:\[at\]|\(at\)|골뱅이)\s*[a-z\d.-]+", re.I),
    "url": re.compile(r"https?\s*[:：]|www\.|\b[a-z\d-]+\.(?:com|net|org|kr)(?:\b|/)", re.I),
    "address": re.compile(r"[가-힣\d]{2,}(?:로|길|동|읍|면|리)\s+\d{1,5}(?:-\d{1,5})?"
                          r"(?:에서|으로|번지|에|의)?(?!\d|[가-힣])"
                          r"|(?:우편번호|도로명\s*주소)\s*[: ]*\d"),
    "school_grade": re.compile(r"(?:학교|중학|고교|초등|중등|고등|모교).{0,24}(?:[1-6일이삼사오육한두세네]\s*)?학년"
                               r"|학년.{0,24}(?:학교|중학|고교)"),
    "identity_context": re.compile(r"(?:성명|생년월일|계좌\s*번호|주민\s*번호|연락처|휴대폰\s*번호)\s*[:：]"),
}
# Korean surname + given name shape in identifying context. The list below is a
# separate safeguard for known names in neutral text and inflected forms.
NAME_CONTEXT = re.compile(
    r"(?<![가-힣])(?:남궁|황보|제갈|선우|사공|김|이|박|최|정|강|조|윤|장|임|한|오|서|신|권|황|안|송|전|홍|배|문|손|백|허|유|남|노|심|하|곽|성|차|주|우|구|민|진|지|엄|채|원|천|방|공|현|함|변|염|양|나|탁|길|류|마|봉|편|표|명|기|반|왕|금|옥|육|인)"
    r"[가-힣]{1,2}\s*(?:씨|군|양|님|학생|교수|기자|대표|선수|작가|감독|의원|박사|교사)(?:[은는이가을를의도께만]?)(?![가-힣])"
)
JOSA = r"(?:에게서|으로부터|에게|한테|께서|으로|처럼|까지|부터|만큼|보다|하고|과|와|은|는|이|가|을|를|의|도|만|랑|께|로|아|야)?"
PROFANITY = re.compile(r"씨발|시발(?!점)|씹(?:새|년|놈|팔)|개새끼|병신|좆|쌍년|미친놈|꺼져|ㅅㅂ|ㅂㅅ|시[\W_]+발")
SENSITIVE = re.compile(
    r"범죄|살인|자살|시신|사망|성폭력|폭행|피해자|가해자|실종|체포|징역|고소장|"
    r"환자|진단|치료|투약|수술|병원|장애인|유산했|임신|미성년|[아동청소년].{0,5}학대|"
    r"파산|채무|대출|월급|통장|집세"
)
SPACING = re.compile(
    r"\s+[.,!?;:%)]|[(]\s+|(?<![가-힣])(?:[할갈올볼쓸될줄]수|[할갈올볼쓸될]것|"
    r"[할갈올볼쓸될]줄|[한간온본쓴된]적|[한두세네](?:개|명|권|장|잔|병|시간))(?:씩)?"
    + JOSA + r"(?![가-힣])"
)

def read_lines(path):
    return path.read_text(encoding="utf-8").split("\n")


def normalize(line):
    return " ".join(unicodedata.normalize("NFC", line).split())


def match_key(line):
    return "".join(ch for ch in unicodedata.normalize("NFKC", line).casefold() if ch.isalnum())


class Checker:
    def __init__(self, names_path=HERE / "names.txt"):
        names = sorted(set(filter(None, read_lines(names_path))), key=lambda n: (-len(n), n))
        self.names = re.compile(r"(?<![가-힣])(?:"
                                + "|".join(map(re.escape, names))
                                + ")" + JOSA + r"(?![가-힣])") if names else None

    def issues(self, line, *, third_party=False, model=False):
        issues = set()
        nfc = unicodedata.normalize("NFC", line)
        view = unicodedata.normalize("NFKC", line)
        view = "".join(ch for ch in view if unicodedata.category(ch) != "Cf")
        compact = re.sub(r"\s+", "", view)
        for category, pattern in PII.items():
            if pattern.search(view) or (category in {"phone", "resident_number"} and pattern.search(compact)):
                issues.add(category)
        # Punctuation at word boundaries is significant for Korean name matching.
        if (self.names and self.names.search(view)) or NAME_CONTEXT.search(view):
            issues.add("name")
        if PROFANITY.search(nfc) or PROFANITY.search(compact):
            issues.add("profanity")
        if third_party and SENSITIVE.search(view):
            issues.add("sensitive_context")
        if not model and (
            line != normalize(line) or SPACING.search(nfc) or re.search(r"[가-힣]{19,}", nfc)
        ):
            issues.add("spacing")
        if not CORPUS_CHARS.fullmatch(line) or not LETTERS.search(line) or len(line) > 300:
            issues.add("format")
        if third_party and re.search(r"""["'“”‘’「」『』<>\[\]※*]""", view):
            issues.add("quoted_or_markup")
        return issues


class Deduplicator:
    """Fold punctuation/space variants and one-token edits of longer lines."""

    def __init__(self):
        self.lines = set()
        self.whole_tokens = set()
        self.omissions = set()

    def add(self, line):
        key = match_key(line)
        tokens = tuple(filter(None, map(match_key, line.split())))
        edits = ({tokens[:i] + tokens[i+1:] for i in range(len(tokens))}
                 if len(tokens) >= 9 else set())
        if (key in self.lines or tokens in self.omissions or
                not edits.isdisjoint(self.omissions) or not edits.isdisjoint(self.whole_tokens)):
            return False
        self.lines.add(key)
        self.whole_tokens.add(tokens)
        self.omissions.update(edits)
        return True


def audit(paths, checker, seen=None, *, near_duplicate=None):
    if seen is None:
        seen = Deduplicator()
    files = []
    for path in paths:
        counts = Counter()
        hits = []
        lines = path.read_text(encoding="utf-8").splitlines()
        for number, line in enumerate(lines, 1):
            issues = checker.issues(line)
            if not issues and not seen.add(line):
                issues.add("duplicate")
            if not issues and near_duplicate is not None and near_duplicate(line):
                issues.add("near_duplicate")
            if issues:
                counts.update(issues)
                hits.append({"line": number, "categories": sorted(issues)})
        if not lines:
            counts["empty"] += 1
        files.append({"file": path.name, "lines": len(lines), "eojeol": sum(len(s.split()) for s in lines),
                      "flagged_lines": len(hits) if lines else 1,
                      "categories": dict(sorted(counts.items())), "hits": hits})
    return files


def check_spacing_cases(root, checker, seen):
    hits = []
    rules = Counter()
    expressions = set()
    line_count = 0
    paths = [root / "spacing.tsv", *sorted((root / "spacing.d").glob("*.tsv"))]
    for path in paths:
        for number, entry in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            line_count += 1
            fields = entry.split("\t")
            if len(fields) != 3 or fields[0] not in {"41", "42", "43", "44", "45", "46", "47", "48", "49", "50"}:
                hits.append({"file": path.relative_to(root).as_posix(), "line": number,
                             "categories": ["rule_annotation"]})
                continue
            rule, target, sentence = fields
            issues = checker.issues(sentence)
            expression = match_key(target)
            if not expression or target not in sentence:
                issues.add("annotation_target")
            if expression in expressions:
                issues.add("duplicate_expression")
            if not issues and not seen.add(sentence):
                issues.add("duplicate")
            if issues:
                hits.append({"file": path.relative_to(root).as_posix(), "line": number,
                             "categories": sorted(issues)})
            else:
                rules[rule] += 1
                expressions.add(expression)
    return {"lines": line_count, "valid_cases": sum(rules.values()), "rules": dict(rules), "hits": hits}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", type=Path, nargs="+")
    parser.add_argument("--names", type=Path, default=HERE / "names.txt")
    parser.add_argument("--report", type=Path, required=True)
    parser.add_argument("--max-hits", type=int, default=0)
    parser.add_argument("--authored-spacing", type=Path,
                        help="authored corpus directory containing annotated spacing cases")
    args = parser.parse_args()
    if args.max_hits < 0:
        parser.error("--max-hits must be nonnegative")
    checker = Checker(args.names)
    seen = Deduplicator()
    report = audit(args.files, checker, seen)
    hit_count = sum(f["flagged_lines"] for f in report)
    if args.authored_spacing:
        spacing = check_spacing_cases(args.authored_spacing, checker, seen)
        hit_count += len(spacing["hits"])
        report = {"files": report, "annotated_spacing": spacing}
    args.report.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return int(hit_count > args.max_hits)


if __name__ == "__main__":
    raise SystemExit(main())
