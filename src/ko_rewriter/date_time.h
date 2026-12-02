// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_KO_REWRITER_DATE_TIME_H_
#define MOZC_KO_REWRITER_DATE_TIME_H_

#include <string>
#include <string_view>
#include <vector>

namespace mozc::ko_rewriter {

struct Date {
  int year;
  int month;
  int day;
};

struct Time {
  int hour;
  int minute;
};

// Gregorian date (year 1–9999) or 24-hour local clock time.
// Invalid input yields no candidates.
std::vector<std::string> DateCandidates(Date date);
std::vector<std::string> TimeCandidates(Time time);

// Recognizes explicit YYYY-MM-DD and HH:MM (ASCII, zero padded).
std::vector<std::string> DateTimeCandidates(std::string_view input);

// Resolves 어제, 오늘, 내일, or 지금 against caller-supplied local time.
std::vector<std::string> RelativeDateTimeCandidates(std::string_view keyword,
                                                    Date today, Time now);

}  // namespace mozc::ko_rewriter

#endif  // MOZC_KO_REWRITER_DATE_TIME_H_
