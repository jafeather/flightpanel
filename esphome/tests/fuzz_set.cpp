// Fuzz target: the device page's POST /gameday/set (set_request.h). The
// input is a request body as the web server hands it over, already decoded:
// key=value pairs split on '&'. Checks what apply_set_() relies on: a value
// it indexes a table with is in range whenever parse_set accepts it.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "app_flights.h"
#include "landmarks.h"
#include "panel_text.h"
#include "set_request.h"

using namespace espn;

namespace {

void require(bool ok, const char *what, const std::string &k, const std::string &v) {
  if (ok)
    return;
  fprintf(stderr, "parse_set accepted %s=%s but %s\n", k.c_str(), v.c_str(), what);
  abort();
}

}  // namespace

// POST /gameday/landmarks: checked, then painted at each size.
void fuzz_landmarks(const uint8_t *data, size_t size) {
  std::vector<uint8_t> body(data, data + size);
  LandSet set;
  if (land_check(body.data(), body.size(), set) != LandError::OK)
    return;
  static uint16_t px[128 * 120];
  static const int kSizes[3][2] = {{64, 56}, {128, 56}, {128, 120}};
  for (const int *sz : kSizes) {
    AppMap m;
    m.w = (int16_t) sz[0];
    m.h = (int16_t) sz[1];
    m.lat_e4 = set.lat_e2 * 100;
    m.lon_e4 = set.lon_e2 * 100;
    m.scale_q16 = (int32_t) (map_scale_weather(m.w, m.h) * 65536.0f);
    m.roads = 1;
    m.ring = 20;
    m.keep[0] = AppMapKeep{1, 0, 30, 8};
    Px565 p;
    p.px = px;
    p.w = p.stride = m.w;
    p.h = m.h;
    p.clip = PxBox{0, 0, m.w, m.h};
    map_paint(p, m, &set);
  }
  // The plane radar, its blips from the body's bytes
  AppMap r;
  r.w = 128;
  r.h = 56;
  r.lat_e4 = set.lat_e2 * 100;
  r.lon_e4 = set.lon_e2 * 100;
  r.scale_q16 = 65536;
  r.roads = r.radar = 1;
  r.ring = 26;
  r.inner = 13;
  snprintf(r.ring_text, sizeof r.ring_text, "250MI");
  snprintf(r.tag, sizeof r.tag, "WWWWWWWW");
  r.n_blips = (uint8_t) (size % (kAppBlips + 1));
  r.tag_of = (int8_t) (size % kAppBlips) - 1;
  for (int i = 0; i < r.n_blips; i++) {
    const uint8_t bx = data[(i * 5) % size], by = data[(i * 5 + 1) % size];
    AppBlip &o = r.blips[i];
    o.x = (int16_t) (bx % 140 - 6);
    o.y = (int16_t) (by % 70 - 7);
    o.track = (int16_t) (bx * 3 - by);
    o.ink = (uint8_t) (i % 4);
    o.flags = (uint8_t) (i % 8);
    o.number = (uint8_t) (i % 7);
  }
  Px565 p;
  p.px = px;
  p.w = p.stride = r.w;
  p.h = r.h;
  p.clip = PxBox{0, 0, r.w, r.h};
  map_paint(p, r, &set);
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (size >= 2 && data[0] == 'G' && data[1] == 'L') {
    fuzz_landmarks(data, size);
    return 0;
  }
  std::string body((const char *) data, size);
  size_t start = 0;
  while (start <= body.size()) {
    size_t amp = body.find('&', start);
    std::string pair = body.substr(start, amp == std::string::npos ? std::string::npos : amp - start);
    start = amp == std::string::npos ? body.size() + 1 : amp + 1;
    size_t eq = pair.find('=');
    std::string k = pair.substr(0, eq);
    std::string v = eq == std::string::npos ? std::string() : pair.substr(eq + 1);
    // The log line a refused value gets.
    esphome::gameday::panel_text(k + "=" + v);
    // The Flight Tracker's keys, which apply_set_ hands to its display.
    flights::Prefs fp;
    if (flights::prefs_set(fp, k, v) != AppSet::REFUSED) {
      const flights::Home h = flights::prefs_home(fp);
      require(fp.lat_e4 == flights::kNoCoord || h.valid(), "the home is out of range", k, v);
      require(h.radius_nm > 0 && h.radius_nm <= flights::kMaxRadiusNm, "the radius is past the query's", k, v);
      require(strlen(fp.place) <= flights::kPlaceMax && strlen(fp.receiver) <= flights::kReceiverMax,
              "a name runs past its field", k, v);
    }
    SetOp op;
    if (!parse_set(k, v, op))
      continue;
    switch (op.kind) {
      case SetKind::TZ:
        require(op.value >= 0 && (size_t) op.value < kTimezoneCount, "the zone is past kTimezones", k, v);
        break;
      case SetKind::PANELS:
        require(op.value >= 1 && op.value <= UINT8_MAX, "the count wraps in the byte PanelLayout takes", k, v);
        require(op.rows >= 1 && op.rows <= UINT8_MAX, "the rows wrap in the byte PanelLayout takes", k, v);
        break;
      case SetKind::WIRING:
        require(op.value >= 0 && op.value < panel_layouts::kWiringCount, "the wiring is past panel_layouts::Wiring",
                k, v);
        break;
      case SetKind::IDLE:
        require(op.value >= 0 && op.value < kIdleCount, "the saved choice is past its count", k, v);
        break;
      case SetKind::IDLE_DIM:
        require(op.value >= kIdleDimMin && op.value <= kIdleDimMax, "the dim level is out of range", k, v);
        break;
      case SetKind::NIGHT_BRI:
        require(op.value >= kNightBriMin && op.value <= kNightBriMax, "the night brightness is out of range", k, v);
        break;
      case SetKind::NIGHT_START:
      case SetKind::NIGHT_END:
        require(op.value >= 0 && op.value < kDayMinutes, "the night time is past the day", k, v);
        break;
      case SetKind::CLOCK_SIZE:
      case SetKind::TEXT_SIZE:
        require(op.value >= 0 && op.value < kSizeCount, "the size is past the choices", k, v);
        break;
      default:
        break;
    }
  }
  return 0;
}
