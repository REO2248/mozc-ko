"""Korean CC0 corpus acceptance metrics."""

from collections import Counter, defaultdict
import re
import unicodedata

from check_corpus import Deduplicator, match_key

MIN_TOKENS = 50_000
MIN_TYPES = 15_000
MIN_TYPE_TOKEN_RATIO = 0.25
MAX_CLAUSE_REUSE = 2
MAX_NEAR_DUPLICATE_RATE = 0.01
MIN_DOMAINS = 30
MIN_SPACING_CASES = 1_000

# Keep interior decimal and thousands separators intact.
CLAUSE_END = re.compile(r"(?<![0-9])[,.]|[,.](?![0-9])|[!?…:;]")


def eojeol(line):
    for token in unicodedata.normalize("NFKC", line).split():
        token = re.sub(r"^\W+|\W+$", "", token)
        if token:
            yield token


def adjacent_pairs(tokens):
    return set(zip(tokens, tokens[1:]))


class AdjacentPairIndex:
    """Find near-duplicates with an inverted index of normalized eojeol pairs."""

    def __init__(self):
        self.sizes = []
        self.postings = defaultdict(list)

    def add(self, pairs):
        if len(pairs) >= 6:
            index = len(self.sizes)
            self.sizes.append(len(pairs))
            for pair in pairs:
                self.postings[pair].append(index)

    def matches(self, pairs, *, containment=False):
        # Require six different pairs to avoid clustering common short messages.
        if len(pairs) < 6:
            return False
        hits = Counter(i for pair in pairs for i in self.postings.get(pair, ()))
        return any(
            5 * overlap >= 4 * (len(pairs) + self.sizes[i] - overlap)
            or (containment and overlap == min(len(pairs), self.sizes[i]))
            for i, overlap in hits.items()
        )

    def overlaps_training(self, line):
        return self.matches(adjacent_pairs(tuple(eojeol(line))), containment=True)


def diversity(lines):
    vocab = Counter()
    clauses = Counter()
    fragments = Counter()
    seen = Deduplicator()
    pair_index = AdjacentPairIndex()
    near = 0
    for line in lines:
        tokens = tuple(eojeol(line))
        vocab.update(tokens)
        clauses.update(key for part in CLAUSE_END.split(line) if (key := match_key(part)))
        fragments.update(set(zip(tokens, tokens[1:], tokens[2:], tokens[3:], tokens[4:])))
        duplicate = not seen.add(line)

        pairs = adjacent_pairs(tokens)
        near += duplicate or pair_index.matches(pairs)
        pair_index.add(pairs)

    token_count = sum(vocab.values())
    line_count = len(lines)
    return {
        "lines": line_count,
        "eojeol_tokens": token_count,
        "eojeol_types": len(vocab),
        "type_token_ratio": len(vocab) / token_count if token_count else 0.0,
        "max_clause_reuse": max(clauses.values(), default=0),
        "clauses_used_more_than_twice": sum(n > MAX_CLAUSE_REUSE for n in clauses.values()),
        "max_five_eojeol_reuse": max(fragments.values(), default=0),
        "near_duplicate_lines": near,
        "near_duplicate_rate": near / line_count if line_count else 0.0,
    }


def lexical_failures(metrics):
    criteria = {
        "eojeol_tokens": metrics["eojeol_tokens"] >= MIN_TOKENS,
        "eojeol_types": metrics["eojeol_types"] >= MIN_TYPES,
        "type_token_ratio": metrics["type_token_ratio"] >= MIN_TYPE_TOKEN_RATIO,
    }
    return [name for name, passed in criteria.items() if not passed]


def diversity_failures(metrics, domains, spacing_cases, *, batches=None):
    if batches is None:
        failures = lexical_failures(metrics)
    else:
        failures = [f"{batch}.{failure}" for batch, values in batches.items()
                    for failure in lexical_failures(values)]
    criteria = {
        "max_clause_reuse": metrics["max_clause_reuse"] <= MAX_CLAUSE_REUSE,
        "near_duplicate_rate": metrics["near_duplicate_rate"] <= MAX_NEAR_DUPLICATE_RATE,
        "domains": domains >= MIN_DOMAINS,
        "spacing_cases": spacing_cases >= MIN_SPACING_CASES,
    }
    return failures + [name for name, passed in criteria.items() if not passed]
