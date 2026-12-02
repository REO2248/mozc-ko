// SPDX-License-Identifier: BSD-3-Clause
#include "ko_rewriter/date_time.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <string>
#include <string_view>
#include <vector>

#include "ko_rewriter/decimal.h"
#include "ko_rewriter/number.h"

namespace mozc::ko_rewriter {
namespace {

std::chrono::year_month_day CalendarDate(Date date) {
  if (date.year < 1 || date.year > 9999 || date.month < 1 || date.month > 12 ||
      date.day < 1 || date.day > 31) {
    return {};
  }
  return std::chrono::year(date.year) /
         std::chrono::month(static_cast<unsigned>(date.month)) /
         std::chrono::day(static_cast<unsigned>(date.day));
}

std::string Pad(int value, size_t width) {
  const std::string digits = std::to_string(value);
  return std::string(width - digits.size(), '0') + digits;
}

// Returns -1 for a non-digit. All fields have a known length of 2 or 4.
int ParseField(std::string_view text) {
  if (!std::ranges::all_of(text, internal::IsDigit)) {
    return -1;
  }
  int value = 0;
  for (const char digit : text) {
    value = value * 10 + digit - '0';
  }
  return value;
}

}  // namespace

std::vector<std::string> DateCandidates(Date date) {
  const auto calendar = CalendarDate(date);
  if (!calendar.ok()) {
    return {};
  }
  constexpr std::array<std::string_view, 7> kWeekdays = {"일", "월", "화", "수",
                                                         "목", "금", "토"};
  const std::chrono::weekday weekday{std::chrono::sys_days(calendar)};
  const std::string year = std::to_string(date.year);
  const std::string month = std::to_string(date.month);
  const std::string day = std::to_string(date.day);
  const std::string month_day = month + "월 " + day + "일";
  return {
      year + "년 " + month_day, year + ". " + month + ". " + day + ".",
      Pad(date.year, 4) + "-" + Pad(date.month, 2) + "-" + Pad(date.day, 2),
      month_day + " (" + std::string(kWeekdays[weekday.c_encoding()]) + ")"};
}

std::vector<std::string> TimeCandidates(Time time) {
  if (time.hour < 0 || time.hour > 23 || time.minute < 0 || time.minute > 59) {
    return {};
  }
  const std::string meridiem = time.hour < 12 ? "오전 " : "오후 ";
  const int clock_hour = time.hour % 12 == 0 ? 12 : time.hour % 12;
  const std::string hour = std::to_string(clock_hour);
  const std::string minute = std::to_string(time.minute);
  const std::string minute_padded = Pad(time.minute, 2);
  return {
      meridiem + hour + ":" + minute_padded,
      Pad(time.hour, 2) + ":" + minute_padded,
      meridiem + hour + "시 " + minute + "분",
      meridiem + *ReadCounter(hour, Counter::kClockHour) + " " +
          *ReadCounter(minute, Counter::kMinute),
  };
}

std::vector<std::string> DateTimeCandidates(std::string_view input) {
  if (input.size() == 10 && input[4] == '-' && input[7] == '-') {
    return DateCandidates({ParseField(input.substr(0, 4)),
                           ParseField(input.substr(5, 2)),
                           ParseField(input.substr(8, 2))});
  }
  if (input.size() == 5 && input[2] == ':') {
    return TimeCandidates(
        {ParseField(input.substr(0, 2)), ParseField(input.substr(3, 2))});
  }
  return {};
}

std::vector<std::string> RelativeDateTimeCandidates(std::string_view keyword,
                                                    Date today, Time now) {
  if (keyword == "지금") {
    return TimeCandidates(now);
  }
  const auto calendar = CalendarDate(today);
  if (!calendar.ok()) {
    return {};
  }
  int delta = 0;
  if (keyword == "어제") {
    delta = -1;
  } else if (keyword == "내일") {
    delta = 1;
  } else if (keyword != "오늘") {
    return {};
  }
  const std::chrono::year_month_day date{std::chrono::sys_days(calendar) +
                                         std::chrono::days(delta)};
  return DateCandidates({int(date.year()), int(unsigned(date.month())),
                         int(unsigned(date.day()))});
}

}  // namespace mozc::ko_rewriter
