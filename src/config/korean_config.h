// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_CONFIG_KOREAN_CONFIG_H_
#define MOZC_CONFIG_KOREAN_CONFIG_H_

#include <cstdint>
#include <optional>

#include "absl/functional/function_ref.h"
#include "protocol/config.pb.h"

namespace mozc::config {

using KoreanRegistryReader =
    absl::FunctionRef<std::optional<uint32_t>(const wchar_t*)>;

KoreanConfig WithKoreanRegistryDefaults(const KoreanConfig& config,
                                        KoreanRegistryReader read);
Config::HistoryLearningLevel KoreanHanjaHistoryLevel(const Config& config);
// Save only edited controls. The initial values include legacy defaults;
// settings is the latest stored config and can still omit those fields.
void ApplyKoreanSettingsEdits(const KoreanConfig& initial,
                              const KoreanConfig& edited,
                              KoreanConfig* settings);

#ifdef _WIN32
std::optional<uint32_t> ReadKoreanRegistryDword(const wchar_t* name);
KoreanConfig::Layout ReadKoreanLayout(const KoreanConfig& config);
KoreanConfig ReadKoreanConfig(const Config& config);
#endif

}  // namespace mozc::config

#endif  // MOZC_CONFIG_KOREAN_CONFIG_H_
