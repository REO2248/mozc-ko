# SPDX-License-Identifier: BSD-3-Clause
"""Extract the canonical NFC tables from the Unicode 17.0.0 UCD."""

import argparse
from pathlib import Path


def generate(unicode_data, normalization_props, output):
  exclusions = set()
  for line in normalization_props.read_text(encoding="utf-8").splitlines():
    fields = line.split("#", 1)[0].split(";")
    if len(fields) < 2 or fields[1].strip() != "Full_Composition_Exclusion":
      continue
    first, _, last = fields[0].strip().partition("..")
    exclusions.update(range(int(first, 16), int(last or first, 16) + 1))

  classes = []
  decompositions = []
  compositions = []
  for line in unicode_data.read_text(encoding="utf-8").splitlines():
    fields = line.split(";")
    cp = int(fields[0], 16)
    ccc = int(fields[3])
    if ccc:
      if fields[1].endswith(("First>", "Last>")):
        raise ValueError("Unexpected range with nonzero combining class")
      classes.append((cp, ccc))
    mapping = fields[5]
    if not mapping or mapping.startswith("<"):
      continue
    first, *rest = (int(point, 16) for point in mapping.split())
    second = rest[0] if rest else 0
    if len(rest) > 1:
      raise ValueError(f"Unexpected canonical decomposition of {cp:X}")
    decompositions.append((cp, first, second))
    if second and cp not in exclusions:
      compositions.append((first, second, cp))

  with output.open("w", encoding="utf-8", newline="\n") as out:
    out.write("// Generated from Unicode 17.0.0 UnicodeData.txt and\n")
    out.write("// DerivedNormalizationProps.txt. Copyright © 2025 Unicode, Inc.\n")
    out.write("// SPDX-License-Identifier: Unicode-3.0 (see LICENSE.unicode)\n")
    for kind, name, rows in (
        ("CombiningClass", "kCombiningClasses", classes),
        ("Decomposition", "kDecompositions", decompositions),
        ("Composition", "kCompositions", compositions),
    ):
      out.write(f"\nconstexpr {kind} {name}[] = {{\n")
      for row in sorted(rows):
        out.write("    {" + ", ".join(f"0x{n:X}" for n in row) + "},\n")
      out.write("};\n")


if __name__ == "__main__":
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument("unicode_data", type=Path)
  parser.add_argument("normalization_props", type=Path)
  parser.add_argument("output", type=Path)
  args = parser.parse_args()
  generate(args.unicode_data, args.normalization_props, args.output)
