// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/fcitx5/settings.h"

#include "fcitx-config/rawconfig.h"
#include "hangul/layout.pb.h"
#include "protocol/config.pb.h"
#include "testing/gunit.h"

namespace mozc::fcitx5ko {
namespace {

TEST(FcitxSettingsTest, ImportsAndSerializesAllLayouts) {
  struct Case {
    config::KoreanConfig::Layout proto;
    const char* ini_name;
  };
  constexpr Case kCases[] = {
      {config::KoreanConfig::DUBEOLSIK, "두벌식"},
      {config::KoreanConfig::SEBEOLSIK_390, "세벌식 390"},
      {config::KoreanConfig::SEBEOLSIK_FINAL, "세벌식 최종"},
      {config::KoreanConfig::DUBEOLSIK_OLD, "두벌식 옛한글"},
      {config::KoreanConfig::SEBEOLSIK_OLD, "세벌식 최종 옛한글"},
      {config::KoreanConfig::SHIN_SEBEOLSIK_P2, "신세벌식 P2"},
      {config::KoreanConfig::SHIN_SEBEOLSIK_2012, "신세벌식 2012"},
      {config::KoreanConfig::SEBEOLSIK_2014, "갈마들이 공세벌식 3-2014"},
      {config::KoreanConfig::DUBEOLSIK_KUKGYU, "국규건반"},
  };
  for (const auto& entry : kCases) {
    config::KoreanConfig korean;
    korean.set_layout(entry.proto);
    Settings settings;
    settings.Import(korean);

    fcitx::RawConfig raw;
    settings.save(raw);
    const auto saved = raw.get("Layout");
    ASSERT_NE(saved, nullptr);
    EXPECT_EQ(saved->value(), entry.ini_name);
    EXPECT_EQ(settings.ToProto().korean_config().layout(), entry.proto);
  }
}

TEST(FcitxSettingsTest, OutOfRangeLegacyLayoutFallsBackToDubeolsik) {
  for (const int raw_layout :
       {-1, static_cast<int>(Layout::Count), 99}) {
    config::KoreanConfig korean;
    korean.set_layout(static_cast<config::KoreanConfig::Layout>(raw_layout));
    Settings settings;
    settings.Import(korean);

    fcitx::RawConfig raw;
    settings.save(raw);
    const auto saved = raw.get("Layout");
    ASSERT_NE(saved, nullptr);
    EXPECT_EQ(saved->value(), "두벌식");
    EXPECT_EQ(settings.ToProto().korean_config().layout(),
              config::KoreanConfig::DUBEOLSIK);
  }
}

TEST(FcitxSettingsTest, ToggleKeyDefaultsAndRoundTrip) {
  {
    Settings settings;
    const auto korean = settings.ToProto().korean_config();
    EXPECT_TRUE(korean.hangul_key_toggles());
    EXPECT_TRUE(korean.right_alt_toggles());
    EXPECT_FALSE(korean.shift_space_toggles());
    EXPECT_FALSE(korean.right_ctrl_toggles());
    EXPECT_TRUE(korean.right_ctrl_converts());
  }
  config::KoreanConfig input;
  input.set_hangul_key_toggles(false);
  input.set_right_alt_toggles(false);
  input.set_shift_space_toggles(true);
  input.set_right_ctrl_toggles(true);
  input.set_right_ctrl_converts(false);
  Settings settings;
  settings.Import(input);
  const auto output = settings.ToProto().korean_config();
  EXPECT_FALSE(output.hangul_key_toggles());
  EXPECT_FALSE(output.right_alt_toggles());
  EXPECT_TRUE(output.shift_space_toggles());
  EXPECT_TRUE(output.right_ctrl_toggles());
  EXPECT_FALSE(output.right_ctrl_converts());
}

TEST(FcitxSettingsTest, NoSpaceModeDefaultsOffAndRoundTrips) {
  {
    Settings settings;
    EXPECT_FALSE(settings.ToProto().korean_config().no_space_mode());
  }
  config::KoreanConfig input;
  input.set_no_space_mode(true);
  Settings settings;
  settings.Import(input);
  EXPECT_TRUE(settings.ToProto().korean_config().no_space_mode());
}

TEST(FcitxSettingsTest, ImportsAndExportsFillOrder) {
  config::KoreanConfig korean;
  korean.set_layout(config::KoreanConfig::SEBEOLSIK_2014);
  korean.mutable_engine_options()->set_order(hangul::Options::FILL);
  Settings settings;
  settings.Import(korean);

  fcitx::RawConfig raw;
  settings.save(raw);
  const auto order = raw.get("Order");
  ASSERT_NE(order, nullptr);
  EXPECT_EQ(order->value(), "Fill empty positions (모아치기)");
  EXPECT_EQ(settings.ToProto().korean_config().engine_options().order(),
            hangul::Options::FILL);
}

}  // namespace
}  // namespace mozc::fcitx5ko
