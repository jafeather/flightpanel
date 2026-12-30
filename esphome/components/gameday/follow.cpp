// Followed people's flights (follow.h).
#include "follow.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "apps.h"
#include "clock_card.h"
#include "flight_airlines.h"

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("Os")
#endif

namespace flights {

namespace {

const int64_t kLostS = 6 * 3600;
const int64_t kLateS = 10 * 60;
const int64_t kTaxiInS = 10 * 60;

void put(Frame &f, int x, int y, int w, uint32_t color, const std::string &text, Align a = Align::LEFT,
         BoardFont font = BoardFont::S8) {
  if (text.empty() || f.items.size() >= kFrameMax)
    return;
  Text t;
  t.x = (int16_t) x;
  t.y = (int16_t) y;
  t.w = (int16_t) w;
  t.font = font;
  t.align = a;
  t.color = color;
  // Whole glyphs, so UTF-8 stays whole
  const size_t max = (size_t) (w / font_px(font));
  size_t at = 0;
  for (size_t n = 0; at < text.size(); at++)
    if (((unsigned char) text[at] & 0xC0) != 0x80 && n++ == max)
      break;
  t.text = text.substr(0, at);
  f.items.push_back(t);
}

uint32_t brand_ink(const AirlineName *a, int min) {
  const int top = a != nullptr ? std::max(a->rgb[0], std::max(a->rgb[1], a->rgb[2])) : 0;
  if (top == 0)
    return 0;
  uint32_t out = 0;
  for (int v : {(int) a->rgb[0], (int) a->rgb[1], (int) a->rgb[2]})
    out = out << 8 | (uint32_t) (top < min ? v * min / top : v);
  return out;
}

std::string time_text(int64_t t) { return espn::clock_time_text(espn::app_local(t)); }

// "1h 48m", "48m".
std::string span_text(int64_t s) {
  const long m = (long) (std::max<int64_t>(s, 0) + 30) / 60;
  if (m >= 48 * 60)
    return std::to_string(m / 1440) + " days";
  return m >= 60 ? std::to_string(m / 60) + "h " + std::to_string(m % 60) + "m" : std::to_string(m) + "m";
}

struct Eta {
  int64_t at{0};
  bool guess{false};
  int64_t late{0};  // seconds past the schedule
};

Eta eta_of(const FollowPerson &p, const FollowLive &l) {
  Eta e;
  e.at = follow_estimate(l);
  e.guess = e.at != 0;
  if (e.at == 0)
    e.at = p.arr;
  if (e.guess && p.arr != 0)
    e.late = e.at - p.arr;
  return e;
}

// The flown share of the leg, 0 to 1; below 0 unknown.
float flown(const FollowLive &l) {
  if (!std::isfinite(l.from.lat) || !std::isfinite(l.to.lat) || !std::isfinite(l.plane.lat))
    return -1;
  const double a = distance_nm(l.from.lat, l.from.lon, l.plane.lat, l.plane.lon),
               b = distance_nm(l.plane.lat, l.plane.lon, l.to.lat, l.to.lon);
  return a + b > 0 ? (float) (a / (a + b)) : -1;
}

}  // namespace

// ---- Settings ----------------------------------------------------------------

bool clean_flight(const std::string &in, char out[9]) {
  std::string s;
  for (unsigned char c : in) {
    if (c == ' ' || c == '-')
      continue;
    c = (unsigned char) toupper(c);
    if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) || s.size() >= 8)
      return false;
    s += (char) c;
  }
  auto digit = [&s](size_t i) { return i < s.size() && s[i] >= '0' && s[i] <= '9'; };
  if (!airline_callsign(s.c_str()) || !digit(3)) {
    // Two-character airline code, then the number
    if (!digit(2) || (digit(0) && digit(1)))
      return false;
    const std::string iata = s.substr(0, 2);
    const char *icao = nullptr;
    for (const AirlineName &a : kAirlines)
      // Two shared codes belong to the later airline
      if (iata == a.iata && (icao == nullptr || iata == "MQ" || iata == "YX"))
        icao = a.icao;
    if (icao == nullptr)
      return false;
    s = icao + s.substr(2);
    if (s.size() > 8)
      return false;
  }
  // The number: digits, then at most two letters
  size_t i = 3;
  while (digit(i))
    i++;
  if (s.size() - i > 2)
    return false;
  for (; i < s.size(); i++)
    if (digit(i))
      return false;
  memset(out, 0, 9);
  memcpy(out, s.data(), s.size());
  return true;
}

void follow_clean(FollowPrefs &p) {
  for (FollowPerson &w : p.people) {
    w.name[kFollowNameMax] = '\0';
    w.callsign[8] = '\0';
    char ok[9];
    if (w.callsign[0] == '\0' || !clean_flight(w.callsign, ok) || strcmp(ok, w.callsign) != 0 || w.name[0] == '\0' ||
        w.dep < 0 || w.arr < 0)
      w = FollowPerson();
  }
  if (p.start_h > 24)
    p.start_h = 2;
  if (p.keep_min > 240)
    p.keep_min = 30;
  p.stay = p.stay != 0;
  if (p.view_s < 3 || p.view_s > 120)
    p.view_s = kFollowSec;
  if (p.speed > (uint8_t) FollowSpeed::KMH)
    p.speed = 0;
}

namespace {

bool read_epoch(const std::string &s, int64_t &out) {
  if (s.empty() || s.size() > 11)
    return false;
  out = 0;
  for (char c : s) {
    if (c < '0' || c > '9')
      return false;
    out = out * 10 + (c - '0');
  }
  return true;
}

// The font's ASCII and Latin-1 only.
bool name_ok(const std::string &s) {
  if (s.empty() || s.size() > kFollowNameMax || glyphs(s) > kFollowGlyphs)
    return false;
  for (size_t i = 0; i < s.size(); i++) {
    const unsigned char c = (unsigned char) s[i];
    if (c >= 0x20 && c < 0x7F)
      continue;
    if ((c != 0xC2 && c != 0xC3) || i + 1 >= s.size() || ((unsigned char) s[i + 1] & 0xC0) != 0x80 ||
        (c == 0xC2 && (unsigned char) s[i + 1] < 0xA0))
      return false;
    i++;
  }
  return true;
}

bool iata_ok(const std::string &s) {
  return s.size() == 3 && std::all_of(s.begin(), s.end(), [](char c) { return c >= 'A' && c <= 'Z'; });
}

}  // namespace

bool follow_people(const std::string &value, FollowPerson (&out)[kFollows]) {
  for (FollowPerson &p : out)
    p = FollowPerson();
  if (value == "none")
    return true;
  size_t n = 0;
  for (size_t at = 0; at <= value.size();) {
    const size_t end = std::min(value.find(';', at), value.size());
    std::string part[4];
    size_t k = 0;
    for (size_t i = at; i < end; i++) {
      if (value[i] != ',')
        part[k] += value[i];
      else if (++k > 3)
        return false;
    }
    FollowPerson p;
    int64_t dep = 0, arr = 0;
    if (n >= kFollows || k != 3 || !name_ok(part[0]) || !clean_flight(part[1], p.callsign) ||
        !read_epoch(part[2], dep) || !read_epoch(part[3], arr) || (dep != 0 && arr != 0 && arr <= dep))
      return false;
    memcpy(p.name, part[0].data(), part[0].size());
    p.dep = dep;
    p.arr = arr;
    out[n++] = p;
    at = end + 1;
  }
  return true;
}

void link_clean(LinkPrefs &p) {
  p.id[sizeof p.id - 1] = '\0';
  p.name[kFollowNameMax] = '\0';
  char ok[sizeof p.id];
  if (p.id[0] != '\0' && !clean_link(p.id, ok))
    p.id[0] = '\0';
  if (!name_ok(p.name))
    strcpy(p.name, "Pilot");
}

bool clean_link(const std::string &in, char out[128]) {
  std::string s = in;
  const size_t from = s.find("/s/");
  if (s.compare(0, 8, "https://") == 0) {
    if (s.compare(8, 18, "script.google.com/") != 0 || from == std::string::npos)
      return false;
    s = s.substr(from + 3);
    const size_t end = s.find('/');
    // "/dev" needs a sign-in
    if (end == std::string::npos || s.compare(end, 5, "/exec") != 0)
      return false;
    s.resize(end);
  }
  if (s.size() < 20 || s.size() > 127)
    return false;
  for (char c : s)
    if (!isalnum((unsigned char) c) && c != '-' && c != '_')
      return false;
  memset(out, 0, 128);
  memcpy(out, s.data(), s.size());
  return true;
}

std::string link_url(const LinkPrefs &p) { return std::string("https://script.google.com/macros/s/") + p.id + "/exec"; }

bool parse_link_from(espn::AppStream &in, const char *name, LinkList &out) {
  out = LinkList();
  if (detail::peek_past_space(in) != '{')
    return false;  // a sign-in or error page
  JsonDocument filter(json_allocator());
  filter["error"] = true;
  filter["unread"] = true;
  JsonObject want = filter["flights"].add<JsonObject>();
  for (const char *k : {"name", "flight", "from", "to", "dep", "arr"})
    want[k] = true;
  JsonDocument doc(json_allocator());
  if (in.json(doc, filter, 6) || !doc["flights"].is<JsonArrayConst>())
    return false;
  const char *error = doc["error"] | "";
  out.no_calendar = strcmp(error, "calendar") == 0;
  if (error[0] != '\0' && !out.no_calendar)
    return false;
  int unread = doc["unread"] | 0;
  for (JsonObjectConst o : doc["flights"].as<JsonArrayConst>()) {
    if (out.n >= kLinked)
      break;
    FollowPerson p;
    const int64_t dep = o["dep"] | (int64_t) 0, arr = o["arr"] | (int64_t) 0;
    // An airline the panel doesn't know
    if (dep <= 0 || arr <= dep || !clean_flight(o["flight"] | "", p.callsign)) {
      unread++;
      continue;
    }
    const std::string a = o["from"] | "", b = o["to"] | "";
    if (iata_ok(a) && iata_ok(b)) {
      memcpy(p.from, a.data(), 3);
      memcpy(p.to, b.data(), 3);
    }
    const std::string who = o["name"] | "";
    const std::string shown = name_ok(who) ? who : std::string(name);
    memcpy(p.name, shown.data(), std::min(shown.size(), kFollowNameMax));
    p.dep = dep;
    p.arr = arr;
    // Soonest first
    size_t at = out.n++;
    for (; at > 0 && out.f[at - 1].p.dep > p.dep; at--)
      out.f[at] = out.f[at - 1];
    out.f[at] = Linked();
    out.f[at].p = p;
  }
  out.unread = (uint8_t) std::min(std::max(unread, 0), 255);
  return true;
}

bool same_leg(const FollowPerson &a, const FollowPerson &b) {
  return strcmp(a.callsign, b.callsign) == 0 && std::llabs(a.dep - b.dep) < 90 * 60;
}

void follow_merge(const FollowPrefs &typed, const LinkList &l, FollowPerson (&out)[kFollows]) {
  for (size_t i = 0; i < kFollows; i++)
    out[i] = typed.people[i];
  size_t at = 0;
  for (uint8_t k = 0; k < l.n; k++) {
    const FollowPerson &p = l.f[k].p;
    bool skip = l.f[k].done;
    for (const FollowPerson &q : out)
      skip = skip || same_leg(p, q) || (q.dep == 0 && strcmp(p.callsign, q.callsign) == 0);
    if (skip)
      continue;
    while (at < kFollows && out[at].callsign[0] != '\0')
      at++;
    if (at == kFollows)
      return;
    out[at] = p;
  }
}

Units follow_units(const FollowPrefs &s, Units u) {
  switch ((FollowSpeed) s.speed) {
    case FollowSpeed::MPH:
      u.speed = SpeedUnit::MPH;
      break;
    case FollowSpeed::KNOTS:
      u.speed = SpeedUnit::KNOTS;
      break;
    case FollowSpeed::KMH:
      u.speed = SpeedUnit::KMH;
      break;
    default:
      break;
  }
  return u;
}

// ---- States ------------------------------------------------------------------

namespace {

// The latest this flight could still be flying.
int64_t last_s(const FollowPerson &p) { return p.arr != 0 ? p.arr + 6 * 3600 : p.dep + 24 * 3600; }

}  // namespace

int64_t follow_landed(const FollowLive &l, int64_t now) {
  if (l.landed != 0)
    return l.landed;
  // Receivers lose a plane low on its approach
  const Plane &p = l.plane;
  if (!l.airborne || now - l.heard <= kFollowFreshS || p.alt_ft == kNoAlt || p.vrate_fpm > 200)
    return 0;
  if (std::isfinite(l.to.lat))
    return p.alt_ft < 8000 && distance_nm(p.lat, p.lon, l.to.lat, l.to.lon) < 25 ? l.heard : 0;
  return p.alt_ft < 3000 && p.vrate_fpm < -300 ? l.heard : 0;
}

FollowState follow_state(const FollowPerson &p, const FollowLive &l, const FollowPrefs &s, int64_t now) {
  if (p.callsign[0] == '\0' || now <= 0)
    return FollowState::NONE;
  const int64_t down = follow_landed(l, now);
  if (down != 0)
    return now - down < (int64_t) s.keep_min * 60 ? FollowState::LANDED : FollowState::NONE;
  if (l.airborne) {
    if (now - l.heard <= kFollowFreshS)
      return FollowState::AIR;
    const int64_t eta = follow_estimate(l);
    return now - l.heard <= kLostS && (eta == 0 || now < eta + 3600) ? FollowState::LOST : FollowState::NONE;
  }
  if (p.dep == 0 || now < p.dep - (int64_t) s.start_h * 3600)
    return FollowState::NONE;
  return now < (p.arr != 0 ? p.arr : p.dep + 6 * 3600) ? FollowState::BEFORE : FollowState::NONE;
}

bool follow_over(const FollowPerson &p, const FollowLive &l, const FollowPrefs &s, int64_t now) {
  const int64_t down = follow_landed(l, now);
  if (down != 0)
    return now - down >= std::max<int64_t>((int64_t) s.keep_min * 60, 600);
  return now > last_s(p);
}

const char *follow_key(FollowState s) {
  static const char *const k[] = {"waiting", "before", "air", "lost", "landed"};
  return k[(int) s];
}

uint32_t follow_gap_s(const FollowPerson &p, const FollowLive &l, int64_t now) {
  if (p.callsign[0] == '\0')
    return 0;
  if (p.dep != 0 && (now < p.dep - 3600 || now > last_s(p) || follow_landed(l, now) != 0))
    return 0;
  // No date: its number may fly again
  if (follow_landed(l, now) != 0)
    return 600;
  return l.airborne || p.dep != 0 ? kTrackPollMs / 1000 : 120;
}

void follow_heard(const FollowPerson &p, FollowLive &l, const Plane &plane, int64_t now) {
  const int64_t down = follow_landed(l, now);
  if (down != 0) {
    // Heard again on approach, or a later flight
    if (plane.tier != Tier::AIR || (l.landed != 0 && (p.dep != 0 || now - down < 1800)))
      return;
    if (now - down >= 1800)
      l = FollowLive();
  }
  // No date: a new day's flight starts over
  if (p.dep == 0 && l.airborne && now - l.heard > kLostS)
    l = FollowLive();
  if (plane.tier == Tier::GROUND && l.airborne)
    l.landed = now;
  else if (plane.tier == Tier::AIR)
    l.airborne = true;
  // A route found before departure is checked again
  if (l.heard == 0 && p.from[0] == '\0')
    l.from = l.to = Stop();
  l.plane = plane;
  l.heard = now;
}

size_t follow_codes(const FollowPerson &p, FollowCode (&out)[kFollowCodes]) {
  memcpy(out[0].callsign, p.callsign, sizeof p.callsign);
  out[0].shared = false;
  // Partners in turn; the shared ones last
  static const struct {
    char icao[4], own[4][4], shared[2][4];
  } kPartners[] = {{"AAL", {"PDT", "JIA", "ENY", ""}, {"SKW", "RPA"}},
                   {"DAL", {"EDV", "", "", ""}, {"SKW", "RPA"}},
                   {"UAL", {"GJS", "UCA", "ASH", ""}, {"SKW", "RPA"}},
                   {"ASA", {"QXE", "", "", ""}, {"SKW", ""}}};
  size_t n = 1;
  // Their numbers have four digits
  if (atoi(p.callsign + 3) < 2000)
    return n;
  for (const auto &m : kPartners) {
    if (memcmp(p.callsign, m.icao, 3) != 0)
      continue;
    auto add = [&](const char *icao, bool shared) {
      if (icao[0] == '\0' || n >= kFollowCodes)
        return;
      out[n].shared = shared;
      memcpy(out[n].callsign, p.callsign, sizeof p.callsign);
      memcpy(out[n++].callsign, icao, 3);
    };
    for (const char *c : m.own)
      add(c, false);
    for (const char *c : m.shared)
      add(c, true);
  }
  return n;
}

bool route_fits(const FollowPerson &p, const Route &r) {
  if (r.state != RouteState::KNOWN || p.from[0] == '\0')
    return false;
  for (int i = 0; i + 1 < r.n; i++)
    if (std::string(r.stops[i].code) == std::string(p.from, 3) && std::string(r.stops[i + 1].code) == std::string(p.to, 3))
      return true;
  return false;
}

void follow_route(const FollowPerson &p, FollowLive &l, const Route &r) {
  if (r.state != RouteState::KNOWN)
    return;
  if (p.from[0] != '\0') {
    // The calendar knows better than a route list
    for (int i = 0; route_fits(p, r) && i + 1 < r.n; i++)
      if (memcmp(r.stops[i].code, p.from, 3) == 0 && memcmp(r.stops[i + 1].code, p.to, 3) == 0) {
        l.from = r.stops[i];
        l.to = r.stops[i + 1];
        return;
      }
    return;
  }
  if (l.heard != 0) {
    const Leg leg = route_leg(r, l.plane);
    if (!leg.shown())
      return;
    l.from = *leg.from;
    l.to = *leg.to;
  } else if (r.n == 2 && l.from.code[0] == '\0') {
    l.from = r.stops[0];
    l.to = r.stops[1];
  }
}

int64_t follow_estimate(const FollowLive &l) {
  const Plane &p = l.plane;
  if (!l.airborne || !std::isfinite(l.to.lat) || !std::isfinite(p.lat) || p.gs_kt < 60)
    return 0;
  const double nm = distance_nm(p.lat, p.lon, l.to.lat, l.to.lon);
  // A climb's speed says little about the cruise
  const double kt = p.vrate_fpm > 300 && nm > 150 ? std::max(400.0, (double) p.gs_kt) : p.gs_kt;
  return l.heard + (int64_t) (nm * 1.03 / kt * 3600) + kTaxiInS;
}

std::string follow_url(Source s, const char *callsign) {
  return s == Source::ADSBLOL ? std::string("https://") + kAdsbLolHost + "/v2/callsign/" + callsign
                              : std::string("https://") + kAdsbFiHost + "/api/v2/callsign/" + callsign;
}

// ---- Screens -----------------------------------------------------------------

const uint8_t *follow_arrow(int eighth) {
  static uint8_t bits[8][(kArrowPx * kArrowPx + 3) / 4];
  static bool made = false;
  if (!made) {
    static const char *const kArt[2] = {"...#..."
                                        "..###.."
                                        ".#.#.#."
                                        "...#..."
                                        "...#..."
                                        "...#..."
                                        ".......",
                                        "......."
                                        "..####."
                                        "....##."
                                        "...#.#."
                                        "..#..#."
                                        ".#....."
                                        "......."};
    for (int e = 0; e < 8; e++)
      for (int i = 0; i < kArrowPx * kArrowPx; i++) {
        if (kArt[e & 1][i] != '#')
          continue;
        int x = i % kArrowPx, y = i / kArrowPx;
        for (int k = 0; k < e / 2; k++) {
          const int nx = kArrowPx - 1 - y;
          y = x;
          x = nx;
        }
        const int at = y * kArrowPx + x;
        bits[e][at / 4] |= (uint8_t) (1u << (2 * (at % 4)));
      }
    made = true;
  }
  return bits[eighth & 7];
}

namespace {

// The calendar's airports until a route is found.
FollowLive with_codes(const FollowPerson &p, const FollowLive &l) {
  FollowLive v = l;
  if (v.from.code[0] == '\0' && p.from[0] != '\0') {
    memcpy(v.from.code, p.from, 3);
    memcpy(v.to.code, p.to, 3);
  }
  return v;
}

}  // namespace

FollowFrame follow_card(const FollowPerson &p, const FollowLive &heard, FollowState st, const Units &u, int64_t now) {
  FollowFrame out;
  const FollowLive l = with_codes(p, heard);
  Frame &f = out.f;
  f.items.reserve(16);
  const Plane &pl = l.plane;
  const AirlineName *air = airline_for(p.callsign);
  const std::string number = flight_number(p.callsign);
  // The flight, whose it is, the airline and its logo
  put(f, 1, 0, 64, pl.emergency && st == FollowState::AIR ? kColAlert : kColCallsign, number, Align::LEFT, BoardFont::S16);
  const int rx = 4 + 8 * (int) number.size(), lx = 127 - kLogoPx;
  put(f, rx, 0, lx - 2 - rx, kColName, p.name, Align::RIGHT);
  if (air != nullptr) {
    put(f, rx, 8, lx - 2 - rx, kColAirline, fit_words(air->name, (size_t) (lx - 2 - rx) / 5), Align::RIGHT);
    const std::string chip = logo_chip(*air, number);
    const uint32_t ink = brand_ink(air, 0xFF);
    const BoardFont font = chip.size() <= 2 ? BoardFont::S12 : BoardFont::S8;
    Logo g;
    g.x = (int16_t) lx;
    memcpy(g.icao, air->icao, sizeof g.icao);
    g.alt = (int8_t) f.items.size();
    put(f, lx, (kLogoPx - font_rows(font)) / 2, kLogoPx, ink != 0 ? ink : kColAirline, chip, Align::CENTER, font);
    if (air->logo != kLogoNone)
      f.logos.push_back(g);
  }
  // The route, and the picture beside it
  std::string a, b;
  int ax = kArtX;
  PlaneKind kind = plane_kind(pl.type, pl.category);
  if (l.from.code[0] != '\0' && route_lines(l.from.code, l.to.code, 16, a, b)) {
    ax = std::max(kArtX, 5 * (int) std::max(glyphs(a), glyphs(b)) + 3);
    put(f, 1, kRouteY, ax - 1, kColRoute, a);
    put(f, 1, kRouteY + kRouteGap, ax - 1, kColRoute, b);
  } else if (l.from.code[0] != '\0') {
    put(f, 1, 17, 70, kColRoute, std::string(l.from.code) + "-" + l.to.code, Align::LEFT, BoardFont::S12);
  } else {
    put(f, 1, 19, 70, kColDim, "Route unknown");
  }
  if (kind == PlaneKind::NONE)
    kind = PlaneKind::GENERIC;
  const PlaneSprite *sp = plane_sprite(kind);
  if (sp->w > 128 - ax)
    kind = plane_sprite(PlaneKind::NARROW)->w <= 128 - ax ? PlaneKind::NARROW : PlaneKind::NONE;
  const bool west = pl.track >= 0 ? pl.track > 180
                                  : std::isfinite(l.to.lat) && std::isfinite(l.from.lat) &&
                                        bearing_deg(l.from.lat, l.from.lon, l.to.lat, l.to.lon) > 180;
  f.sky.x = (int16_t) ax;
  f.sky.y = kArtY;
  f.sky.w = (uint8_t) (128 - ax);
  f.sky.h = kArtH;
  f.sky.kind = kind;
  f.sky.flip = west;
  const uint32_t tail = brand_ink(air, 0xD0);
  f.sky.tail = tail != 0 ? tail : kColTail;
  std::string type = pl.type[0] != '\0' ? type_text(pl.type, 14) : "";
  put(f, 1, 32, 70, kColType, type.empty() ? "Type unknown" : type);

  const Eta eta = eta_of(p, l);
  const bool late = eta.late >= kLateS;
  const uint32_t ink = late ? kColLate : kColDist;
  auto bar = [&](float part, uint32_t color) {
    out.bar_x = (int16_t) ax;
    out.bar_w = (int16_t) (128 - ax);
    out.bar_on = (int16_t) lroundf(std::min(1.0f, std::max(0.0f, part)) * (128 - ax));
    out.bar_left = west;
    out.bar_color = color;
  };
  auto eta_row = [&](const std::string &right, uint32_t color) {
    // "~": worked out here, not the airline's
    put(f, 1, 56, 65, ink, eta.at == 0 ? "ETA unknown" : (eta.guess ? "ETA ~" : "ETA ") + time_text(eta.at));
    put(f, 67, 56, 60, color, right, Align::RIGHT);
  };
  if (st == FollowState::BEFORE) {
    bar(0, kColDist);
    put(f, 1, 40, 126, kColValue, "Departs " + time_text(p.dep));
    if (now < p.dep)
      put(f, 1, 48, 126, kColDim, "in " + span_text(p.dep - now));
    else
      put(f, 1, 48, 126, kColDim, l.heard != 0 ? "Taxiing" : "Not in the air yet");
    if (p.arr != 0)
      eta_row("Scheduled", kColDim);
    return out;
  }
  if (st == FollowState::LANDED) {
    const int64_t down = follow_landed(l, now);
    bar(1, kColDist);
    put(f, 1, 40, 126, kColDist, "Landed " + time_text(down));
    const int64_t off = p.arr != 0 ? down - p.arr : 0;
    if (p.arr != 0)
      put(f, 1, 48, 126, off >= kLateS ? kColLate : kColDim,
          std::llabs(off) < 60 ? "On time" : span_text(std::llabs(off)) + (off > 0 ? " late" : " early"));
    put(f, 1, 56, 126, kColDim, span_text(now - down) + " ago");
    return out;
  }
  const bool lost = st == FollowState::LOST;
  const uint32_t live = lost ? kColOld : kColValue;
  const float part = flown(l);
  if (part >= 0)
    bar(part, lost ? kColOld : ink);
  put(f, 1, 40, 60, live, alt_text(pl, u.alt, Fmt::FULL));
  put(f, 66, 40, 61, live, speed_text(pl, u.speed, Fmt::FULL), Align::RIGHT);
  if (pl.track >= 0) {
    out.arrow = (int8_t) ((int) lroundf(pl.track / 45.0f) & 7);
    out.arrow_color = live;
    put(f, 10, 48, 50, live, std::string(compass8(pl.track)) + " " + std::to_string((int) std::lround(pl.track) % 360) + "\xC2\xB0");
  }
  if (lost)
    put(f, 62, 48, 65, kColLate, span_text(now - l.heard) + " old", Align::RIGHT);
  else
    put(f, 66, 48, 61, kColDim, climb_text(pl), Align::RIGHT);
  if (late)
    eta_row(span_text(eta.late) + " late", kColLate);
  else
    eta_row(eta.at == 0 ? "" : eta.at > now ? span_text(eta.at - now) + " left" : "Arriving", kColDim);
  return out;
}

Frame follow_list(const FollowPrefs &s, const FollowLive (&live)[kFollows], const Units &u, int64_t now) {
  Frame f;
  f.items.reserve(26);
  int n = 0;
  for (size_t i = 0; i < kFollows; i++)
    n += follow_flying(follow_state(s.people[i], live[i], s, now));
  int y = 0;
  const int step = n < 4 ? 18 : 16;
  if (n < 4) {
    put(f, 1, 0, 60, kColDim, "Following");
    put(f, 66, 0, 61, kColDim, std::to_string(n) + " flights", Align::RIGHT);
    y = 8;
  }
  for (size_t i = 0; i < kFollows; i++) {
    const FollowPerson &p = s.people[i];
    const FollowLive l = with_codes(p, live[i]);
    const FollowState st = follow_state(p, l, s, now);
    if (!follow_flying(st))
      continue;
    const uint32_t ink = st == FollowState::LOST ? kColOld : kColValue;
    const Eta eta = eta_of(p, l);
    put(f, 1, y, 50, kColName, fit_words(p.name, 10).empty() ? p.name : fit_words(p.name, 10));
    put(f, 53, y, 36, kColCallsign, flight_number(p.callsign));
    if (l.from.code[0] != '\0')
      put(f, 90, y, 37, kColRoute, std::string(l.from.code) + "-" + l.to.code, Align::RIGHT);
    put(f, 1, y + 8, 40, eta.late >= kLateS ? kColLate : kColDist, eta.at != 0 ? time_text(eta.at) : "No ETA");
    put(f, 42, y + 8, 40, ink, alt_text(l.plane, u.alt, Fmt::BARE) + (u.alt == AltUnit::FEET ? "ft" : "m"), Align::RIGHT);
    put(f, 85, y + 8, 30, ink, speed_text(l.plane, u.speed, Fmt::SHORT), Align::RIGHT);
    if (l.plane.track >= 0)
      put(f, 117, y + 8, 10, kColDim, compass8(l.plane.track), Align::RIGHT);
    y += step;
  }
  return f;
}

FollowFrame follow_sample(int step, const Units &u, int64_t now) {
  FollowPrefs s;
  FollowLive live[kFollows];
  auto make = [&](size_t i, const char *name, const char *cs, const char *type, Stop from, Stop to, float part, int alt,
                  float kt, int rate) {
    memcpy(s.people[i].name, name, strlen(name));
    memcpy(s.people[i].callsign, cs, strlen(cs));
    FollowLive &l = live[i];
    l.from = from;
    l.to = to;
    l.airborne = true;
    l.heard = now;
    Plane &p = l.plane;
    memcpy(p.callsign, cs, strlen(cs));
    memcpy(p.type, type, strlen(type));
    p.lat = from.lat + (to.lat - from.lat) * part;
    p.lon = from.lon + (to.lon - from.lon) * part;
    p.alt_ft = alt;
    p.gs_kt = kt;
    p.vrate_fpm = (int16_t) rate;
    p.track = (float) bearing_deg(p.lat, p.lon, to.lat, to.lon);
    s.people[i].arr = follow_estimate(l);
  };
  auto stop = [](const char *code, float lat, float lon) {
    Stop t;
    memcpy(t.code, code, strlen(code));
    t.lat = lat;
    t.lon = lon;
    return t;
  };
  make(0, "Alex", "DAL1234", "B739", stop("ATL", 33.64f, -84.43f), stop("SEA", 47.45f, -122.31f), 0.62f, 36000, 407, 0);
  FollowPerson &p = s.people[0];
  FollowLive &l = live[0];
  FollowState st = FollowState::AIR;
  switch (step) {
    case 0:
      p.dep = now + 80 * 60;
      p.arr = p.dep + 287 * 60;
      l.airborne = false;
      l.heard = 0;
      l.plane.lat = l.plane.lon = NAN;
      l.plane.track = -1;
      l.plane.type[0] = '\0';
      st = FollowState::BEFORE;
      break;
    case 2:
      l.plane.alt_ft = 11400;
      l.plane.vrate_fpm = -1500;
      p.arr -= 29 * 60;
      break;
    case 3:
      l.heard = now - 12 * 60;
      st = FollowState::LOST;
      break;
    case 4:
      l.landed = now - 5 * 60;
      p.arr = l.landed + 3 * 60;
      st = FollowState::LANDED;
      break;
    case 5: {
      make(1, "Jordan", "UAL567", "A320", stop("DEN", 39.86f, -104.67f), stop("ORD", 41.98f, -87.9f), 0.85f, 11400, 301,
           -1400);
      s.people[1].arr -= 29 * 60;
      make(2, "Sam", "AAL89", "B738", stop("DFW", 32.9f, -97.04f), stop("MIA", 25.79f, -80.29f), 0.3f, 33000, 433, 0);
      FollowFrame out;
      out.f = follow_list(s, live, u, now);
      return out;
    }
    default:
      break;
  }
  return follow_card(p, l, st, u, now);
}

}  // namespace flights
