#ifndef MOZC_KO_PREDICT_PREDICTOR_H_
#define MOZC_KO_PREDICT_PREDICTOR_H_

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mozc::ko_predict {

enum class FieldMode {
  kSensitive,    // Suppress suggestions and learning.
  kStandard,     // Use the bundled model only.
  kPersonalized  // Use the bundled model and local history.
};

// All text is UTF-8. Callers serialize access, supply Unix seconds for history
// decay, and keep stream I/O off their key handling path.
class Predictor {
 public:
  struct HistorySnapshot {
    struct Word {
      std::string context;
      std::string surface;
      uint16_t count;
      int64_t last_used;
    };
    struct Ending {
      uint32_t ending;
      uint16_t count;
      int64_t last_used;
    };
    struct Boundary {
      uint64_t key;
      bool space;
      uint16_t count;
      int64_t last_used;
    };
    std::vector<Word> words;
    std::vector<Ending> endings;
    std::vector<Boundary> boundaries;
  };

  static constexpr size_t kMaxCandidates = 5;
  static constexpr size_t kMaxHistoryEntries = 4096;
  static constexpr size_t kMaxHistoryBytes = 1024 * 1024;

  // Owns the read-only model bytes. Accepts a distribution bundle containing
  // its notice, or a raw model for local evaluation. Returns null on error.
  static std::unique_ptr<Predictor> FromModel(std::string model);
  // Same validation as FromModel. The immutable bytes must outlive Predictor.
  static std::unique_ptr<Predictor> FromModelView(std::string_view model);
  ~Predictor();

  // Supports modern NFC syllables and modern conjoining jamo. A trailing
  // compatibility jamo can match the next onset, medial, or current coda.
  // Pass the whole active eojeol, including any earlier composed syllables.
  // Each NFC result replaces that whole range, up to kMaxCandidates results.
  std::vector<std::string> Complete(std::string_view prefix, FieldMode mode,
                                    int64_t now,
                                    size_t limit = kMaxCandidates) const;

  // Composition-aware completion. `committed` is the already committed part
  // of the active eojeol; initial/medial/final are the conjoining jamo slot
  // values of the syllable under composition, or 0 when absent. Besides the
  // exact flattened query this tries the final-reattached reading used when a
  // vowel moves a coda forward (닭 + ㅣ is displayed as 달기).
  std::vector<std::string> CompleteComposition(
      std::string_view committed, char32_t initial, char32_t medial,
      char32_t final, FieldMode mode, int64_t now,
      size_t limit = kMaxCandidates) const;

  // Call only on an explicit space after committing an eojeol. An empty or
  // unknown previous word uses unigram backoff. Results contain no spaces.
  std::vector<std::string> NextAfterSpace(std::string_view previous,
                                          FieldMode mode, int64_t now,
                                          size_t limit = kMaxCandidates) const;

  // Learn only an explicitly accepted completion or a pair of eojeol committed
  // in the same context. Each word must be 1–32 precomposed Hangul syllables.
  void LearnCompletion(std::string_view word, FieldMode mode, int64_t now);
  void LearnPair(std::string_view previous, std::string_view word,
                 FieldMode mode, int64_t now);

  // Boundary keys are opaque caller-supplied hashes. Two matching corrections
  // activate a preference; opposing corrections replace it. Preferences are
  // in-memory, decay like word history, and are cleared with it.
  void LearnBoundary(uint64_t key, bool space, FieldMode mode, int64_t now);
  std::optional<bool> BoundaryPreference(uint64_t key, FieldMode mode,
                                         int64_t now) const;

  // Remove the word and every learned pair containing it.
  void Forget(std::string_view word);
  void ClearHistory();

  // A failed load preserves the current history. For persistence, the caller
  // should atomically replace its profile file after a successful save, and
  // persist removals before any reload. These streams contain personal data.
  bool LoadHistory(std::istream& input, int64_t now);
  bool SaveHistory(std::ostream& output, int64_t now) const;
  // Copies the small persisted state so callers can serialize and write it
  // outside their prediction lock.
  HistorySnapshot SnapshotHistory() const;
  static bool SaveHistorySnapshot(const HistorySnapshot& snapshot,
                                  std::ostream& output, int64_t now);

 private:
  struct Impl;
  static std::unique_ptr<Predictor> Create(std::unique_ptr<Impl> impl,
                                           std::string_view bytes);
  explicit Predictor(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace mozc::ko_predict

#endif  // MOZC_KO_PREDICT_PREDICTOR_H_
