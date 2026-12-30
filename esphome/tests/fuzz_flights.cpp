// Fuzz target: the flight data answers. Any bytes a server or a receiver
// sends must parse or be refused, and what parses must fit the panel.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "captive.h"
#include "flights.h"
#include "http_date.h"
#include "panel_text.h"
#include "weather.h"

namespace {

void require(bool ok, const char *what) {
  if (ok)
    return;
  fprintf(stderr, "%s\n", what);
  abort();
}

flights::Home home_at(float lat, float lon) {
  flights::Home h;
  h.lat = lat;
  h.lon = lon;
  h.radius_nm = 25;
  return h;
}

void check_frame(const flights::Frame &f, int w) {
  for (const flights::Text &t : f.items)
    require(flights::text_px(t) <= t.w && t.x >= 0 && t.x + t.w <= w, "a text runs off the panel");
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  const std::string body((const char *) data, size);
  flights::Nearby near;
  flights::RouteCache cache;
  const flights::Home home = home_at(40.64f, -73.78f);
  for (int pass = 0; pass < 2; pass++) {
    const bool ok = pass == 0 ? flights::parse_aircraft(body, home, near) : flights::parse_fr24(body, home, 1794457500, near);
    require(near.n <= flights::kNear, "more planes than fit");
    if (!ok)
      continue;
    flights::parse_routeset(body, flights::route_asks(near, cache, 100), cache, 200);
    for (int w : {64, 128, 192, 256}) {
      flights::FrameOpts o;
      o.w = w;
      if (near.n > 0)
        o.card = flights::pick_card(near, near.planes[near.n > 1 ? 1 : 0].hex);
      check_frame(flights::flight_frame(near, &cache, o, 100), w);
    }
  }
  flights::RouteAsk ask;
  flights::parse_routeset(body, ask, cache, 200);
  flights::parse_adsbdb(body, "AAL1070", cache, 200);
  for (const flights::Route &r : cache.slots)
    require(r.n <= flights::kStops, "more stops than fit");
  flights::AirportWx wx;
  bool wx_found = false;
  if (flights::parse_wx(body, home, 1700000000, wx, wx_found) && wx_found)
    check_frame(flights::wx_frame(wx, flights::Units{}, true), 128);
  const char tails[flights::kTails][flights::kTailMax + 1] = {"N924DZ", "N17104"};
  flights::Tracked tracked;
  {
    flights::detail::StrReader r(body);
    flights::detail::Source<flights::detail::StrReader> in(r);
    flights::parse_tracked_from(in, home, tails, tracked);
  }
  espn::parse_http_date(body);
  esphome::gameday::panel_text(body);
  return 0;
}
