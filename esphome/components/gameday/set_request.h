// The settings page's POST /gameday/set: which keys it takes, what each value
// means and where it is clamped or refused. Each display adds its own keys
// (App::set_keys).
// Pure, no ESPHome includes, so the host tests cover it and check the same
// table as tests/web/mock_device.py (tests/fixtures/set_cases.json).
#pragma once

#include <climits>
#include <cstdint>
#include <cstdlib>
#include <string>

#include "../panel_layout/layouts.h"
#include "idle.h"
#include "timezones.h"

namespace espn {

// In the order the firmware applies them, whatever order the request uses.
constexpr const char *kSetKeys[] = {"tz",        "tzauto",   "panels", "wiring",  "bootaddr", "autoupd",
                                    "beta",      "clocksize", "textsize", "idle",  "idledim",  "night",
                                    "nightstart", "nightend", "nightbri"};

// Clock size and Text size: 0 Normal, 1 Large.
constexpr int kSizeCount = 2;

// Dim level (0 dark) and night brightness, out of 255.
constexpr int kIdleDimMin = 0;
constexpr int kIdleDimMax = 255;
constexpr int kNightBriMin = 1;
constexpr int kNightBriMax = 255;

inline int clamp_idle_dim(int level) { return level < kIdleDimMin ? kIdleDimMin : level > kIdleDimMax ? kIdleDimMax : level; }

inline int clamp_night_bri(int level) {
  return level < kNightBriMin ? kNightBriMin : level > kNightBriMax ? kNightBriMax : level;
}

// A number read the way atoi reads one ("12abc" is 12, "abc" and "" are 0),
// except that a value past int's range stops at its end. atoi leaves that
// undefined: the panel's 32-bit library stops at the end, a 64-bit host wraps
// "4294967296" to 0, so the host tests would check another panel than ours.
inline int read_int(const std::string &v) {
  long n = strtol(v.c_str(), nullptr, 10);
  return n > INT_MAX ? INT_MAX : n < INT_MIN ? INT_MIN : (int) n;
}

enum class SetKind : uint8_t {
  TZ,
  TZ_AUTO,
  PANELS,
  WIRING,
  BOOTADDR,
  AUTOUPD,
  BETA,
  CLOCK_SIZE,
  TEXT_SIZE,
  IDLE,
  IDLE_DIM,
  NIGHT,
  NIGHT_START,
  NIGHT_END,
  NIGHT_BRI,
};

struct SetOp {
  SetKind kind{SetKind::TZ};
  bool on{false};
  int value{0};
  int rows{1};  // PANELS
};

// False for a key it doesn't know or a value it refuses.
inline bool parse_set(const std::string &k, const std::string &v, SetOp &op) {
  op = SetOp{};
  auto on = [&](SetKind kind) {
    op.kind = kind;
    op.on = v == "1";
    return true;
  };
  if (k == "tz") {
    op.kind = SetKind::TZ;
    op.value = timezone_index(v.c_str());
    return op.value >= 0;
  }
  if (k == "tzauto")
    return on(SetKind::TZ_AUTO);
  if (k == "panels") {
    // Check before the byte cast: 257 would wrap to 1.
    op.kind = SetKind::PANELS;
    op.value = read_int(v);
    const size_t x = v.find('x');
    op.rows = x == std::string::npos ? 1 : read_int(v.substr(x + 1));
    return op.value >= 1 && op.value <= UINT8_MAX && op.rows >= 1 && op.rows <= UINT8_MAX;
  }
  if (k == "wiring") {
    op.kind = SetKind::WIRING;
    op.value = read_int(v);
    return op.value >= 0 && op.value < panel_layouts::kWiringCount;
  }
  if (k == "bootaddr")
    return on(SetKind::BOOTADDR);
  if (k == "autoupd")
    return on(SetKind::AUTOUPD);
  if (k == "beta")
    return on(SetKind::BETA);
  if (k == "clocksize" || k == "textsize") {
    op.kind = k == "clocksize" ? SetKind::CLOCK_SIZE : SetKind::TEXT_SIZE;
    op.value = v.size() == 1 && v[0] >= '0' && v[0] < '0' + kSizeCount ? v[0] - '0' : -1;
    return op.value >= 0;
  }
  if (k == "idle") {
    op.kind = SetKind::IDLE;
    op.value = read_int(v);
    return op.value >= 0 && op.value < kIdleCount;
  }
  if (k == "idledim") {
    op.kind = SetKind::IDLE_DIM;
    op.value = clamp_idle_dim(read_int(v));
    return true;
  }
  if (k == "night")
    return on(SetKind::NIGHT);
  if (k == "nightstart" || k == "nightend") {
    // "22:00", 24-hour; anything else is refused.
    op.kind = k == "nightstart" ? SetKind::NIGHT_START : SetKind::NIGHT_END;
    op.value = parse_hhmm(v);
    return op.value >= 0;
  }
  if (k == "nightbri") {
    op.kind = SetKind::NIGHT_BRI;
    op.value = clamp_night_bri(read_int(v));
    return true;
  }
  return false;
}

}  // namespace espn
