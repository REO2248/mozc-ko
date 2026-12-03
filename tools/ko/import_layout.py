#!/usr/bin/env python3
# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

"""Import supported libhangul or Nalgaeset XML into a mozc-ko layout pair."""

import argparse
from dataclasses import dataclass, field
import json
from pathlib import Path
import re
import sys
import unicodedata
import xml.etree.ElementTree as ET

FILE_LIMIT = 64 * 1024
SOURCE_LIMIT = 1024 * 1024
ID = re.compile(r"[a-z0-9_-]{1,64}")
BUILTINS = {
    "dubeolsik", "dubeolsik-old", "sebeolsik", "sebeolsik-390",
    "sebeolsik-final", "sebeolsik-old",
}
KEY_ROWS = (
    ("1234567890-=", "!@#$%^&*()_+", [
        *(f"Digit{n}" for n in "1234567890"), "Minus", "Equal",
    ]),
    ("[]\\;',./\x60", '{}|:"<>?~', [
        "BracketLeft", "BracketRight", "Backslash", "Semicolon", "Quote",
        "Comma", "Period", "Slash", "Backquote",
    ]),
)
US_KEYS = {" ": "Space"}
for letter in "ABCDEFGHIJKLMNOPQRSTUVWXYZ":
    US_KEYS[letter.lower()] = f"Key{letter}"
    US_KEYS[letter] = f"Shift+Key{letter}"
for plain, shifted, codes in KEY_ROWS:
    for a, b, code in zip(plain, shifted, codes, strict=True):
        US_KEYS[a] = code
        US_KEYS[b] = f"Shift+{code}"

FINALS = "ㄱㄲㄳㄴㄵㄶㄷㄹㄺㄻㄼㄽㄾㄿㅀㅁㅂㅄㅅㅆㅇㅈㅊㅋㅌㅍㅎ"
INITIALS = "ㄱㄲㄴㄷㄸㄹㅁㅂㅃㅅㅆㅇㅈㅉㅊㅋㅌㅍㅎ"
OLD_SHARED = {"ㅿ": (0x1140, 0x11EB), "ㆁ": (0x114C, 0x11F0),
              "ㆆ": (0x1159, 0x11F9), "ㅸ": (0x112B, 0x11E6)}
INITIAL_FOR = {j: 0x1100 + i for i, j in enumerate(INITIALS)}
FINAL_FOR = {j: 0x11A8 + i for i, j in enumerate(FINALS)}
for letter, (initial, final) in OLD_SHARED.items():
    INITIAL_FOR[letter] = initial
    FINAL_FOR[letter] = final
COMPAT_FOR_INITIAL = {v: k for k, v in INITIAL_FOR.items()}

# Interpret documented mnemonic spellings using Unicode compatibility jamo.
MNEMONICS = dict(zip(
    ("G GG GS N NJ NH D DD R RG RM RB RS RT RP RH M B BB BS S SS Q J JJ C K T P H "
     "A AE YA YAE EO E YEO YE O WA WAE OI YO U UEO WE WI YU EU EUI I").split(),
    "ㄱㄲㄳㄴㄵㄶㄷㄸㄹㄺㄻㄼㄽㄾㄿㅀㅁㅂㅃㅄㅅㅆㅇㅈㅉㅊㅋㅌㅍㅎ"
    "ㅏㅐㅑㅒㅓㅔㅕㅖㅗㅘㅙㅚㅛㅜㅝㅞㅟㅠㅡㅢㅣ",
    strict=True,
))
MNEMONICS.update(L="ㄹ", NG="ㅇ")
MNEMONICS.update(Z="ㅿ", X="ㆆ", V="ㆁ", F="ㆍ")
NALGAESET_DENTALS = {
    "wS": 0x113C, "Sw": 0x113E, "wJ": 0x114E, "Jw": 0x1150,
    "wC": 0x1154, "Cw": 0x1155,
}


class LayoutImportError(ValueError):
    """The source is malformed or uses a feature the importer cannot translate."""


class LayoutXml(ET.TreeBuilder):
    def doctype(self, name, pubid, system):
        raise LayoutImportError("XML DOCTYPE is unsupported")


def read_xml(path):
    try:
        with path.open("rb") as stream:
            contents = stream.read(SOURCE_LIMIT + 1)
        if len(contents) > SOURCE_LIMIT:
            raise LayoutImportError("XML exceeds 1 MiB")
        return ET.fromstring(contents, parser=ET.XMLParser(target=LayoutXml()))
    except (ET.ParseError, OSError, LayoutImportError) as exc:
        raise LayoutImportError(f"{path}: {exc}") from exc
    except (LookupError, ValueError) as exc:
        raise LayoutImportError(
            f"{path}: {exc}. Save the XML as UTF-8 or UTF-16."
        ) from exc


def number(value):
    if re.fullmatch(r"0[xX][0-9A-Fa-f]{1,8}", value):
        return int(value[2:], 16)
    if re.fullmatch(r"[0-9]{1,10}", value):
        return int(value)
    raise LayoutImportError(f"expected a decimal or hexadecimal integer, got {value!r}")


def role(cp):
    for tag, low, high in (
        ("L", 0x1100, 0x115F), ("L", 0xA960, 0xA97C),
        ("V", 0x1160, 0x11A7), ("V", 0xD7B0, 0xD7C6),
        ("T", 0x11A8, 0x11FF), ("T", 0xD7CB, 0xD7FB),
    ):
        if low <= cp <= high:
            return tag
    return None


def jamo(cp):
    tag = role(cp)
    if tag is None:
        raise LayoutImportError(f"U+{cp:04X} is not a conjoining jamo")
    return f"{tag}U+{cp:04X}"


def final_for_initial(cp):
    letter = COMPAT_FOR_INITIAL.get(cp)
    if letter is not None:
        return FINAL_FOR.get(letter)
    name = unicodedata.name(chr(cp), "")
    try:
        return ord(unicodedata.lookup(name.replace("CHOSEONG", "JONGSEONG")))
    except KeyError:
        return None


def shared_initial(cp):
    if cp in COMPAT_FOR_INITIAL:
        return "C" + COMPAT_FOR_INITIAL[cp]
    final = final_for_initial(cp)
    return f"CU+{cp:04X}/U+{final:04X}" if final else jamo(cp)


def physical(value):
    if value < 128 and chr(value) in US_KEYS:
        return US_KEYS[chr(value)]
    raise LayoutImportError(f"key 0x{value:X} is outside the supported US-QWERTY positions")


def text_character(cp):
    if cp > 0x10FFFF or unicodedata.category(chr(cp)) in {"Cc", "Cs"}:
        raise LayoutImportError(f"U+{cp:04X} is not a supported output character")
    return chr(cp)


def quote(value):
    return json.dumps(value, ensure_ascii=False)


@dataclass
class Layout:
    name: str
    keys: dict = field(default_factory=dict)
    combine: dict = field(default_factory=dict)
    options: dict = field(default_factory=dict)
    base: str = ""

    def add_key(self, code, field_name, value):
        if code in self.keys:
            raise LayoutImportError(f"duplicate mapping for {code}")
        self.keys[code] = field_name, value

    def add_combination(self, first, second, result, group=""):
        a, b, to = (jamo(cp) for cp in (first, second, result))
        if a[0] != b[0] or a[0] != to[0] or first == result:
            raise LayoutImportError(f"unsupported combination {a} + {b} → {to}")
        pair = a, b
        rule = to, group
        if pair in self.combine and self.combine[pair] != rule:
            raise LayoutImportError(f"conflicting combinations for {a} + {b}")
        self.combine[pair] = rule

    def render(self, layout_id):
        if not self.keys:
            raise LayoutImportError("no supported keys in the source")
        if (not self.name or len(self.name.encode("utf-8")) > 256
                or re.search(r"[\x00-\x1f\x7f]", self.name)):
            raise LayoutImportError("layout name must be one line of UTF-8 (1–256 bytes)")
        header = f"id: {quote(layout_id)}\nname: {quote(self.name)}\n"
        keymap = [header, f"automaton: {quote(layout_id)}\n"]
        for code, (field_name, output) in self.keys.items():
            keymap.append(f"key {{ key: {quote(code)} {field_name}: {quote(output)} }}\n")
        automaton = [header]
        if self.base:
            automaton.append(f"base: {quote(self.base)}\n")
        if self.options:
            automaton += ["options {\n", *(
                f"  {k}: {v}\n" for k, v in self.options.items()
            ), "}\n"]
        for (a, b), (to, group) in self.combine.items():
            flag = f" group: {group}" if group else ""
            automaton.append(
                f"combine {{ a: {quote(a)} b: {quote(b)} result: {quote(to)}{flag} }}\n"
            )
        return "".join(keymap), "".join(automaton)


def libhangul(path, root):
    keyboard_type = root.get("type")
    if keyboard_type not in {"jamo", "jaso", "jamo-yet", "jaso-yet"}:
        raise LayoutImportError(f"unsupported libhangul keyboard type {keyboard_type!r}")
    shared = keyboard_type.startswith("jamo")
    layout = Layout(root.findtext("name") or root.get("id") or path.stem)
    layout.options.update(
        order="STRICT", move_final="true" if shared else "false",
        non_choseong_combine="true" if shared else "false",
        isolated_jamo="CONJOINING" if keyboard_type.endswith("-yet") else "COMPAT",
        tense_by_double_stroke="false",
    )
    maps = root.findall("map")
    if len(maps) != 1 or maps[0].get("id") != "0":
        raise LayoutImportError("expected exactly one libhangul <map id='0'>")
    for item in maps[0]:
        if item.tag != "item":
            raise LayoutImportError(f"unsupported element <{item.tag}> in map")
        code = physical(number(item.attrib["key"]))
        cp = number(item.attrib["value"])
        if cp == 0:
            continue
        if shared and role(cp) == "L":
            layout.add_key(code, "jamo", shared_initial(cp))
        elif role(cp):
            layout.add_key(code, "jamo", jamo(cp))
        else:
            layout.add_key(code, "text", text_character(cp))

    tables = list(root.findall("combination"))
    for include in root.findall("include"):
        name = include.attrib["file"]
        if not re.fullmatch(r"[A-Za-z0-9_-]+\.xml", name):
            raise LayoutImportError("expected an adjacent .xml filename in <include>")
        adjacent = path.parent / name
        if adjacent.is_symlink():
            raise LayoutImportError(f"symlinked include is unsupported: {name}")
        tables.append(read_xml(adjacent))
        if len(tables) > 1:
            raise LayoutImportError("multiple libhangul combination tables are unsupported")
    unsupported = {e.tag for e in root} - {"name", "map", "combination", "include"}
    if unsupported:
        raise LayoutImportError(f"unsupported libhangul elements: {', '.join(sorted(unsupported))}")
    if len(tables) > 1:
        raise LayoutImportError("multiple libhangul combination tables are unsupported")
    for table in tables:
        if table.tag != "combination" or table.get("id") != "0":
            raise LayoutImportError("expected <combination id='0'>")
        for item in table:
            if item.tag != "item":
                raise LayoutImportError(f"unsupported element <{item.tag}> in combination")
            a, b, result = (number(item.attrib[key]) for key in ("first", "second", "result"))
            if role(a) == role(b) == "L" and role(result) == "T":
                # Libhangul can form a final from a pair of shared consonants.
                # Mozc applies the equivalent final rule when that option is on.
                if not shared:
                    continue
                a, b = (final_for_initial(cp) for cp in (a, b))
                if a is None or b is None:
                    raise LayoutImportError("cannot convert an initial-to-final rule")
            group = ""
            if a == b and role(a) in {"L", "T"}:
                # libhangul restricts repeated consonants in modern jamo mode.
                if keyboard_type == "jamo":
                    group = "TENSE_BY_DOUBLE_STROKE"
            elif role(a) in {"T", "V"}:
                group = ("COMPOUND_FINAL_BY_STROKES" if role(a) == "T"
                         else "COMPOUND_VOWEL_BY_STROKES")
            layout.add_combination(a, b, result, group)
    return layout


def nalgaeset_jamo(value, required_role=None):
    if value in NALGAESET_DENTALS:
        cp = NALGAESET_DENTALS[value]
    else:
        if not re.fullmatch(r"(?:_[A-Z]+|[A-Z]+_?)", value):
            raise LayoutImportError(f"unsupported 날개셋 jamo expression {value!r}")
        token = value.strip("_")
        # The formula language uses bare single letters for variables.
        if required_role is None and value == token and len(token) == 1:
            raise LayoutImportError(f"unsupported 날개셋 variable {value!r}")
        letter = MNEMONICS.get(token)
        if letter is None:
            raise LayoutImportError(f"unknown 날개셋 jamo mnemonic {value!r}")
        if required_role == "T" or (required_role is None and value.startswith("_")):
            cp = FINAL_FOR.get(letter, 0)
        elif "ㅏ" <= letter <= "ㅣ" or letter == "ㆍ":
            cp = ord(unicodedata.normalize("NFKD", letter))
        else:
            cp = INITIAL_FOR.get(letter, 0)
    if not role(cp) or (required_role is not None and role(cp) != required_role):
        raise LayoutImportError(f"{value!r} does not name an applicable conjoining jamo")
    return cp


def nalgaeset_automaton(layout, setting):
    if setting.tag == "AutomataTable":
        tables = [setting]
    elif setting.tag in {"GeneratorSetting", "ConfigurationScheme"}:
        tables = list(setting)
    else:
        raise LayoutImportError(
            "expected a 날개셋 GeneratorSetting, AutomataTable or ConfigurationScheme"
        )
    seen = set()
    for table in tables:
        if table.tag in seen:
            raise LayoutImportError(f"duplicate 날개셋 <{table.tag}>")
        seen.add(table.tag)
        if table.tag == "AutomataTable":
            if (len(table) or table.get("predefined", "SEQUENTIAL") != "SEQUENTIAL"
                    or number(table.get("default", "0")) != 0):
                raise LayoutImportError("only the 날개셋 SEQUENTIAL preset is supported")
            layout.options["order"] = "STRICT"
        elif table.tag == "UnitMixTable":
            preset = table.get("predefined", "")
            if preset not in {"", "SEBEOLSIK", "DOOBEOLSIK"}:
                raise LayoutImportError(f"unsupported 날개셋 UnitMixTable preset {preset!r}")
            layout.base = {"": "", "SEBEOLSIK": "sebeolsik",
                           "DOOBEOLSIK": "dubeolsik"}[preset]
            for item in table:
                tag = {"CHO": "L", "JUNG": "V", "JONG": "T"}.get(item.get("unit"))
                if item.tag != "UnitMix" or not tag:
                    raise LayoutImportError("expected a CHO, JUNG or JONG UnitMix rule")
                layout.add_combination(*(nalgaeset_jamo(item.attrib[key], tag)
                                         for key in ("a", "b", "to")))
        elif table.tag in {"VirtualUnitTable", "JackolanternTable", "Extra"} and (
            not len(table) and not table.attrib
        ):
            continue
        else:
            raise LayoutImportError(f"unsupported 날개셋 generator table <{table.tag}>")


def nalgaeset(path, root, automaton_path):
    generator = None
    if root.tag == "KeyTable":
        table = root
    elif root.tag == "InputEntry":
        schemes = root.findall("InputSchemeSetting")
        generators = root.findall("GeneratorSetting")
        if (len(schemes) != 1 or len(schemes[0]) != 1
                or schemes[0][0].tag != "KeyTable"
                or len(generators) > 1 or len(root) != len(schemes) + len(generators)):
            raise LayoutImportError("expected one simple InputSchemeSetting and optional GeneratorSetting")
        table = schemes[0][0]
        generator = generators[0] if generators else None
    else:
        raise LayoutImportError("expected a 날개셋 .key (KeyTable) or .ist (InputEntry) XML")
    if automaton_path is not None:
        if generator is not None:
            raise LayoutImportError("input already specifies a generator")
        generator = read_xml(automaton_path)

    layout = Layout(table.get("name") or path.stem)
    two_set = False
    low = number(table.get("from", "32"))
    high = number(table.get("to", "126"))
    if not 32 <= low <= high <= 126:
        raise LayoutImportError("날개셋 KeyTable range must be within 32–126")
    for key in table:
        if key.tag != "Key":
            raise LayoutImportError(f"unsupported 날개셋 key table element <{key.tag}>")
        index = number(key.attrib["at"])
        if not low <= index <= high:
            raise LayoutImportError(f"key {index} is outside the KeyTable range")
        code = physical(index)
        value = key.attrib["value"].strip()
        try:
            tag, bar, operand = value.partition("|")
            if bar and tag.strip() in {"H3", "H2", "H2J"}:
                tag = tag.strip()
                required = {"H3": None, "H2": "L", "H2J": "V"}[tag]
                operand = operand.strip()
                if re.fullmatch(r"[A-Z]", operand):
                    raise LayoutImportError(f"unsupported 날개셋 variable {operand!r}")
                cp = nalgaeset_jamo(operand, required)
                output = shared_initial(cp) if tag == "H2" else jamo(cp)
                layout.add_key(code, "jamo", output)
                two_set |= tag != "H3"
            else:
                cp = number(value)
                if cp:
                    layout.add_key(code, "text", text_character(cp))
        except LayoutImportError as exc:
            raise LayoutImportError(f"{code}: {exc}") from exc
    layout.base = "dubeolsik" if two_set else "sebeolsik"
    if generator is not None:
        nalgaeset_automaton(layout, generator)
    if two_set:
        layout.options.update(move_final="true", non_choseong_combine="true")
    return layout


def write_pair(directory, layout_id, pair):
    contents = [text.encode("utf-8") for text in pair]
    if max(map(len, contents)) > FILE_LIMIT:
        raise LayoutImportError("converted textproto exceeds the loader's 64 KiB limit")
    directory.mkdir(parents=True, exist_ok=True)
    automaton = directory / f"automaton_{layout_id}.textproto"
    keymap = directory / f"keymap_{layout_id}.textproto"
    created = []
    try:
        for path, data in zip((automaton, keymap), reversed(contents), strict=True):
            with path.open("xb") as stream:
                created.append(path)
                stream.write(data)
    except OSError:
        for path in created:
            path.unlink(missing_ok=True)
        raise
    return keymap, automaton


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--id", required=True, help="unique mozc-ko layout ID")
    parser.add_argument("--output", required=True, type=Path, help="output directory")
    parser.add_argument("--name", help="override the display name")
    parser.add_argument("--nalgaeset-automaton", type=Path, help="separate automaton XML")
    args = parser.parse_args(argv)
    try:
        if not ID.fullmatch(args.id) or args.id in BUILTINS:
            raise LayoutImportError("use a new ID (1–64 lowercase ASCII letters, digits, _ or -)")
        root = read_xml(args.source)
        if root.tag == "hangul-keyboard":
            if args.nalgaeset_automaton is not None:
                raise LayoutImportError("--nalgaeset-automaton is only for 날개셋 inputs")
            layout = libhangul(args.source, root)
        else:
            layout = nalgaeset(args.source, root, args.nalgaeset_automaton)
        if args.name is not None:
            layout.name = args.name
        for path in write_pair(args.output, args.id, layout.render(args.id)):
            print(path)
    except (LayoutImportError, OSError, KeyError) as exc:
        print(f"{args.source}: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.stdout.reconfigure(errors="backslashreplace")
    sys.stderr.reconfigure(errors="backslashreplace")
    sys.exit(main())
