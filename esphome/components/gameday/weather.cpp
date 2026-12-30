// The nearest airport's weather (weather.h).
#include "weather.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("Os")
#endif

namespace flights {

using esphome::gameday::font_px;

namespace {

void copy_cut(char *dst, size_t cap, const std::string &src) {
  size_t n = std::min(src.size(), cap - 1);
  while (n > 0 && n < src.size() && ((unsigned char) src[n] & 0xC0) == 0x80)
    n--;
  memcpy(dst, src.data(), n);
  dst[n] = '\0';
}

const char *text_or(JsonVariantConst v, const char *none) { return v.is<const char *>() ? v.as<const char *>() : none; }

// "Atlanta/Hartsfield-Jackson Intl, GA, US" to "Atlanta, GA"
std::string town_of(const std::string &name) {
  const std::string city = name.substr(0, name.find_first_of("/,"));
  const size_t us = name.rfind(", US");
  if (us == std::string::npos || us + 4 != name.size() || us < 4 || name.compare(us - 4, 2, ", ") != 0)
    return city;
  return city + ", " + name.substr(us - 2, 2);
}

// Reports in the US give Fahrenheit on the panel.
bool in_us(const char *id) {
  return id[0] == 'K' || (id[0] == 'P' && strchr("AFGHKMOPW", id[1]) != nullptr && id[1] != '\0') ||
         (id[0] == 'T' && (id[1] == 'J' || id[1] == 'I'));
}

float cos_deg(double lat) { return std::max(0.1f, (float) std::cos(lat * 3.14159265358979 / 180)); }

void put(Frame &f, int x, int y, int w, uint32_t color, const std::string &text, Align a = Align::LEFT,
         BoardFont font = BoardFont::S8) {
  if (text.empty())
    return;
  Text t;
  t.x = (int16_t) x;
  t.y = (int16_t) y;
  t.w = (int16_t) w;
  t.font = font;
  t.align = a;
  t.color = color;
  t.text = text;
  f.items.push_back(std::move(t));
}

std::string wind_text(const AirportWx &w, SpeedUnit u) {
  if (w.wind_kt < 0)
    return "Unknown";
  if (w.wind_kt == 0)
    return "Calm";
  const float k = u == SpeedUnit::MPH ? 1.15078f : u == SpeedUnit::KMH ? 1.852f : 1.0f;
  const std::string unit = u == SpeedUnit::MPH ? "mph" : u == SpeedUnit::KMH ? "km/h" : "kt";
  const std::string at = std::to_string((int) std::lround(w.wind_kt * k));
  const std::string dir = w.wind_deg >= 0 ? std::string(compass8((float) w.wind_deg)) + " " : "";
  if (w.gust_kt > w.wind_kt)
    return dir + at + "-" + std::to_string((int) std::lround(w.gust_kt * k)) + " " + unit;
  return dir + at + " " + unit;
}

std::string vis_text(const AirportWx &w, DistUnit u) {
  if (w.vis_mi < 0)
    return "Unknown";
  const bool km = u == DistUnit::KM;
  const float v = km ? w.vis_mi * 1.609344f : w.vis_mi;
  char buf[16];
  // Under 3, the fraction matters
  if (v < 2.95f && std::fabs(v - std::round(v)) >= 0.05f)
    snprintf(buf, sizeof buf, "%.1f", v);
  else
    snprintf(buf, sizeof buf, "%d", (int) std::lround(v));
  return std::string(buf) + (w.vis_over ? "+" : "") + (km ? " km" : " mi");
}

std::string ceiling_text(const AirportWx &w, AltUnit u) {
  if (!w.sky_known)
    return "Unknown";
  if (w.ceiling_ft < 0)
    return "None";
  const long v = u == AltUnit::METERS ? std::lround(w.ceiling_ft * 0.3048 / 10) * 10 : w.ceiling_ft;
  char buf[48];
  if (v >= 1000)
    snprintf(buf, sizeof buf, "%ld,%03ld", v / 1000, v % 1000);
  else
    snprintf(buf, sizeof buf, "%ld", v);
  return std::string(buf) + (u == AltUnit::METERS ? " m" : " ft");
}

}

std::string wx_url(const Home &h, uint8_t reach) {
  if (!h.valid())
    return "";
  const double half = 0.6 * std::max<int>(1, std::min(reach, kWxReachMax));
  const double lat = std::round(h.lat * 10) / 10, lon = std::round(h.lon * 10) / 10;
  const double wide = half / cos_deg(lat);
  char buf[128];
  snprintf(buf, sizeof buf, "https://aviationweather.gov/api/data/metar?format=json&bbox=%.1f,%.1f,%.1f,%.1f",
           std::max(-90.0, lat - half), std::max(-180.0, lon - wide), std::min(90.0, lat + half),
           std::min(180.0, lon + wide));
  return buf;
}

void fill_wx_filter(JsonDocument &f) {
  JsonObject o = f[0].to<JsonObject>();
  for (const char *k : {"icaoId", "obsTime", "temp", "wdir", "wspd", "wgst", "visib", "wxString", "cover", "fltCat",
                        "lat", "lon", "name"})
    o[k] = true;
  o["clouds"][0]["cover"] = true;
  o["clouds"][0]["base"] = true;
}

std::string wx_words(const char *codes, const char *cover) {
  struct Word {
    const char *code, *text;
  };
  // The worst first: one line holds one of them
  static const Word kWords[] = {{"VCTS", "Storms nearby"}, {"TS", "Thunderstorm"}, {"FC", "Funnel cloud"},
                                {"FZRA", "Freezing rain"}, {"FZDZ", "Freezing mist"}, {"PL", "Sleet"},
                                {"GR", "Hail"}, {"GS", "Hail"}, {"SN", "Snow"}, {"SG", "Snow"}, {"VCSH", "Showers nearby"},
                                {"RA", "Rain"}, {"DZ", "Drizzle"}, {"UP", "Wet weather"}, {"FG", "Fog"},
                                {"FU", "Smoke"}, {"HZ", "Haze"}, {"DU", "Dust"}, {"SA", "Blowing sand"},
                                {"BR", "Mist"}, {"SQ", "Squalls"}};
  for (const Word &w : kWords) {
    for (const char *at = strstr(codes, w.code); at != nullptr; at = strstr(at + 1, w.code)) {
      // Its own group's sign: "-RA BR" is light rain
      const char *g = at;
      while (g > codes && g[-1] != ' ')
        g--;
      // Codes are letter pairs
      const char *body = *g == '-' || *g == '+' ? g + 1 : g;
      if ((at - body) % 2 != 0)
        continue;
      std::string text = w.text;
      const std::string kind = strcmp(w.text, "Rain") == 0 || strcmp(w.text, "Snow") == 0 ? text : "";
      if (!kind.empty() && *g != ' ' && body != g)
        text = std::string(*g == '-' ? "Light " : "Heavy ") + (kind == "Rain" ? "rain" : "snow");
      return text;
    }
  }
  for (const Word &w : {Word{"FEW", "Mostly clear"}, Word{"SCT", "Partly cloudy"}, Word{"BKN", "Mostly cloudy"},
                        Word{"OVC", "Overcast"}, Word{"OVX", "Sky hidden"}, Word{"VV", "Sky hidden"},
                        Word{"CLR", "Clear"}, Word{"SKC", "Clear"}, Word{"CAVOK", "Clear"}, Word{"NSC", "Clear"},
                        Word{"NCD", "Clear"}})
    if (strcmp(cover, w.code) == 0)
      return w.text;
  return "";
}

bool wx_from_doc(JsonArrayConst arr, const Home &h, int64_t now, AirportWx &out, bool &found) {
  found = false;
  if (arr.isNull())
    return false;
  JsonObjectConst best;
  float near = 0;
  const float shrink = cos_deg(h.lat);
  for (JsonObjectConst o : arr) {
    const char *id = text_or(o["icaoId"], "");
    const int64_t obs = o["obsTime"].is<int64_t>() ? o["obsTime"].as<int64_t>() : 0;
    if (strlen(id) != 4 || obs <= 0 || obs > now + 3600 || now - obs > kWxOldS || !o["temp"].is<float>() ||
        std::fabs(o["temp"].as<float>()) > 90 || !o["lat"].is<float>() || !o["lon"].is<float>())
      continue;
    const float dy = (float) (o["lat"].as<double>() - h.lat), dx = (float) (o["lon"].as<double>() - h.lon) * shrink;
    const float d = dx * dx + dy * dy;
    if (best.isNull() || d < near) {
      best = o;
      near = d;
    }
  }
  if (best.isNull())
    return true;
  AirportWx w;
  copy_cut(w.id, sizeof w.id, text_or(best["icaoId"], ""));
  copy_cut(w.town, sizeof w.town, town_of(text_or(best["name"], "")));
  w.obs_s = best["obsTime"].as<int64_t>();
  w.temp_c = best["temp"].as<float>();
  if (best["wspd"].is<float>())
    w.wind_kt = (int16_t) std::max(0.0f, std::min(300.0f, best["wspd"].as<float>()));
  if (best["wgst"].is<float>())
    w.gust_kt = (int16_t) std::max(0.0f, std::min(300.0f, best["wgst"].as<float>()));
  if (best["wdir"].is<int>() && best["wdir"].as<int>() >= 0 && best["wdir"].as<int>() <= 360)
    w.wind_deg = (int16_t) best["wdir"].as<int>();
  // 1.5, or "10+" as text
  JsonVariantConst vis = best["visib"];
  if (vis.is<float>()) {
    w.vis_mi = vis.as<float>();
  } else if (vis.is<const char *>() && vis.as<const char *>()[0] >= '0' && vis.as<const char *>()[0] <= '9') {
    w.vis_mi = strtof(vis.as<const char *>(), nullptr);
    w.vis_over = strchr(vis.as<const char *>(), '+') != nullptr;
  }
  if (!(w.vis_mi >= 0 && w.vis_mi <= 100))
    w.vis_mi = -1;
  const char *cover = text_or(best["cover"], "");
  w.sky_known = cover[0] != '\0';
  for (JsonObjectConst c : best["clouds"].as<JsonArrayConst>()) {
    const char *k = text_or(c["cover"], "");
    w.sky_known = true;
    if (strcmp(k, "BKN") != 0 && strcmp(k, "OVC") != 0 && strcmp(k, "OVX") != 0 && strcmp(k, "VV") != 0)
      continue;
    const int base = c["base"].is<int>() ? c["base"].as<int>() : -1;
    if (base >= 0 && base < 100000 && (w.ceiling_ft < 0 || base < w.ceiling_ft))
      w.ceiling_ft = base;
  }
  copy_cut(w.sky, sizeof w.sky, wx_words(text_or(best["wxString"], ""), cover));
  static const char *const kCats[] = {"", "VFR", "MVFR", "IFR", "LIFR"};
  for (int i = 1; i < 5; i++)
    if (strcmp(text_or(best["fltCat"], ""), kCats[i]) == 0)
      w.cat = (FlightCat) i;
  out = w;
  found = true;
  return true;
}

Frame wx_frame(const AirportWx &w, const Units &u, bool alone) {
  Frame f;
  put(f, 1, 0, 90, kColValue, alone ? "No planes nearby" : "Airport weather");
  // The usual chart colors
  static const char *const kCats[] = {"", "VFR", "MVFR", "IFR", "LIFR"};
  static const uint32_t kCatInk[] = {0, kColDist, kColType, kColAlert, 0xFF60FF};
  put(f, 100, 0, 27, kCatInk[(int) w.cat], kCats[(int) w.cat], Align::RIGHT);
  // Its US code as on tickets: ATL, not KATL
  const std::string id = w.id[0] == 'K' ? w.id + 1 : w.id;
  put(f, 1, 8, 126, kColRoute, fit_words(id + " " + w.town, 25));
  const bool us = in_us(w.id);
  const int temp = (int) std::lround(us ? w.temp_c * 9 / 5 + 32 : w.temp_c);
  put(f, 1, 17, 64, kColValue, std::to_string(temp) + (us ? "\xC2\xB0" "F" : "\xC2\xB0" "C"), Align::LEFT, BoardFont::S16);
  put(f, 1, 32, 70, kColType, w.sky);
  f.sky.x = kArtX;
  f.sky.y = kArtY;
  f.sky.w = kArtW;
  f.sky.h = kArtH;
  const struct {
    const char *name;
    std::string value;
  } rows[] = {{"Wind", wind_text(w, u.speed)}, {"Visibility", vis_text(w, u.dist)}, {"Ceiling", ceiling_text(w, u.alt)}};
  int y = 40;
  for (const auto &r : rows) {
    put(f, 1, y, 52, kColDim, r.name);
    put(f, 56, y, 71, kColValue, r.value);
    y += 8;
  }
  return f;
}

}
