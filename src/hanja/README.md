# Korean Hanja and symbol data

The `//hanja:dictionary` C++ library reads the two binaries built by
`//hanja:data`. On Windows, follow the toolchain setup and PATH instructions in
the [build recipe](../../docs/build-windows-ko.md). Run these commands from
`src`.

```sh
bazelisk build --config release_build //hanja:data
bazelisk test --config release_build --test_output=all //hanja/...
bazelisk run --config release_build //hanja:dictionary_benchmark -- --benchmark_min_time=0.2s --benchmark_repetitions=3 --benchmark_report_aggregates_only=true
```

## Lookups

Call `Dictionary::Open` and `SymbolTable::Open` with byte views of the
generated files. Both validate the binary layout and return an empty optional
on failure. They can read directly from a file mapping. Keep the backing bytes
alive and immutable while using the tables or any returned strings. Open and
validate the tables during initialization, outside the key event handler.

- `LookupExact("학교")` returns `學校`, then `學敎`. Every exact key
  preserves the candidate order in the pinned dictionary.
- `LookupPrefix("한국", limit)` returns matching dictionary keys in UTF-8
  order, including the exact key first and then longer keys such as
  `한국어`. The total number of results is bounded by `limit`.
- Pass `ReadingContext::kWordInitial` for a single-syllable lookup when
  the caller identifies a word boundary. The generator uses §10–12
  initial-consonant changes on native readings, preserving the final
  consonant. This appends only single-ideograph aliases missing under the
  new reading. For example, the dictionary has `女` under both `녀` and `여`.
  The extra `여` candidates can include `䋈` from `녀`, flagged as a
  variant. Whole-word and prefix lookups use the attested keys, including
  the separate spellings `여자`, `녀자` and `남녀`.
  [한글 맞춤법 §§10–12](https://www.korean.go.kr/kornorms/m/m_regltn.do?regltn_code=0001)
- `LookupAnnotations("學")` returns the source reading `학` and label
  `배울 학`. A polyphonic character can have multiple reading/label pairs.
  The returned annotation is display text for the candidate UI.
- `SymbolTable::Lookup("ㅁ")` takes a compatibility jamo from a standalone
  consonant preedit. It preserves the pinned table's order, including
  `※`, `☆`, then `★`. All 18 consonant groups use the libhangul ordering
  documented in the project research. `ㅉ` has no group.

Pass NFC UTF-8 for reading keys. The caller owns normalization and mapping to
the original preedit or selection range. Payloads preserve the source Unicode
sequences, including compatibility ideographs and fullwidth symbols.

## Data and attribution

The original annotations from BSD-3-Clause `hanja.txt` provide Korean
뜻·음. The compiler keeps them verbatim, including alternate labels and
empty entries. Unihan `kHangul` supplies readings and `kDefinition` gives
English glosses. Both are suitable for potential Unicode-licensed
supplements, while libhangul provides Korean labels in this release.
[Unihan field definitions](https://www.unicode.org/reports/tr38/#AlphabeticalListing)
and [Unicode license](https://www.unicode.org/license.txt)

| Generated file | Bytes | Contents |
| --- | ---: | --- |
| `hanja.bin` | 7,828,263 | 303,495 candidates over 222,709 readings, 2,096 derived aliases over 43 readings, and 7,757 labels over 7,374 ideographs |
| `symbols.bin` | 4,984 | 988 symbols across 18 consonants |

See the [source manifest and distribution notice](../third_party/libhangul/README.md).
When bundling the generated tables in an installer, include the notice from
`//hanja:data`.

## Binary layout

`hanja.bin` starts with `MKH1` and two little-endian 32-bit offsets
to the alias and annotation tables. The primary reading table starts
immediately after that header. `symbols.bin` starts with `MKS1`
followed by a single table.

Each table starts with a little-endian 32-bit key count. The index has
one pair of 32-bit offsets per key, plus a final pair with the lengths of
the key and record pools. Offsets are relative to their respective pools.
The UTF-8 key pool and record pool follow the index. Records contain a
one-byte text length, a one-byte annotation length, and the corresponding
UTF-8 bytes. In the annotation table, the record text is the source reading.
A lookup binary-searches the keys and decodes only the records it returns.

The benchmark reports byte sizes and warm lookup time with the generated
tables in memory. `Hanja/Open` measures one-time validation of resident bytes.
File mapping, cold I/O and TSF candidate display are separate integration
measurements.
