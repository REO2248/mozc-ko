// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_SESSION_KOREAN_SESSION_H_
#define MOZC_SESSION_KOREAN_SESSION_H_

#include <cstdint>
#include <string>

#include "hangul/engine.h"

namespace mozc {

enum class KoreanLayout { kDubeolsik, kSebeolsik390, kSebeolsikFinal };

// Physical keys reach the layout only after the host classifies IME commands,
// shortcuts and navigation. The host owns the activated state.
class KoreanSession {
 public:
  struct Key {
    enum class Kind {
      kPhysical,
      kBackspace,
      kSpace,
      kEnter,
      kBoundary,
      kModifier,
      kKeyUp,
      kToggle,
      kHanja,
    };

    Kind kind;
    uint8_t scan_code = 0;
    bool extended = false;
    bool shift = false;
    bool repeat = false;
  };

  struct Output : hangul::Result {
    bool toggle = false;
  };

  explicit KoreanSession(KoreanLayout layout);

  // TSF's test-key callback can request a subsequent key callback for an
  // unused key when the IME must first commit an existing composition.
  bool NeedsKey(const Key& key, bool active) const;
  Output SendKey(const Key& key, bool active);
  std::string Preedit() const { return engine_.Preedit(); }
  bool IsComposing() const { return engine_.IsComposing(); }
  void Reset() { engine_.Reset(); }

 private:
  hangul::Engine engine_;
};

}  // namespace mozc

#endif  // MOZC_SESSION_KOREAN_SESSION_H_
