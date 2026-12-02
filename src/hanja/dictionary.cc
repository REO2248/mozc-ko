#include "hanja/dictionary.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "base/strings/unicode.h"

namespace mozc::hanja {
namespace {

uint32_t ReadUint32(std::string_view bytes, size_t offset) {
  uint32_t value = 0;
  for (int i = 0; i < 4; ++i) {
    value |=
        static_cast<uint32_t>(static_cast<unsigned char>(bytes[offset + i]))
        << (8 * i);
  }
  return value;
}

void AppendCandidates(std::string_view reading, std::string_view values,
                      bool is_variant, size_t limit,
                      std::vector<Candidate>& result) {
  while (!values.empty() && result.size() < limit) {
    const auto [text, annotation] = internal::Table::Next(values);
    result.push_back({reading, text, annotation, is_variant});
  }
}

}  // namespace

namespace internal {

std::optional<Table> Table::Open(std::string_view bytes) {
  // A count and two offsets per key, plus a final pair of end offsets.
  if (bytes.size() < 12) {
    return std::nullopt;
  }
  const uint32_t size = ReadUint32(bytes, 0);
  if (size > (bytes.size() - 12) / 8) {
    return std::nullopt;
  }

  Table table;
  table.size_ = size;
  table.index_ = bytes.substr(4, 8 * (static_cast<size_t>(size) + 1));
  bytes.remove_prefix(4 + table.index_.size());
  const uint32_t key_bytes = table.Offset(size, 0);
  if (key_bytes > bytes.size() ||
      table.Offset(size, 4) != bytes.size() - key_bytes ||
      table.Offset(0, 0) != 0 || table.Offset(0, 4) != 0) {
    return std::nullopt;
  }
  table.keys_ = bytes.substr(0, key_bytes);
  table.data_ = bytes.substr(key_bytes);

  std::string_view previous;
  for (uint32_t i = 0; i < size; ++i) {
    const uint32_t key_end = table.Offset(i + 1, 0);
    const uint32_t data_end = table.Offset(i + 1, 4);
    if (key_end <= table.Offset(i, 0) || key_end > key_bytes ||
        data_end <= table.Offset(i, 4) || data_end > table.data_.size()) {
      return std::nullopt;
    }
    const std::string_view key = table.Key(i);
    if (key <= previous || !strings::IsValidUtf8(key)) {
      return std::nullopt;
    }
    previous = key;
    std::string_view values = table.ValuesAt(i);
    while (!values.empty()) {
      if (values.size() < 2 || values[0] == 0) {
        return std::nullopt;
      }
      const size_t text_size = static_cast<unsigned char>(values[0]);
      const size_t annotation_size = static_cast<unsigned char>(values[1]);
      const size_t record_size = 2 + text_size + annotation_size;
      if (record_size > values.size() ||
          !strings::IsValidUtf8(values.substr(2, text_size)) ||
          !strings::IsValidUtf8(
              values.substr(2 + text_size, annotation_size))) {
        return std::nullopt;
      }
      values.remove_prefix(record_size);
    }
  }
  return table;
}

uint32_t Table::Offset(uint32_t index, int field) const {
  return ReadUint32(index_, 8 * static_cast<size_t>(index) + field);
}

uint32_t Table::LowerBound(std::string_view key) const {
  uint32_t first = 0;
  uint32_t last = size_;
  while (first < last) {
    const uint32_t middle = first + (last - first) / 2;
    if (Key(middle) < key) {
      first = middle + 1;
    } else {
      last = middle;
    }
  }
  return first;
}

std::string_view Table::Key(uint32_t index) const {
  const uint32_t begin = Offset(index, 0);
  return keys_.substr(begin, Offset(index + 1, 0) - begin);
}

std::string_view Table::ValuesAt(uint32_t index) const {
  const uint32_t begin = Offset(index, 4);
  return data_.substr(begin, Offset(index + 1, 4) - begin);
}

std::string_view Table::Find(std::string_view key) const {
  const uint32_t index = LowerBound(key);
  return index < size_ && Key(index) == key ? ValuesAt(index)
                                            : std::string_view();
}

std::pair<std::string_view, std::string_view> Table::Next(
    std::string_view& values) {
  const size_t text_size = static_cast<unsigned char>(values[0]);
  const size_t annotation_size = static_cast<unsigned char>(values[1]);
  const std::string_view text = values.substr(2, text_size);
  const std::string_view annotation =
      values.substr(2 + text_size, annotation_size);
  values.remove_prefix(2 + text_size + annotation_size);
  return {text, annotation};
}

}  // namespace internal

std::optional<Dictionary> Dictionary::Open(std::string_view bytes) {
  if (bytes.size() < 12 || !bytes.starts_with("MKH1")) {
    return std::nullopt;
  }
  const uint32_t alias_start = ReadUint32(bytes, 4);
  const uint32_t annotation_start = ReadUint32(bytes, 8);
  if (alias_start < 12 || alias_start > annotation_start ||
      annotation_start > bytes.size()) {
    return std::nullopt;
  }
  const auto readings =
      internal::Table::Open(bytes.substr(12, alias_start - 12));
  const auto aliases = internal::Table::Open(
      bytes.substr(alias_start, annotation_start - alias_start));
  const auto annotations =
      internal::Table::Open(bytes.substr(annotation_start));
  if (!readings || !aliases || !annotations) {
    return std::nullopt;
  }
  return Dictionary(*readings, *aliases, *annotations);
}

std::vector<Candidate> Dictionary::LookupExact(std::string_view reading,
                                               ReadingContext context,
                                               size_t limit) const {
  std::vector<Candidate> result;
  const uint32_t index = readings_.LowerBound(reading);
  if (index < readings_.size() && readings_.Key(index) == reading) {
    AppendCandidates(readings_.Key(index), readings_.ValuesAt(index), false,
                     limit, result);
  }
  if (context == ReadingContext::kWordInitial && result.size() < limit) {
    const uint32_t alias = aliases_.LowerBound(reading);
    if (alias < aliases_.size() && aliases_.Key(alias) == reading) {
      AppendCandidates(aliases_.Key(alias), aliases_.ValuesAt(alias), true,
                       limit, result);
    }
  }
  return result;
}

std::vector<Candidate> Dictionary::LookupPrefix(std::string_view prefix,
                                                size_t limit) const {
  std::vector<Candidate> result;
  if (prefix.empty() || limit == 0) {
    return result;
  }
  for (uint32_t index = readings_.LowerBound(prefix);
       index < readings_.size() && result.size() < limit; ++index) {
    const std::string_view key = readings_.Key(index);
    if (!key.starts_with(prefix)) {
      break;
    }
    // A truncated UTF-8 sequence cannot be a reading prefix.
    if (key.size() > prefix.size() &&
        (static_cast<unsigned char>(key[prefix.size()]) & 0xC0) == 0x80) {
      break;
    }
    AppendCandidates(key, readings_.ValuesAt(index), false, limit, result);
  }
  return result;
}

std::vector<Annotation> Dictionary::LookupAnnotations(
    std::string_view ideograph) const {
  std::vector<Annotation> result;
  std::string_view values = annotations_.Find(ideograph);
  while (!values.empty()) {
    const auto [reading, text] = internal::Table::Next(values);
    result.push_back({reading, text});
  }
  return result;
}

std::optional<SymbolTable> SymbolTable::Open(std::string_view bytes) {
  if (!bytes.starts_with("MKS1")) {
    return std::nullopt;
  }
  const auto symbols = internal::Table::Open(bytes.substr(4));
  if (!symbols) {
    return std::nullopt;
  }
  return SymbolTable(*symbols);
}

std::vector<std::string_view> SymbolTable::Lookup(
    std::string_view consonant) const {
  std::vector<std::string_view> result;
  std::string_view values = symbols_.Find(consonant);
  while (!values.empty()) {
    result.push_back(internal::Table::Next(values).first);
  }
  return result;
}

}  // namespace mozc::hanja
