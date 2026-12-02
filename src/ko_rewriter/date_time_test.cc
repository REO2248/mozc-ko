// SPDX-License-Identifier: BSD-3-Clause
#include "ko_rewriter/date_time.h"

#include <array>
#include <string>
#include <string_view>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace mozc::ko_rewriter {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

TEST(DateTimeTest, DateStyles) {
  EXPECT_THAT(DateCandidates({2026, 12, 2}),
              ElementsAre("2026년 12월 2일", "2026. 12. 2.", "2026-12-02",
                          "12월 2일 (수)"));
  EXPECT_THAT(
      DateCandidates({1, 1, 1}),
      ElementsAre("1년 1월 1일", "1. 1. 1.", "0001-01-01", "1월 1일 (월)"));
  EXPECT_THAT(DateCandidates({9999, 12, 31}),
              ElementsAre("9999년 12월 31일", "9999. 12. 31.", "9999-12-31",
                          "12월 31일 (금)"));
}

TEST(DateTimeTest, AllDatesInOneGregorianCycle) {
  constexpr std::array<int, 12> kMonthLengths = {31, 28, 31, 30, 31, 30,
                                                 31, 31, 30, 31, 30, 31};
  constexpr std::array<std::string_view, 7> kDays = {"일", "월", "화", "수",
                                                     "목", "금", "토"};
  int weekday = 6;  // 2000-01-01 was Saturday.
  int valid_dates = 0;
  for (int year = 2000; year < 2400; ++year) {
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    for (int month = 1; month <= 12; ++month) {
      const int last_day = kMonthLengths[month - 1] + (month == 2 && leap);
      for (int day = 1; day <= 31; ++day) {
        const auto candidates = DateCandidates({year, month, day});
        if (day > last_day) {
          EXPECT_THAT(candidates, IsEmpty())
              << year << '/' << month << '/' << day;
          continue;
        }
        ASSERT_EQ(candidates.size(), 4) << year << '/' << month << '/' << day;
        EXPECT_TRUE(
            candidates[3].ends_with("(" + std::string(kDays[weekday]) + ")"))
            << candidates[3];
        weekday = (weekday + 1) % 7;
        ++valid_dates;
      }
    }
  }
  EXPECT_EQ(valid_dates, 146097);
  EXPECT_EQ(weekday, 6);
}

TEST(DateTimeTest, InvalidDateFields) {
  for (const Date date :
       {Date{-1, 1, 1}, Date{0, 1, 1}, Date{10000, 1, 1}, Date{2026, -1, 1},
        Date{2026, 0, 1}, Date{2026, 13, 1}, Date{2026, 1, 0},
        Date{2026, 1, -1}, Date{2026, 1, 32}, Date{65537, 1, 1},
        Date{2026, 257, 1}}) {
    EXPECT_THAT(DateCandidates(date), IsEmpty());
  }
}

TEST(DateTimeTest, TimeStylesAndMeridiem) {
  EXPECT_THAT(
      TimeCandidates({15, 5}),
      ElementsAre("오후 3:05", "15:05", "오후 3시 5분", "오후 세 시 오 분"));
  EXPECT_THAT(TimeCandidates({0, 0}),
              ElementsAre("오전 12:00", "00:00", "오전 12시 0분",
                          "오전 열두 시 영 분"));
  EXPECT_THAT(TimeCandidates({12, 0}),
              ElementsAre("오후 12:00", "12:00", "오후 12시 0분",
                          "오후 열두 시 영 분"));
  EXPECT_THAT(TimeCandidates({23, 59}),
              ElementsAre("오후 11:59", "23:59", "오후 11시 59분",
                          "오후 열한 시 오십구 분"));
}

TEST(DateTimeTest, AllClockMinutesRoundTrip) {
  for (int hour = 0; hour < 24; ++hour) {
    for (int minute = 0; minute < 60; ++minute) {
      const auto candidates = TimeCandidates({hour, minute});
      ASSERT_EQ(candidates.size(), 4);
      EXPECT_EQ(candidates[1].size(), 5);
      EXPECT_EQ(DateTimeCandidates(candidates[1]), candidates);
      EXPECT_TRUE(candidates[0].starts_with(hour < 12 ? "오전 " : "오후 "));
    }
  }
  EXPECT_THAT(TimeCandidates({24, 0}), IsEmpty());
  EXPECT_THAT(TimeCandidates({-1, 0}), IsEmpty());
  EXPECT_THAT(TimeCandidates({0, 60}), IsEmpty());
  EXPECT_THAT(TimeCandidates({0, -1}), IsEmpty());
}

TEST(DateTimeTest, ExplicitInputIsUnambiguous) {
  EXPECT_EQ(DateTimeCandidates("2024-02-29"), DateCandidates({2024, 2, 29}));
  EXPECT_EQ(DateTimeCandidates("15:05"), TimeCandidates({15, 5}));
  for (const auto invalid :
       {"", "3/4", "2024-2-29", "2026-02-29", "24:01", "1:01", "15:5", "aa:bb",
        "202a-02-10", " 15:05", "15:05:00", "2026-12-02T15:05"}) {
    EXPECT_THAT(DateTimeCandidates(invalid), IsEmpty()) << invalid;
  }
}

TEST(DateTimeTest, RelativeDatesUseCalendarAndSuppliedTime) {
  const Time time{15, 5};
  EXPECT_EQ(RelativeDateTimeCandidates("오늘", {2026, 12, 31}, time),
            DateCandidates({2026, 12, 31}));
  EXPECT_EQ(RelativeDateTimeCandidates("내일", {2026, 12, 31}, time),
            DateCandidates({2027, 1, 1}));
  EXPECT_EQ(RelativeDateTimeCandidates("어제", {2024, 3, 1}, time),
            DateCandidates({2024, 2, 29}));
  EXPECT_EQ(RelativeDateTimeCandidates("내일", {2023, 2, 28}, time),
            DateCandidates({2023, 3, 1}));
  EXPECT_EQ(RelativeDateTimeCandidates("지금", {2026, 12, 31}, time),
            TimeCandidates(time));
  EXPECT_THAT(RelativeDateTimeCandidates("어제", {1, 1, 1}, time), IsEmpty());
  EXPECT_THAT(RelativeDateTimeCandidates("내일", {9999, 12, 31}, time),
              IsEmpty());
  EXPECT_THAT(RelativeDateTimeCandidates("오늘", {2026, 2, 29}, time),
              IsEmpty());
  EXPECT_THAT(RelativeDateTimeCandidates("지금", {2026, 12, 31}, {24, 0}),
              IsEmpty());
  EXPECT_THAT(RelativeDateTimeCandidates("모레", {2026, 12, 31}, time),
              IsEmpty());
}

}  // namespace
}  // namespace mozc::ko_rewriter
