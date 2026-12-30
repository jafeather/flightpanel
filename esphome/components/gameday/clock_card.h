// The night clock's words and color. The page keeps the time itself, once a
// minute, with no fetch. Pure, with no ESPHome includes, so the host tests
// compile it directly.
#pragma once

#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>

namespace espn {

// "3:25 PM": 12-hour, no seconds.
inline std::string clock_time_text(const struct tm &t) {
  int h = t.tm_hour % 12;
  if (h == 0)
    h = 12;
  char buf[16];
  snprintf(buf, sizeof(buf), "%d:%02d %s", h, t.tm_min, t.tm_hour < 12 ? "AM" : "PM");
  return buf;
}

// "Wed, Oct 15": under the time.
inline std::string clock_date_text(const struct tm &t) {
  static const char *kDays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static const char *kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                  "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  char buf[24];
  snprintf(buf, sizeof(buf), "%s, %s %d", kDays[(t.tm_wday % 7 + 7) % 7], kMonths[(t.tm_mon % 12 + 12) % 12],
           t.tm_mday);
  return buf;
}

static const uint32_t kClockColor = 0xA0A0A0;

}  // namespace espn
