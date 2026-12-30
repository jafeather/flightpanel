// Night hours and Off or dim; pure, so host tests compile it.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace espn {

// Saved as a byte. Off or dim goes dark while no planes are near; the other
// values are from the scoreboard this firmware grew from and all mean "stay lit".
enum class IdleShow : uint8_t { LIT = 0, OFF = 4 };
constexpr int kIdleCount = 6;

constexpr int kDayMinutes = 24 * 60;
// Defaults; night hours stay off until the owner enables.
constexpr int kNightStartDefault = 22 * 60;
constexpr int kNightEndDefault = 7 * 60;
// The WizMote's NIGHT level (pages/wizmote.yaml), out of 255
constexpr int kNightBrightnessDefault = 20;

struct IdleState {
  bool dim{false};    // Off or dim: dim level caps brightness
  bool night{false};  // inside the night hours
  bool operator==(const IdleState &o) const { return dim == o.dim && night == o.night; }
  bool operator!=(const IdleState &o) const { return !(*this == o); }
};

struct IdleInputs {
  uint8_t show{0};          // the saved IdleShow
  bool clock_valid{false};  // nothing can be decided before the clock is set
  int minute{0};            // local minute of the day
  bool night_on{false};
  int night_start{kNightStartDefault};
  int night_end{kNightEndDefault};
  // Planes to show, so Off or dim lets the panel light.
  bool lit{false};
  // Setup screens (hotspot QR) are never dimmed offline.
  bool connected{false};
};

inline bool in_night(int minute, int start, int end) {
  if (start == end)
    return false;
  if (start < end)
    return minute >= start && minute < end;
  return minute >= start || minute < end;
}

// Night needs only the time, so it survives restarts.
inline IdleState idle_state(const IdleInputs &in) {
  IdleState s;
  if (!in.clock_valid)
    return s;
  s.night = in.night_on && in_night(in.minute, in.night_start, in.night_end);
  s.dim = in.show == (uint8_t) IdleShow::OFF && in.connected && !in.lit;
  return s;
}

// Before the heat and power guard; 0 is dark.
inline uint8_t idle_brightness(uint8_t want, const IdleState &s, uint8_t night_bri, uint8_t dim, bool override) {
  uint8_t b = s.night && !override && night_bri > 0 ? night_bri : want;
  if (s.dim && dim < b)
    b = dim;
  return b;
}

// Only a known time can end a night override.
struct NightOverride {
  bool on{false};
  bool was_night{false};  // in the night hours, when the time was last known
  void brightness_changed(bool night) {
    if (night)
      this->on = true;
  }
  void update(bool clock_valid, bool night) {
    if (!clock_valid)
      return;
    if (this->was_night && !night)
      this->on = false;
    this->was_night = night;
  }
};

// The format the page's time fields use.
inline std::string clock_hhmm(int minute) {
  if (minute < 0 || minute >= kDayMinutes)
    minute = 0;
  char buf[8];
  snprintf(buf, sizeof(buf), "%02d:%02d", minute / 60, minute % 60);
  return buf;
}

// "22:00" or "7:05" to minutes; -1 if invalid.
inline int parse_hhmm(const std::string &v) {
  size_t colon = v.find(':');
  if (colon == std::string::npos || colon < 1 || colon > 2 || v.size() != colon + 3)
    return -1;
  int h = 0, m = 0;
  for (size_t i = 0; i < v.size(); i++) {
    if (i == colon)
      continue;
    if (v[i] < '0' || v[i] > '9')
      return -1;
    if (i < colon)
      h = h * 10 + (v[i] - '0');
    else
      m = m * 10 + (v[i] - '0');
  }
  if (h > 23 || m > 59)
    return -1;
  return h * 60 + m;
}

}  // namespace espn
