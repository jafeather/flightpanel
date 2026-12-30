// The nearest airport's weather, for when no planes are near; pure.
#pragma once

#include <cstdint>
#include <string>

#include "flights.h"

namespace flights {

static const uint32_t kWxGapMs = 15 * 60 * 1000;
// A report older than this isn't today's weather.
static const int64_t kWxOldS = 2 * 3600;
// Half the search box's height, degrees; wider after a read that found none.
static const uint8_t kWxReachMax = 4;

enum class FlightCat : uint8_t { NONE = 0, VFR, MVFR, IFR, LIFR };

struct AirportWx {
  char id[5]{};      // "KATL"
  char town[26]{};   // "Atlanta, GA"
  char sky[15]{};    // "Partly cloudy"
  int64_t obs_s{0};  // when it was measured, 0 none
  float temp_c{NAN};
  float vis_mi{-1};  // -1 unknown
  int32_t ceiling_ft{-1};  // -1 none
  int16_t wind_deg{-1};  // -1 variable or unknown
  int16_t wind_kt{-1};   // -1 unknown
  int16_t gust_kt{0};
  bool vis_over{false};  // "10+"
  bool sky_known{false};
  FlightCat cat{FlightCat::NONE};
  bool ok(int64_t now) const { return this->obs_s != 0 && now - this->obs_s <= kWxOldS; }
};

// Aviation Weather Center reports in a box around home, rounded to 0.1 degree.
std::string wx_url(const Home &h, uint8_t reach);
void fill_wx_filter(JsonDocument &f);
// The nearest recent report with a temperature; out untouched when none.
bool wx_from_doc(JsonArrayConst arr, const Home &h, int64_t now, AirportWx &out, bool &found);

// False: not a list of reports. found: one near enough and new enough.
template<typename S> bool parse_wx_from(S &in, const Home &h, int64_t now, AirportWx &out, bool &found) {
  JsonDocument filter(json_allocator());
  fill_wx_filter(filter);
  JsonDocument doc(json_allocator());
  if (in.json(doc, filter, 6))
    return false;
  return wx_from_doc(doc.as<JsonArrayConst>(), h, now, out, found);
}
inline bool parse_wx(const std::string &json, const Home &h, int64_t now, AirportWx &out, bool &found) {
  detail::StrReader r(json);
  detail::Source<detail::StrReader> in(r);
  return parse_wx_from(in, h, now, out, found);
}

// "Light rain", else the clouds: "Mostly cloudy". 14 characters at most.
std::string wx_words(const char *codes, const char *cover);
// 128x64. alone: no planes near.
Frame wx_frame(const AirportWx &w, const Units &u, bool alone);

}
