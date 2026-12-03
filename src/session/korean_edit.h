// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_SESSION_KOREAN_EDIT_H_
#define MOZC_SESSION_KOREAN_EDIT_H_

#include <optional>
#include <utility>

#include "session/korean_session.h"

namespace mozc {

// Suppress a raw key while a refused or incomplete synchronous edit is
// queued. Only an edit that completed synchronously can pass the original
// event directly back to the host.
template <typename TrySync, typename Defer>
bool DeliverKoreanKey(TrySync try_sync, Defer defer) {
  if (const auto eaten = try_sync(); eaten.has_value()) {
    return *eaten;
  }
  return defer();
}

// A refused lock and a failed edit both spend an attempt. Once exhausted,
// the caller hands an untouched native key back and retires the edit.
class KoreanEditAttempts {
 public:
  bool Take() {
    if (!remaining_) {
      return false;
    }
    --remaining_;
    return true;
  }
  bool exhausted() const { return remaining_ == 0; }

 private:
  int remaining_ = 2;
};

// Keep the boundary pending after a rejected lock or failed EndComposition.
// Post at most one automatic retry per boundary. A later event can still
// issue a new request while the old composition remains live.
struct KoreanCloseRequest {
  bool pending = false;
  bool requested = false;
  bool retried = false;

  bool Retry() {
    requested = false;
    return !std::exchange(retried, true);
  }
};

// An edit can span multiple TSF locks. Keep the completed steps so retries
// never insert the same text or apply the same Backspace twice.
class KoreanEdit {
 public:
  enum class Step { kReplace, kCaret, kEnd, kBeginPreedit, kDone };
  enum class Result {
    kApplied,
    kRetry,
    kInvalidated,
    kCommittedPreedit,
    kDeferredPreedit,
  };

  KoreanEdit(KoreanSession next, KoreanSession::Output output,
             bool has_composition)
      : next(std::move(next)),
        output(std::move(output)),
        step_(has_composition || !this->output.commit.empty() ||
                      !this->output.preedit.empty()
                  ? Step::kReplace
                  : Step::kDone) {}

  template <typename ApplyStep>
  Result Run(ApplyStep apply) {
    return Run(apply, [] { return true; });
  }

  template <typename ApplyStep, typename MatchesTarget>
  Result Run(ApplyStep apply, MatchesTarget matches_target) {
    while (step_ != Step::kDone) {
      if ((output.hanja_commit || output.suggestion_original) &&
          (step_ == Step::kReplace || step_ == Step::kCaret) &&
          !matches_target()) {
        if (step_ == Step::kReplace) {
          return Result::kInvalidated;
        }
        // The text is already in the store. Finish the old composition
        // without moving the host's new caret.
        step_ = after_caret_;
        continue;
      }
      const Result result = apply(step_);
      if (result == Result::kRetry || result == Result::kInvalidated ||
          result == Result::kDeferredPreedit) {
        return result;
      }
      switch (step_) {
        case Step::kReplace:
          applied_text_ = true;
          after_caret_ = !output.commit.empty() || output.preedit.empty()
                             ? Step::kEnd
                             : Step::kDone;
          step_ = Step::kCaret;
          break;
        case Step::kCaret:
          step_ = after_caret_;
          break;
        case Step::kEnd:
          step_ = !output.commit.empty() && !output.preedit.empty()
                      ? Step::kBeginPreedit
                      : Step::kDone;
          break;
        case Step::kBeginPreedit:
          if (result == Result::kCommittedPreedit) {
            next.Reset();
          }
          after_caret_ = Step::kDone;
          step_ = Step::kCaret;
          break;
        case Step::kDone:
          break;
      }
    }
    return Result::kApplied;
  }

  bool applied_text() const { return applied_text_; }
  bool owns_key() const { return applied_text_ && output.consumed; }

  KoreanSession next;
  const KoreanSession::Output output;

 private:
  Step step_;
  Step after_caret_ = Step::kDone;
  bool applied_text_ = false;
};

}  // namespace mozc

#endif  // MOZC_SESSION_KOREAN_EDIT_H_
