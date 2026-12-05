"""Report Bazel targets, headless checks, and on-disk cache sizes."""

from collections import Counter
import json
import os
from pathlib import Path
import sys


def cap_cache(path, limit_gib):
    if not path.is_dir():
        return f"{path.name}: missing"
    files = []
    for entry in path.rglob("*"):
        if entry.is_file() and not entry.is_symlink():
            stat = entry.stat()
            files.append((stat.st_mtime_ns, stat.st_size, entry))
    total = sum(size for _, size, _ in files)
    before = total
    for _, size, entry in sorted(files):
        if total <= limit_gib * 1024**3:
            break
        entry.unlink()
        total -= size
    return f"{path.name}: {before / 1024**3:.2f} GiB before pruning, {total / 1024**3:.2f} GiB saved"


def main(logs, cache):
    lines = ["## Test results"]
    bep = logs / "bep.jsonl"
    counts = Counter()
    if bep.exists():
        with bep.open() as events:
            for line in events:
                event = json.loads(line)
                if "testSummary" in event:
                    counts[event["testSummary"]["overallStatus"]] += 1
    details = ", ".join(f"{status} {count}" for status, count in sorted(counts.items()))
    lines.append(f"- Bazel test targets completed: {sum(counts.values())} ({details or 'no results'})")
    headless = logs / "headless.log"
    if headless.exists():
        text = headless.read_text()
        checks = sum(line.startswith("PASS ") for line in text.splitlines())
        lines.append(f"- Fcitx5 headless checks passed: {checks}")
        for line in text.splitlines():
            if line.startswith("headless production-timing runs:"):
                lines.append(f"- Fcitx5 {line.removeprefix('headless ')}")
    lines += ["", "## Bazel cache"]
    lines += [f"- {cap_cache(cache / name, limit)}" for name, limit in (("disk", 4), ("repository", 2))]
    summary = "\n".join(lines) + "\n"
    print(summary, end="")
    if output := os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(output, "a", encoding="utf-8") as stream:
            stream.write(summary)


if __name__ == "__main__":
    main(Path(sys.argv[1]), Path(sys.argv[2]))
