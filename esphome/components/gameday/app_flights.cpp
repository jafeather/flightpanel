// The Flight Tracker display (app_flights.h).
#include "app_flights.h"

#include <cmath>
#include <cstring>

#include "connect_card.h"
#include "landmarks.h"
#include "sky.h"
#include "timezones.h"

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("Os")
#endif

namespace flights {

namespace {

const char *const kHosts[] = {"flightradar24.com", "adsb.fi", "adsb.lol", "adsb.im", "adsbdb.com",
                              "aviationweather.gov", "script.google.com", "script.googleusercontent.com", nullptr};

uint32_t ms_of(int64_t now) { return (uint32_t) ((uint64_t) now * 1000u); }

// One signed decimal, rounded to 4 places.
bool read_deg(const char *&s, int32_t max_e4, int32_t &out) {
  bool neg = false;
  if (*s == '+' || *s == '-')
    neg = *s++ == '-';
  int64_t whole = 0;
  int digits = 0;
  for (; *s >= '0' && *s <= '9'; s++)
    if (++digits > 3)
      return false;
    else
      whole = whole * 10 + (*s - '0');
  if (digits < 1)
    return false;
  int64_t frac = 0;
  if (*s == '.') {
    s++;
    int64_t place = 10000;
    for (; *s >= '0' && *s <= '9'; s++, place /= 10)
      frac += (*s - '0') * place;
  }
  const int64_t e4 = (whole * 100000 + frac + 5) / 10;
  if (e4 > max_e4)
    return false;
  out = (int32_t) (neg ? -e4 : e4);
  return true;
}

bool space(char c) { return c == ' ' || c == '\t'; }

void copy_field(char *dst, size_t cap, const std::string &src) {
  const size_t n = std::min(src.size(), cap - 1);
  memcpy(dst, src.data(), n);
  dst[n] = '\0';
}

// Control characters out, cut on a UTF-8 boundary.
std::string clean_place(const std::string &v) {
  std::string out;
  for (unsigned char c : v)
    if (c >= 0x20 && c != 0x7F)
      out += (char) c;
  if (out.size() > kPlaceMax) {
    size_t n = kPlaceMax;
    while (n > 0 && ((unsigned char) out[n] & 0xC0) == 0x80)
      n--;
    out.resize(n);
  }
  return out;
}

void put_text(espn::AppFrame &out, const Frame &fr) {
  out.texts.reserve(fr.items.size());
  for (const Text &t : fr.items) {
    espn::AppText a;
    a.x = t.x;
    a.y = t.y;
    a.w = t.w;
    a.font = t.font;
    a.align = (espn::AppAlign) t.align;
    a.color = t.color;
    a.text = t.text;
    out.texts.push_back(std::move(a));
  }
  for (const Logo &l : fr.logos) {
    espn::AppIcon ic;
    ic.x = l.x;
    ic.y = l.y;
    ic.px = l.px;
    memcpy(ic.key, l.icao, sizeof l.icao);
    ic.url = logo_url;
    ic.alt = l.alt;
    ic.mark = true;
    out.icons.push_back(ic);
  }
  const Sky &k = fr.sky;
  out.sky.x = k.x;
  out.sky.y = k.y;
  out.sky.w = k.w;
  out.sky.h = k.h;
  out.sky.scale = k.scale;
  out.sky.kind = (uint8_t) k.kind;
  out.sky.flip = k.flip;
  out.sky.tail = k.tail;
  out.ticker = fr.ticker;
}

}

// ---- Settings ----------------------------------------------------------------

uint16_t radius_max(DistUnit u) { return u == DistUnit::KM ? 400 : u == DistUnit::NM ? 200 : 250; }

uint16_t next_step(DistUnit u, uint16_t from) {
  // The page's choices, then wider, to radius_max
  static const uint16_t kSteps[3][8] = {{5, 10, 15, 25, 50, 100, 150, 250},
                                        {5, 10, 25, 50, 100, 150, 250, 400},
                                        {5, 10, 15, 25, 50, 100, 150, 200}};
  for (uint16_t s : kSteps[(int) u <= 2 ? (int) u : 0])
    if (s > from)
      return s;
  return 0;
}

const char *dist_unit_key(DistUnit u) { return u == DistUnit::KM ? "km" : u == DistUnit::NM ? "nm" : "mi"; }

Home prefs_home(const Prefs &p) {
  Home h;
  if (p.lat_e4 != kNoCoord && p.lon_e4 != kNoCoord) {
    h.lat = p.lat_e4 / 10000.0;
    h.lon = p.lon_e4 / 10000.0;
  }
  h.radius_nm = to_nm(p.radius, (DistUnit) p.radius_unit);
  return h;
}

void prefs_clean(Prefs &p) {
  const bool coords = p.lat_e4 != kNoCoord && p.lon_e4 != kNoCoord && p.lat_e4 >= -900000 && p.lat_e4 <= 900000 &&
                      p.lon_e4 >= -1800000 && p.lon_e4 <= 1800000 && !(p.lat_e4 == 0 && p.lon_e4 == 0);
  if (!coords)
    p.lat_e4 = p.lon_e4 = kNoCoord;
  if (p.radius_unit > (uint8_t) DistUnit::NM)
    p.radius_unit = 0;
  if (p.radius < 1 || p.radius > radius_max((DistUnit) p.radius_unit)) {
    p.radius = kRadiusDefault;
    p.radius_unit = 0;
  }
  p.place[kPlaceMax] = '\0';
  p.receiver[kReceiverMax] = '\0';
}

std::string coord_text(int32_t lat_e4, int32_t lon_e4) {
  if (lat_e4 == kNoCoord || lon_e4 == kNoCoord)
    return "";
  auto one = [](int32_t v) {
    char buf[16];
    const uint32_t a = (uint32_t) (v < 0 ? -(int64_t) v : v);
    snprintf(buf, sizeof(buf), "%s%u.%04u", v < 0 ? "-" : "", (unsigned) (a / 10000), (unsigned) (a % 10000));
    return std::string(buf);
  };
  return one(lat_e4) + "," + one(lon_e4);
}

bool parse_coords(const std::string &v, int32_t &lat_e4, int32_t &lon_e4) {
  const char *s = v.c_str();
  while (space(*s))
    s++;
  int32_t lat = 0, lon = 0;
  if (!read_deg(s, 900000, lat))
    return false;
  const char *gap = s;
  while (space(*s))
    s++;
  if (*s == ',')
    s++;
  else if (s == gap)
    return false;
  while (space(*s))
    s++;
  if (!read_deg(s, 1800000, lon))
    return false;
  while (space(*s))
    s++;
  if (*s != '\0' || (lat == 0 && lon == 0))
    return false;
  lat_e4 = lat;
  lon_e4 = lon;
  return true;
}

bool parse_radius(const std::string &v, uint16_t &n, uint8_t &unit) {
  size_t i = 0;
  uint32_t num = 0;
  for (; i < v.size() && i < 3 && v[i] >= '0' && v[i] <= '9'; i++)
    num = num * 10 + (uint32_t) (v[i] - '0');
  if (i == 0 || num < 1)
    return false;
  const std::string rest = v.substr(i);
  DistUnit u;
  if (rest.empty() || rest == "mi")
    u = DistUnit::MILES;
  else if (rest == "km")
    u = DistUnit::KM;
  else if (rest == "nm")
    u = DistUnit::NM;
  else
    return false;
  n = (uint16_t) std::min<uint32_t>(num, radius_max(u));
  unit = (uint8_t) u;
  return true;
}

Units units_for_zone(int tz_index) { return espn::tz_miles(tz_index) ? Units() : units_metric(); }

espn::AppSet prefs_set(Prefs &p, const std::string &key, const std::string &value) {
  const Prefs was = p;
  if (key == "flyhome") {
    if (value.empty() || value == "none") {
      p.lat_e4 = p.lon_e4 = kNoCoord;
      p.place[0] = '\0';
    } else {
      int32_t lat = 0, lon = 0;
      if (!parse_coords(value, lat, lon))
        return espn::AppSet::REFUSED;
      p.lat_e4 = lat;
      p.lon_e4 = lon;
    }
  } else if (key == "flyplace") {
    copy_field(p.place, sizeof(p.place), clean_place(value));
  } else if (key == "flyradius") {
    uint16_t n = 0;
    uint8_t unit = 0;
    if (!parse_radius(value, n, unit))
      return espn::AppSet::REFUSED;
    p.radius = n;
    p.radius_unit = unit;
  } else if (key == "flyreceiver") {
    const std::string v = value == "none" ? std::string() : value;
    if (v.size() > kReceiverMax)
      return espn::AppSet::REFUSED;
    for (unsigned char c : v)
      if (c <= 0x20 || c >= 0x7F)
        return espn::AppSet::REFUSED;
    copy_field(p.receiver, sizeof(p.receiver), v);
  } else {
    return espn::AppSet::REFUSED;
  }
  return memcmp(&was, &p, sizeof(Prefs)) == 0 ? espn::AppSet::SAME : espn::AppSet::CHANGED;
}

void more_clean(MorePrefs &p) {
  for (auto &t : p.tails) {
    t[kTailMax] = '\0';
    char ok[kTailMax + 1];
    if (t[0] != '\0' && !clean_tail(t, ok))
      t[0] = '\0';
  }
  if (p.card_s < kViewSecMin || p.card_s > kViewSecMax)
    p.card_s = kViewSec;
  if (p.list_s != 0 && (p.list_s < kViewSecMin || p.list_s > kViewSecMax))
    p.list_s = kViewSec;
  if (p.track_s < kViewSecMin || p.track_s > kViewSecMax)
    p.track_s = kViewSec;
  if (p.qr_s != 0 && (p.qr_s < kViewSecMin || p.qr_s > kViewSecMax))
    p.qr_s = kViewSec;
  if (p.wx_s != 0 && (p.wx_s < kViewSecMin || p.wx_s > kViewSecMax))
    p.wx_s = 0;
}

espn::AppSet more_set(MorePrefs &p, const std::string &key, const std::string &value) {
  const MorePrefs was = p;
  if (key == "flytails") {
    // The whole list; one bad tail keeps the old list
    char next[kTails][kTailMax + 1]{};
    size_t n = 0;
    for (size_t at = 0; value != "none" && at < value.size();) {
      const size_t end = std::min(value.find(',', at), value.size());
      char t[kTailMax + 1]{};
      if (!clean_tail(value.substr(at, end - at), t))
        return espn::AppSet::REFUSED;
      bool dup = false;
      for (size_t i = 0; i < n; i++)
        dup = dup || same_tail(next[i], t);
      if (!dup) {
        if (n >= kTails)
          return espn::AppSet::REFUSED;
        memcpy(next[n++], t, sizeof t);
      }
      at = end + 1;
    }
    memcpy(p.tails, next, sizeof next);
  } else {
    if (value.empty() || value.size() > 3)
      return espn::AppSet::REFUSED;
    int v = 0;
    for (char c : value) {
      if (c < '0' || c > '9')
        return espn::AppSet::REFUSED;
      v = v * 10 + (c - '0');
    }
    const bool off = v == 0 && (key == "flylistsec" || key == "flyqrsec" || key == "flywxsec");
    if (!off && (v < kViewSecMin || v > kViewSecMax))
      return espn::AppSet::REFUSED;
    if (key == "flycardsec")
      p.card_s = (uint8_t) v;
    else if (key == "flylistsec")
      p.list_s = (uint8_t) v;
    else if (key == "flytracksec")
      p.track_s = (uint8_t) v;
    else if (key == "flyqrsec")
      p.qr_s = (uint8_t) v;
    else if (key == "flywxsec")
      p.wx_s = (uint8_t) v;
    else
      return espn::AppSet::REFUSED;
  }
  return memcmp(&was, &p, sizeof(MorePrefs)) == 0 ? espn::AppSet::SAME : espn::AppSet::CHANGED;
}

espn::AppSet follow_set(FollowPrefs &p, const std::string &key, const std::string &value) {
  const FollowPrefs was = p;
  if (key == "flyfollow") {
    FollowPerson next[kFollows];
    if (!follow_people(value, next))
      return espn::AppSet::REFUSED;
    memcpy((void *) p.people, (const void *) next, sizeof next);
  } else if (key == "flyfolspeed") {
    static const char *const kKeys[] = {"auto", "mph", "kt", "kmh"};
    size_t k = 0;
    while (k < 4 && value != kKeys[k])
      k++;
    if (k == 4)
      return espn::AppSet::REFUSED;
    p.speed = (uint8_t) k;
  } else {
    if (value.empty() || value.size() > 3)
      return espn::AppSet::REFUSED;
    int v = 0;
    for (char c : value) {
      if (c < '0' || c > '9')
        return espn::AppSet::REFUSED;
      v = v * 10 + (c - '0');
    }
    if (key == "flyfolstart" && v <= 24)
      p.start_h = (uint8_t) v;
    else if (key == "flyfolkeep" && v <= 240)
      p.keep_min = (uint8_t) v;
    else if (key == "flyfolstay" && v <= 1)
      p.stay = (uint8_t) v;
    else if (key == "flyfolsec" && v >= kViewSecMin && v <= kViewSecMax)
      p.view_s = (uint8_t) v;
    else
      return espn::AppSet::REFUSED;
  }
  return memcmp((const void *) &was, (const void *) &p, sizeof(FollowPrefs)) == 0 ? espn::AppSet::SAME
                                                                                 : espn::AppSet::CHANGED;
}

void prefs_state(const Prefs &p, const Units &u, JsonObject out) {
  out["home"] = coord_text(p.lat_e4, p.lon_e4);
  out["place"] = (const char *) p.place;
  out["radius"] = (uint16_t) p.radius;  // a copy: Prefs is packed
  out["radius_unit"] = dist_unit_key((DistUnit) p.radius_unit);
  out["receiver"] = (const char *) p.receiver;
  out["units"] = u.dist == DistUnit::MILES ? "imperial" : "metric";
}

bool radar_room(int w, int h) { return (w == 256 && h == 64) || (w == 128 && h == 128); }

void radar_map(const Nearby &n, uint8_t card, const Prefs &p, uint16_t wide, int x, int y, espn::AppMap &m) {
  m = espn::AppMap();
  m.x = (int16_t) x;
  m.y = (int16_t) y;
  m.w = kRadarW;
  m.h = kRadarH;
  m.lat_e4 = p.lat_e4;
  m.lon_e4 = p.lon_e4;
  m.roads = 1;
  m.radar = 1;
  m.ring = kRadarRing;
  const uint16_t reach = wide > p.radius ? wide : p.radius;
  m.inner = p.radius % 2 == 0 ? kRadarRing / 2 : 0;
  if (reach != p.radius) {
    // The owner's distance inside, labeled when it shows
    m.wide = 1;
    m.inner = (uint8_t) (kRadarRing * p.radius / reach);
    if (m.inner < 3)
      m.inner = 0;
    else
      snprintf(m.inner_text, sizeof m.inner_text, "%u", p.radius > 999 ? 999u : (unsigned) p.radius);
  }
  const float r_nm = to_nm(reach, (DistUnit) p.radius_unit);
  m.scale_q16 = (int32_t) lroundf(espn::map_scale_ring(p.lat_e4, kRadarRing, r_nm * 1852.0f) * 65536.0f);
  snprintf(m.ring_text, sizeof m.ring_text, "%u%s", reach > 999 ? 999u : (unsigned) reach,
           p.radius_unit == (uint8_t) DistUnit::KM ? "KM" : p.radius_unit == (uint8_t) DistUnit::NM ? "NM" : "MI");
  const espn::MapProj pr = espn::map_proj(m.lat_e4, m.lon_e4, m.scale_q16 / 65536.0f, m.w, m.h);
  if (card >= n.n)
    card = 0;
  for (uint8_t i = 0; i < n.n && m.n_blips < espn::kAppBlips; i++) {
    const Plane &pl = n.planes[i];
    int bx, by;
    if (pl.tier == Tier::NOPOS || pl.dist_nm < 0 || pl.dist_nm > r_nm || !espn::map_xy(pr, pl.lat, pl.lon, bx, by))
      continue;
    // Mercator may push it past the ring: back onto it
    const float dx = bx - pr.ox, dy = by - pr.oy, d = sqrtf(dx * dx + dy * dy);
    if (d > kRadarRing) {
      bx = pr.ox + (int) lroundf(dx * kRadarRing / d);
      by = pr.oy + (int) lroundf(dy * kRadarRing / d);
    }
    espn::AppBlip &b = m.blips[m.n_blips];
    b.x = (int16_t) bx;
    b.y = (int16_t) by;
    const bool ground = pl.tier == Tier::GROUND;
    b.ink = pl.emergency ? espn::kBlipAlert : i == card ? espn::kBlipCard : ground ? espn::kBlipGround : espn::kBlipPlane;
    b.flags = (uint8_t) ((i == card ? espn::kBlipIsCard : 0) | (ground ? espn::kBlipOnGround : 0));
    if (!ground && pl.track >= 0) {
      b.track = (int16_t) lroundf(pl.track);
      b.flags |= espn::kBlipTrack;
    }
    b.number = list_number(n, card, i, kRadarRows);
    // The nearest drawn: its callsign, else registration
    const char *name = pl.callsign[0] != '\0' ? pl.callsign : pl.reg;
    if (m.tag_of < 0 && name[0] != '\0') {
      size_t k = 0;
      for (const char *c = name; *c != '\0' && k + 1 < sizeof m.tag; c++)
        if (*c != ' ' && espn::font3x5_has(*c))
          m.tag[k++] = (char) (*c >= 'a' && *c <= 'z' ? *c - 32 : *c);
      if (k > 0)
        m.tag_of = (int8_t) m.n_blips;
      else
        m.tag[0] = '\0';
    }
    m.n_blips++;
  }
}

espn::AppSet link_set(LinkPrefs &p, const std::string &key, const std::string &value) {
  const LinkPrefs was = p;
  if (key == "flylink") {
    if (value.empty() || value == "none")
      memset(p.id, 0, sizeof p.id);
    else if (!clean_link(value, p.id))
      return espn::AppSet::REFUSED;
  } else if (key == "flylinkname") {
    LinkPrefs next = p;
    memset(next.name, 0, sizeof next.name);
    memcpy(next.name, value.data(), std::min(value.size(), sizeof next.name - 1));
    link_clean(next);
    if (value != next.name)
      return espn::AppSet::REFUSED;
    p = next;
  } else {
    return espn::AppSet::REFUSED;
  }
  return memcmp((const void *) &was, (const void *) &p, sizeof(LinkPrefs)) == 0 ? espn::AppSet::SAME
                                                                               : espn::AppSet::CHANGED;
}

// ---- The display ---------------------------------------------------------------

const char *const *FlightsApp::hosts() const { return kHosts; }

void FlightsApp::setup() {
  set_json_allocator(espn::json_allocator());
  prefs_clean(this->prefs_);
  more_clean(this->more_);
  follow_clean(this->follow_);
  link_clean(this->link_);
  this->now_ = this->follow_;
}

espn::AppSet FlightsApp::set(const std::string &key, const std::string &value) {
  if (key == "flyfolsample") {
    if (value != "0" && value != "1")
      return espn::AppSet::REFUSED;
    this->sample_ = value == "1";
    this->sample_s_ = 0;
    this->read_ = Read::NONE;
    return espn::AppSet::CHANGED;
  }
  if (key.compare(0, 6, "flyfol") == 0) {
    const espn::AppSet r = follow_set(this->follow_, key, value);
    if (r != espn::AppSet::CHANGED)
      return r;
    this->merge_(this->last_req_s_);
    this->view_ = 0;
    this->screen_s_ = 0;
    this->read_ = Read::NONE;
    return r;
  }
  if (key == "flylinkread") {
    if (value != "1" || this->link_.id[0] == '\0')
      return espn::AppSet::REFUSED;
    this->link_wait_.clear();
    this->link_last_ms_ = 0;
    this->read_ = Read::NONE;
    return espn::AppSet::CHANGED;
  }
  if (key == "flylink" || key == "flylinkname") {
    const espn::AppSet r = link_set(this->link_, key, value);
    if (r != espn::AppSet::CHANGED)
      return r;
    // Another calendar, or none: its flights go
    this->linked_ = LinkList();
    this->link_wait_.clear();
    this->link_last_ms_ = 0;
    this->link_s_ = 0;
    this->link_fails_ = 0;
    this->merge_(this->last_req_s_);
    this->view_ = 0;
    this->screen_s_ = 0;
    this->read_ = Read::NONE;
    return r;
  }
  if (key == "flytails" || key == "flycardsec" || key == "flylistsec" || key == "flytracksec" ||
      key == "flyqrsec" || key == "flywxsec") {
    const espn::AppSet r = more_set(this->more_, key, value);
    if (r != espn::AppSet::CHANGED)
      return r;
    if (key == "flytails") {
      this->track_ = Tracked();
      for (int64_t &s : this->track_s_)
        s = 0;
      this->track_last_ms_ = 0;
    }
    this->view_ = 0;
    this->screen_s_ = 0;
    this->read_ = Read::NONE;
    return r;
  }
  const Prefs was = this->prefs_;
  const espn::AppSet r = prefs_set(this->prefs_, key, value);
  if (r != espn::AppSet::CHANGED)
    return r;
  const Prefs &now = this->prefs_;
  const bool moved = was.lat_e4 != now.lat_e4 || was.lon_e4 != now.lon_e4 || was.radius != now.radius ||
                     was.radius_unit != now.radius_unit || strcmp(was.receiver, now.receiver) != 0;
  if (moved) {
    // A new spot: drop the old planes, read now.
    this->near_ = Nearby();
    this->got_s_ = 0;
    this->fails_ = 0;
    this->card_hex_[0] = '\0';
    this->wide_ = this->shown_wide_ = this->empty_at_ = 0;
    this->wx_ = AirportWx();
    this->wx_last_ms_ = 0;
    this->wx_reach_ = 1;
    this->widen_s_ = 0;
    this->track_last_ms_ = 0;  // distances from the new home
    for (size_t i = 0; i < kSources; i++)
      this->feed_.read_once[i] = false;
    // A new receiver isn't held to the old one's waits.
    if (strcmp(was.receiver, now.receiver) != 0)
      this->feed_.wait[(size_t) Source::LOCAL].clear();
  }
  this->read_ = Read::NONE;  // the framework drops a read in flight
  return r;
}

void FlightsApp::merge_(int64_t now) {
  // The same flight keeps what was heard of it
  const FollowPrefs was = this->now_;
  FollowLive old[kFollows];
  uint32_t old_ms[kFollows];
  for (size_t i = 0; i < kFollows; i++) {
    old[i] = this->live_[i];
    old_ms[i] = this->live_ms_[i];
    for (uint8_t k = 0; k < this->linked_.n; k++)
      if (was.people[i].callsign[0] != '\0' && was.people[i].dep != 0 && same_leg(this->linked_.f[k].p, was.people[i]) &&
          follow_over(was.people[i], old[i], this->follow_, now))
        this->linked_.f[k].done = true;
  }
  this->now_ = this->follow_;
  follow_merge(this->follow_, this->linked_, this->now_.people);
  bool used[kFollows]{};
  for (size_t i = 0; i < kFollows; i++) {
    const FollowPerson &p = this->now_.people[i];
    this->live_[i] = FollowLive();
    this->live_ms_[i] = 0;
    for (size_t k = 0; k < kFollows && p.callsign[0] != '\0'; k++) {
      if (used[k] || !same_leg(was.people[k], p) || (was.people[k].dep == 0) != (p.dep == 0))
        continue;
      this->live_[i] = old[k];
      this->live_ms_[i] = old_ms[k];
      used[k] = true;
      break;
    }
  }
}

bool FlightsApp::leg_waits_(size_t i, int64_t now) const {
  const FollowPerson &p = this->now_.people[i];
  for (size_t k = 0; k < kFollows; k++) {
    const FollowPerson &q = this->now_.people[k];
    if (k != i && q.dep != 0 && q.dep < p.dep && strcmp(p.callsign, q.callsign) == 0 && follow_landed(this->live_[k], now) == 0 &&
        this->followed_(k, now) != FollowState::NONE)
      return true;
  }
  return false;
}

void FlightsApp::state(JsonObject out, int64_t now) const {
  prefs_state(this->prefs_, this->units_(), out);
  out["cardsec"] = (uint8_t) this->more_.card_s;
  out["listsec"] = (uint8_t) this->more_.list_s;
  out["tracksec"] = (uint8_t) this->more_.track_s;
  out["qrsec"] = (uint8_t) this->more_.qr_s;
  out["wxsec"] = (uint8_t) this->more_.wx_s;
  JsonArray tails = out["tails"].to<JsonArray>();
  for (size_t i = 0; i < kTails; i++) {
    if (this->more_.tails[i][0] == '\0')
      continue;
    JsonObject t = tails.add<JsonObject>();
    t["reg"] = (const char *) this->more_.tails[i];
    t["live"] = this->tracked_live_(i, now);
    if (this->track_s_[i] != 0 && now >= this->track_s_[i])
      t["ago"] = (uint32_t) (now - this->track_s_[i]);
  }
  JsonObject fol = out["follow"].to<JsonObject>();
  fol["start"] = (uint8_t) this->follow_.start_h;
  fol["keep"] = (uint8_t) this->follow_.keep_min;
  fol["stay"] = this->follow_.stay != 0;
  fol["sec"] = (uint8_t) this->follow_.view_s;
  static const char *const kSpeeds[] = {"auto", "mph", "kt", "kmh"};
  fol["speed"] = kSpeeds[this->follow_.speed & 3];
  fol["sample"] = this->sample_;
  JsonArray people = fol["people"].to<JsonArray>();
  for (size_t i = 0; i < kFollows; i++) {
    const FollowPerson &p = this->follow_.people[i];
    if (p.callsign[0] == '\0')
      continue;
    JsonObject o = people.add<JsonObject>();
    o["name"] = (const char *) p.name;
    o["flight"] = flight_number(p.callsign);
    o["dep"] = (int64_t) p.dep;
    o["arr"] = (int64_t) p.arr;
    o["state"] = follow_key(this->followed_(i, now));
  }
  // Never the script's id: it opens the calendar's flights
  JsonObject link = fol["link"].to<JsonObject>();
  link["on"] = this->link_.id[0] != '\0';
  link["name"] = (const char *) this->link_.name;
  if (this->link_.id[0] != '\0') {
    link["status"] = this->link_fails_ >= 2 || (this->link_fails_ > 0 && this->link_s_ == 0) ? "failing"
                     : this->link_s_ == 0                                                     ? "waiting"
                     : this->linked_.no_calendar                                              ? "no_calendar"
                                                                                              : "ok";
    if (this->link_s_ != 0 && now >= this->link_s_)
      link["ago"] = (uint32_t) (now - this->link_s_);
    link["unread"] = this->linked_.unread;
    JsonArray list = link["flights"].to<JsonArray>();
    for (uint8_t k = 0; k < this->linked_.n; k++) {
      const Linked &f = this->linked_.f[k];
      if (f.done)
        continue;
      JsonObject o = list.add<JsonObject>();
      o["name"] = (const char *) f.p.name;
      o["flight"] = flight_number(f.p.callsign);
      o["dep"] = (int64_t) f.p.dep;
      o["arr"] = (int64_t) f.p.arr;
      FollowState st = FollowState::NONE;
      for (size_t i = 0; i < kFollows; i++)
        if (same_leg(this->now_.people[i], f.p))
          st = this->followed_(i, now);
      o["state"] = follow_key(st);
    }
  }
  const bool failing = this->fails_ >= kNoDataFails;
  const Home home = prefs_home(this->prefs_);
  if (!home.valid()) {
    out["status"] = "no_home";
    return;
  }
  // Flightradar24 can't cover this box.
  if (box_wraps(home))
    out["fr24"] = "skip";
  if (this->got_s_ == 0) {
    out["status"] = failing ? "failing" : "waiting";
    return;
  }
  // Not read lately: off screen, or failing.
  const bool old = now != 0 && now - this->got_s_ > kOldS;
  out["status"] = failing ? "failing" : old ? "old" : this->shown_wide_ != 0 ? "wide" : "ok";
  // How far it looked: planes past the owner's, or none
  if (this->shown_wide_ != 0)
    out["wide"] = this->shown_wide_;
  else if (this->near_.n == 0 && this->empty_at_ > this->prefs_.radius)
    out["wide"] = this->empty_at_;
  out["source"] = source_key(this->got_src_);
  const Nearby &n = this->near_;
  out["planes"] = n.tier == Tier::AIR ? n.air : n.tier == Tier::GROUND ? n.ground : n.n;
  if (n.n == 0)
    return;
  // The card's plane: the device page finds its photo
  const Plane &p = n.planes[this->card_ < n.n ? this->card_ : 0];
  out["nearest"] = plane_label(p);
  if (hex_usable(p))
    out["nearest_hex"] = p.hex;
  if (p.reg[0] != '\0')
    out["nearest_reg"] = p.reg;
}

bool FlightsApp::home(int32_t &lat_e4, int32_t &lon_e4, std::string *place) const {
  if (this->prefs_.lat_e4 == kNoCoord || this->prefs_.lon_e4 == kNoCoord)
    return false;
  lat_e4 = this->prefs_.lat_e4;
  lon_e4 = this->prefs_.lon_e4;
  if (place != nullptr)
    *place = this->prefs_.place;
  return true;
}

bool FlightsApp::lit(int64_t now) const {
  if (this->any_tracked_(now) || this->sample_)
    return true;
  for (size_t i = 0; i < kFollows; i++)
    if (this->followed_(i, now) != FollowState::NONE)
      return true;
  return prefs_home(this->prefs_).valid() && this->got_s_ != 0 && now - this->got_s_ <= kOldS && this->near_.n > 0;
}

bool FlightsApp::has_tails_() const {
  for (const auto &t : this->more_.tails)
    if (t[0] != '\0')
      return true;
  return false;
}

bool FlightsApp::any_tracked_(int64_t now) const {
  for (size_t i = 0; i < kTails; i++)
    if (this->tracked_live_(i, now))
      return true;
  return false;
}

int FlightsApp::flying_(int64_t now) const {
  int n = 0;
  for (size_t i = 0; i < kFollows; i++)
    n += follow_flying(this->followed_(i, now));
  return n;
}

RouteAsk FlightsApp::asks_(int64_t now) const {
  Nearby all;
  for (size_t i = 0; i < kFollows; i++)
    if (this->live_[i].heard != 0 && this->live_[i].from.code[0] == '\0' && follow_flying(this->followed_(i, now)))
      all.planes[all.n++] = this->live_[i].plane;
  for (uint8_t i = 0; i < this->near_.n && all.n < kNear; i++)
    all.planes[all.n++] = this->near_.planes[i];
  return route_asks(all, this->routes_, (uint32_t) now);
}

std::string FlightsApp::early_ask_(int64_t now) const {
  for (size_t i = 0; i < kFollows; i++) {
    const FollowPerson &p = this->now_.people[i];
    if (this->live_[i].from.code[0] != '\0' || this->followed_(i, now) != FollowState::BEFORE)
      continue;
    // A partner's route counts only against the calendar's
    FollowCode codes[kFollowCodes];
    const size_t n = p.from[0] != '\0' ? follow_codes(p, codes) : (follow_codes(p, codes), 1);
    for (size_t k = 0; k < n; k++)
      if (this->routes_.wants(codes[k].callsign, (uint32_t) now))
        return codes[k].callsign;
  }
  return std::string();
}

bool FlightsApp::code_ok_(const FollowPerson &p, const FollowCode &c, int64_t now) const {
  if (!c.shared)
    return true;
  const Route *r = this->routes_.find(c.callsign, (uint32_t) now);
  return r != nullptr && route_fits(p, *r);
}

void FlightsApp::follow_routes_(int64_t now) {
  for (size_t i = 0; i < kFollows; i++) {
    const FollowPerson &p = this->now_.people[i];
    if (p.callsign[0] == '\0')
      continue;
    FollowCode codes[kFollowCodes];
    const size_t n = follow_codes(p, codes);
    for (size_t k = 0; k < n; k++) {
      // Heard: that callsign's. Not yet: its own, or one that fits
      if (this->live_[i].flies[0] != '\0' ? strcmp(codes[k].callsign, this->live_[i].flies) != 0 : k > 0 && p.from[0] == '\0')
        continue;
      const Route *r = this->routes_.find(codes[k].callsign, (uint32_t) now);
      if (r != nullptr)
        follow_route(p, this->live_[i], *r);
    }
  }
}

bool FlightsApp::qr_ready_() const {
  const std::string ip = espn::app_env().page_ip != nullptr ? espn::app_env().page_ip() : std::string();
  if (ip == this->qr_ip_)
    return this->qr_ok_;
  this->qr_ip_ = ip;
  using esphome::gameday::kCodeBufLen;
  using esphome::gameday::kCodeSize;
  uint8_t qr[kCodeBufLen], tmp[kCodeBufLen];
  this->qr_ok_ = esphome::gameday::connect_qr(ip, qr, tmp);
  if (!this->qr_ok_)
    return false;
  // A new address needs a new pointer: pictures are compared by it
  this->qr_at_ ^= 1;
  uint8_t *bits = this->qr_bits_[this->qr_at_];
  memset(bits, 0, sizeof this->qr_bits_[0]);
  for (int i = 0; i < kCodeSize * kCodeSize; i++)
    if (qrcodegen_getModule(qr, i % kCodeSize, i / kCodeSize))
      bits[i / 4] |= (uint8_t) (1u << (2 * (i % 4)));
  return true;
}

void FlightsApp::qr_frame_(espn::AppFrame &out) const {
  using esphome::gameday::kCodeQuiet;
  using esphome::gameday::kCodeSize;
  // Dark on light with its full margin, two LEDs a module
  const int side = 2 * (kCodeSize + 2 * kCodeQuiet), at = (64 - side) / 2;
  out.fills.push_back(espn::AppFill{(int16_t) at, (int16_t) at, (int16_t) side, (int16_t) side, 0xFFFFFF});
  espn::AppArt a;
  a.x = a.y = (int16_t) (at + 2 * kCodeQuiet);
  a.w = a.h = (uint8_t) kCodeSize;
  a.bits = this->qr_bits_[this->qr_at_];
  a.scale = 2;
  out.art.push_back(a);
  auto line = [&out](int y, uint32_t color, const std::string &text) {
    espn::AppText t;
    t.x = 65;
    t.y = (int16_t) y;
    t.w = 62;
    t.font = esphome::gameday::BoardFont::S8;
    t.align = espn::AppAlign::CENTER;
    t.color = color;
    t.text = text;
    out.texts.push_back(std::move(t));
  };
  line(8, kColValue, "Settings");
  line(20, kColDim, "Scan or open");
  // 12 characters fit: a longer address breaks at its middle dot
  const std::string &ip = this->qr_ip_;
  if (ip.size() <= 12) {
    line(34, kColDist, ip);
    line(48, kColDim, "same Wi-Fi");
  } else {
    const size_t dot = ip.find('.', ip.find('.') + 1) + 1;
    line(32, kColDist, ip.substr(0, dot));
    line(40, kColDist, ip.substr(dot));
    line(52, kColDim, "same Wi-Fi");
  }
}

int FlightsApp::view_at_(int64_t now, bool card, bool list, bool qr, bool follow, bool wx) const {
  const int code = 2 + (int) kTails, who = code + 1, all = who + (int) kFollows, sky = all + 1,
            count = sky + 1;
  const int flying = follow ? this->flying_(now) : 0;
  // Followed in the air: the nearby planes wait
  const bool only = flying > 0 && this->follow_.stay != 0;
  bool shown = false;
  for (size_t i = 0; follow && i < kFollows; i++)
    shown = shown || this->followed_(i, now) != FollowState::NONE;
  // Its note only when no followed plane shows instead
  const bool first = card || (!this->any_tracked_(now) && !shown && !(wx && this->none_near_(now)));
  auto has = [&](int v) {
    if (v == sky)
      return wx && !only;
    if (v == all)
      return flying >= 2;
    if (v >= who)
      return follow && this->followed_((size_t) (v - who), now) != FollowState::NONE;
    if (only)
      return false;
    if (v < 2)
      return v == 0 ? first : list;
    if (v == code)
      return qr;
    // The nearest plane has the card already
    return this->tracked_live_((size_t) (v - 2), now) &&
           !(card && strcmp(this->track_.planes[v - 2].hex, this->card_hex_) == 0);
  };
  auto secs = [&](int v) {
    return (int64_t) (v == sky ? (this->more_.wx_s != 0 ? this->more_.wx_s : this->more_.card_s) : v >= who ? this->follow_.view_s : v == 0 ? this->more_.card_s : v == 1 ? this->more_.list_s : v == code ? this->more_.qr_s
                                                                                            : this->more_.track_s);
  };
  // The first planes after a note show right away
  if (card && !this->had_card_) {
    this->view_ = 0;
    this->screen_s_ = 0;
  }
  this->had_card_ = card;
  const bool fresh = this->screen_s_ == 0 || now < this->screen_s_;
  if (fresh)
    this->screen_s_ = now;
  if (!has(this->view_) || (!fresh && now - this->screen_s_ >= secs(this->view_))) {
    int next = this->view_;
    do
      next = (next + 1) % count;
    while (!has(next) && next != this->view_);
    this->view_ = has(next) ? next : 0;
    this->screen_s_ = now;
  }
  this->next_ms_ = (uint32_t) (secs(this->view_) - (now - this->screen_s_)) * 1000;
  return this->view_;
}

void FlightsApp::shown(bool on) {
  if (on) {
    this->view_ = 0;
    this->screen_s_ = 0;
  }
}

uint32_t FlightsApp::rnd_() {
  uint32_t x = this->seed_;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  return this->seed_ = x;
}

FlightsApp::Next FlightsApp::next_(int64_t now) const {
  Next n;
  const Home home = prefs_home(this->prefs_);
  const uint32_t now_ms = ms_of(now);
  // The tails need no home
  Next t;
  if (this->has_tails_()) {
    t.read = Read::TRACKED;
    t.source = feed_out(this->feed_, Source::ADSBFI, now_ms) ? Source::ADSBLOL : Source::ADSBFI;
    const size_t k = (size_t) t.source;
    auto rest = [now_ms](uint32_t last, uint32_t gap) { return now_ms - last >= gap ? 0u : gap - (now_ms - last); };
    t.in_ms = this->feed_.wait[k].left(now_ms);
    if (this->track_last_ms_ != 0)
      t.in_ms = std::max(t.in_ms, rest(this->track_last_ms_, kTrackPollMs));
    if (this->feed_.read_once[k])
      t.in_ms = std::max(t.in_ms, rest(this->feed_.last_ms[k], t.source == Source::ADSBLOL ? kLolMinMs : kFiSpacingMs));
  }
  // Each followed flight in turn
  for (size_t i = 0; i < kFollows; i++) {
    const uint32_t gap = follow_gap_s(this->now_.people[i], this->live_[i], now) * 1000;
    if (gap == 0 || this->leg_waits_(i, now))
      continue;
    Next f;
    f.read = Read::FOLLOWED;
    f.who = (uint8_t) i;
    f.source = feed_out(this->feed_, Source::ADSBFI, now_ms) ? Source::ADSBLOL : Source::ADSBFI;
    const size_t k = (size_t) f.source;
    auto rest = [now_ms](uint32_t last, uint32_t wait) {
      return last == 0 || now_ms - last >= wait ? 0u : wait - (now_ms - last);
    };
    f.in_ms = std::max(this->feed_.wait[k].left(now_ms), rest(this->live_ms_[i], gap));
    f.in_ms = std::max(f.in_ms, std::max(rest(this->follow_last_ms_, kFiSpacingMs), rest(this->track_last_ms_, kFiSpacingMs)));
    if (this->feed_.read_once[k])
      f.in_ms = std::max(f.in_ms, rest(this->feed_.last_ms[k], f.source == Source::ADSBLOL ? kLolMinMs : kFiSpacingMs));
    if (f.in_ms < n.in_ms)
      n = f;
  }
  // The tails yield to a followed flight read just now
  if (t.read != Read::NONE && this->follow_last_ms_ != 0 && now_ms - this->follow_last_ms_ < kFiSpacingMs)
    t.in_ms = std::max(t.in_ms, kFiSpacingMs - (now_ms - this->follow_last_ms_));
  if (t.in_ms < n.in_ms)
    n = t;
  if (home.valid())
    this->near_next_(now_ms, home, n);
  if (n.in_ms == 0)
    return n;
  auto after = [now_ms](const espn::HostWait &w, uint32_t last, uint32_t gap) {
    const uint32_t since = now_ms - last, due = last == 0 || since >= gap ? 0 : gap - since;
    return std::max(due, w.left(now_ms));
  };
  if (home.valid() && this->weather_on_(now)) {
    const uint32_t due = after(this->wx_wait_, this->wx_last_ms_, kWxGapMs);
    if (due < n.in_ms) {
      n.read = Read::WEATHER;
      n.in_ms = due;
    }
    if (due == 0)
      return n;
  }
  if (this->link_.id[0] != '\0') {
    const uint32_t due = after(this->link_wait_, this->link_last_ms_, kLinkGapMs);
    if (due < n.in_ms) {
      n.read = Read::LINK;
      n.in_ms = due;
    }
    if (due == 0)
      return n;
  }
  // Routes for planes whose source has none.
  const RouteAsk ask = this->asks_(now);
  if (ask.n > 0 && !this->im_wait_.waiting(now_ms)) {
    const uint32_t due = after(this->im_wait_, this->im_last_ms_, kRoutesetGapMs);
    if (due < n.in_ms) {
      n.read = Read::ROUTESET;
      n.in_ms = due;
    }
  } else if (ask.n > 0 || !this->early_ask_(now).empty()) {
    const uint32_t due = after(this->db_wait_, this->db_last_ms_, kAdsbdbGapMs);
    if (due < n.in_ms) {
      n.read = Read::ADSBDB;
      n.in_ms = due;
    }
  }
  return n;
}

// The planes near home, when due sooner than n.
void FlightsApp::near_next_(uint32_t now_ms, const Home &home, Next &best) const {
  Next n;
  const FeedPick pick = feed_pick(this->feed_, this->prefs_.receiver[0] != '\0', now_ms, !box_wraps(home));
  n.read = Read::POSITIONS;
  n.source = pick.source;
  n.in_ms = pick.in_ms;
  // Nothing out to the widest: read it less often
  if (this->capped_()) {
    const uint32_t since = now_ms - this->feed_.last_ms[(size_t) pick.source];
    n.in_ms = std::max(n.in_ms, since >= kCapPollMs ? 0 : kCapPollMs - since);
  }
  if (n.source == Source::ADSBFI && this->track_last_ms_ != 0 && now_ms - this->track_last_ms_ < kFiSpacingMs)
    n.in_ms = std::max(n.in_ms, kFiSpacingMs - (now_ms - this->track_last_ms_));
  if (n.source == Source::ADSBFI && this->follow_last_ms_ != 0 && now_ms - this->follow_last_ms_ < kFiSpacingMs)
    n.in_ms = std::max(n.in_ms, kFiSpacingMs - (now_ms - this->follow_last_ms_));
  if (n.in_ms <= best.in_ms)
    best = n;
}

uint32_t FlightsApp::poll_ms(int64_t now) const {
  const Next n = this->next_(now);
  if (n.read == Read::NONE)
    return 60 * 1000;
  // Due now: the panel's two clocks never line up
  if (n.in_ms == 0)
    return 0;
  const uint32_t since = this->last_req_s_ == 0 || now < this->last_req_s_ ? 0 : ms_of(now - this->last_req_s_);
  return since + std::min<uint32_t>(n.in_ms, 24u * 3600 * 1000);
}

void FlightsApp::link_failed_(bool refused, uint32_t now_ms) {
  this->link_wait_.fail(refused, this->retry_ms_, this->rnd_(), now_ms);
  this->link_last_ms_ = 0;
  if (this->link_fails_ < 255)
    this->link_fails_++;
}

void FlightsApp::lost_(uint32_t now_ms) {
  switch (this->read_) {
    case Read::TRACKED:
    case Read::FOLLOWED:
      feed_done(this->feed_, this->read_src_, -1, false, 0, this->rnd_(), now_ms);
      break;
    case Read::POSITIONS:
      feed_done(this->feed_, this->read_src_, -1, false, 0, this->rnd_(), now_ms);
      if (this->fails_ < 255)
        this->fails_++;
      break;
    case Read::ROUTESET:
      this->im_wait_.fail(false, 0, this->rnd_(), now_ms);
      break;
    case Read::WEATHER:
      this->wx_wait_.fail(false, 0, this->rnd_(), now_ms);
      this->wx_last_ms_ = 0;
      break;
    case Read::LINK:
      this->link_failed_(false, now_ms);
      break;
    case Read::ADSBDB:
      this->db_wait_.fail(false, 0, this->rnd_(), now_ms);
      break;
    default:
      break;
  }
  this->read_ = Read::NONE;
}

// The callsign to look for: the one heard, else each in turn.
void FlightsApp::pick_code_(size_t who, int64_t now) {
  const FollowPerson &p = this->now_.people[who];
  FollowLive &l = this->live_[who];
  FollowCode codes[kFollowCodes];
  const size_t n = follow_codes(p, codes);
  size_t k = l.tries % n;
  while (!this->code_ok_(p, codes[k], now))
    k = (k + 1) % n;
  l.tries = (uint8_t) k;
  memcpy(this->read_flight_, l.flies[0] != '\0' ? l.flies : codes[k].callsign, sizeof this->read_flight_);
}

bool FlightsApp::request(int64_t now, espn::AppRequest &out) {
  const uint32_t now_ms = ms_of(now);
  this->seed_ ^= now_ms;
  if (this->read_ != Read::NONE)
    this->lost_(now_ms);
  const Next n = this->next_(now);
  if (n.read == Read::NONE || n.in_ms != 0)
    return false;
  out = espn::AppRequest();
  this->read_home_ = prefs_home(this->prefs_);
  this->read_wide_ = n.read == Read::POSITIONS ? this->wide_ : 0;
  if (this->read_wide_ != 0) {
    this->read_home_.own_nm = this->read_home_.radius_nm;
    this->read_home_.radius_nm = to_nm(this->read_wide_, (DistUnit) this->prefs_.radius_unit);
  }
  // The free services ask who's calling
  auto named = [&out]() { espn::app_header(out, "User-Agent", caller_agent(espn::app_env().version)); };
  switch (n.read) {
    case Read::FOLLOWED:
      this->read_who_ = n.who;
      this->pick_code_(n.who, now);
      out.url = follow_url(n.source, this->read_flight_);
      named();
      this->follow_last_ms_ = this->live_ms_[n.who] = now_ms != 0 ? now_ms : 1;
      if (n.source == Source::ADSBLOL)
        feed_started(this->feed_, n.source, now_ms);
      break;
    case Read::TRACKED:
      memcpy(this->read_tails_, this->more_.tails, sizeof this->read_tails_);
      out.url = tails_url(n.source, this->read_tails_);
      named();
      this->track_last_ms_ = now_ms != 0 ? now_ms : 1;
      if (n.source == Source::ADSBLOL)
        feed_started(this->feed_, n.source, now_ms);
      break;
    case Read::POSITIONS:
      switch (n.source) {
        case Source::LOCAL:
          out.url = local_url(this->prefs_.receiver, this->read_home_);
          break;
        case Source::ADSBFI:
          out.url = adsbfi_url(this->read_home_);
          named();
          break;
        case Source::ADSBLOL:
          out.url = adsblol_url(this->read_home_);
          named();
          break;
        default:
          out.url = fr24_url(this->read_home_);
          break;
      }
      feed_started(this->feed_, n.source, now_ms);
      break;
    case Read::WEATHER:
      out.url = wx_url(this->read_home_, this->wx_reach_);
      named();
      this->wx_last_ms_ = now_ms == 0 ? 1 : now_ms;
      break;
    case Read::LINK:
      memcpy(this->read_name_, this->link_.name, sizeof this->read_name_);
      out.url = link_url(this->link_);
      this->link_last_ms_ = now_ms | 1;
      break;
    case Read::ROUTESET:
      this->ask_ = this->asks_(now);
      out.url = kRoutesetUrl;
      out.body = routeset_body(this->ask_);
      espn::app_header(out, "Content-Type", "application/json");
      named();
      this->im_last_ms_ = now_ms | 1;
      this->pending_routes_ = this->routes_;
      break;
    default: {
      const RouteAsk ask = this->asks_(now);
      const std::string early = ask.n == 0 ? this->early_ask_(now) : std::string();
      copy_field(this->db_callsign_, sizeof(this->db_callsign_), early.empty() ? std::string(ask.callsign[0]) : early);
      out.url = adsbdb_url(this->db_callsign_);
      named();
      this->db_last_ms_ = now_ms | 1;
      this->pending_routes_ = this->routes_;
      break;
    }
  }
  this->read_ = n.read;
  this->read_src_ = n.source;
  this->status_ = -1;
  this->retry_ms_ = 0;
  this->last_req_s_ = now;
  return true;
}

bool FlightsApp::parse(espn::AppStream &in, int64_t now) {
  switch (this->read_) {
    case Read::POSITIONS:
      if (this->read_src_ == Source::FR24)
        return parse_fr24_from(in, this->read_home_, now, this->pending_);
      return parse_aircraft_from(in, this->read_home_, this->pending_);
    case Read::TRACKED:
      return parse_tracked_from(in, this->read_home_, this->read_tails_, this->pending_track_);
    case Read::FOLLOWED:
      return parse_followed_from(in, this->read_home_, this->read_flight_, this->pending_plane_, this->pending_found_);
    case Read::WEATHER:
      return parse_wx_from(in, this->read_home_, now, this->pending_wx_, this->pending_wx_found_);
    case Read::LINK:
      return parse_link_from(in, this->read_name_, this->pending_link_);
    case Read::ROUTESET:
      return parse_routeset_from(in, this->ask_, this->pending_routes_, (uint32_t) now);
    case Read::ADSBDB:
      return parse_adsbdb_from(in, this->db_callsign_, this->pending_routes_, (uint32_t) now);
    default:
      return false;
  }
}

void FlightsApp::apply(bool ok, int64_t now) {
  const uint32_t now_ms = ms_of(now);
  const bool refused = espn::is_throttle_status(this->status_);
  switch (this->read_) {
    case Read::FOLLOWED: {
      const bool heard = ok || this->status_ == 404;
      feed_done(this->feed_, this->read_src_, heard ? 200 : this->status_, heard, this->retry_ms_, this->rnd_(), now_ms);
      const FollowPerson &p = this->now_.people[this->read_who_];
      FollowLive &l = this->live_[this->read_who_];
      if (ok && this->pending_found_) {
        follow_heard(p, l, this->pending_plane_, now);
        memcpy(l.flies, this->read_flight_, sizeof l.flies);
      } else if (heard && l.flies[0] == '\0') {
        l.tries++;
      }
      break;
    }
    case Read::TRACKED:
      // A 404 is none of them flying
      feed_done(this->feed_, this->read_src_, ok || this->status_ == 404 ? 200 : this->status_, ok || this->status_ == 404,
                this->retry_ms_, this->rnd_(), now_ms);
      for (size_t i = 0; ok && i < kTails; i++) {
        if (!this->pending_track_.found[i])
          continue;
        this->track_.planes[i] = this->pending_track_.planes[i];
        this->track_s_[i] = now;
      }
      break;
    case Read::POSITIONS:
      feed_done(this->feed_, this->read_src_, ok ? 200 : this->status_, ok, this->retry_ms_, this->rnd_(), now_ms);
      if (ok) {
        this->widen_(now);
        this->got_s_ = now;
        this->got_src_ = this->read_src_;
        this->fails_ = 0;
        this->card_ = pick_card(this->near_, this->card_hex_);
        this->card_hex_[0] = '\0';
        if (this->near_.n > 0)
          memcpy(this->card_hex_, this->near_.planes[this->card_].hex, sizeof(this->card_hex_));
      } else if (this->fails_ < 255) {
        this->fails_++;
      }
      break;
    case Read::WEATHER:
      // A 204 is an empty box
      if (!ok && this->status_ != 204) {
        this->wx_wait_.fail(refused, this->retry_ms_, this->rnd_(), now_ms);
        this->wx_last_ms_ = 0;
        break;
      }
      this->wx_wait_.clear();
      if (ok && this->pending_wx_found_) {
        this->wx_ = this->pending_wx_;
      } else if (this->wx_reach_ < kWxReachMax) {
        this->wx_reach_++;
        this->wx_last_ms_ = 0;
      }
      break;
    case Read::LINK:
      if (!ok) {
        this->link_failed_(refused, now_ms);
        break;
      }
      this->link_wait_.clear();
      this->link_fails_ = 0;
      this->link_s_ = now;
      for (uint8_t k = 0; k < this->pending_link_.n; k++)
        for (uint8_t i = 0; i < this->linked_.n; i++)
          if (this->linked_.f[i].done && same_leg(this->linked_.f[i].p, this->pending_link_.f[k].p))
            this->pending_link_.f[k].done = true;
      this->linked_ = this->pending_link_;
      break;
    case Read::ROUTESET:
      if (ok) {
        this->routes_ = this->pending_routes_;
        this->im_wait_.clear();
      } else {
        this->im_wait_.fail(refused, this->retry_ms_, this->rnd_(), now_ms);
      }
      break;
    case Read::ADSBDB:
      if (ok) {
        this->routes_ = this->pending_routes_;
        this->db_wait_.clear();
      } else if (this->status_ == 404) {
        route_unknown(this->routes_, this->db_callsign_, (uint32_t) now);
        this->db_wait_.clear();
      } else {
        this->db_wait_.fail(refused, this->retry_ms_, this->rnd_(), now_ms);
      }
      break;
    default:
      break;
  }
  if (this->linked_.n > 0 || this->read_ == Read::LINK)
    this->merge_(now);
  this->follow_routes_(now);
  this->read_ = Read::NONE;
}

bool FlightsApp::capped_() const {
  return this->got_s_ != 0 && this->near_.n == 0 && this->empty_at_ != 0 &&
         next_step((DistUnit) this->prefs_.radius_unit, this->empty_at_) == 0;
}

void FlightsApp::widen_(int64_t now) {
  const DistUnit u = (DistUnit) this->prefs_.radius_unit;
  const uint16_t own = this->prefs_.radius, at = this->read_wide_ != 0 ? this->read_wide_ : own;
  const Nearby &got = this->pending_;
  // Planes inside the owner's distance show alone
  this->near_ = nearby_own(got);
  this->shown_wide_ = 0;
  this->empty_at_ = got.n == 0 ? at : 0;
  if (this->near_.n > 0) {
    if (this->wide_ != 0 && now - this->widen_s_ >= kWidenHoldS)
      this->wide_ = 0;
    return;
  }
  if (got.n == 0) {
    // None at all: one read at the widest
    this->near_ = got;
    if (at < radius_max(u)) {
      this->wide_ = radius_max(u);
      this->widen_s_ = now;
    }
    return;
  }
  // The smallest step that holds the nearest
  float d = -1;
  for (uint8_t i = 0; i < got.n; i++)
    if (got.planes[i].dist_nm >= 0 && (d < 0 || got.planes[i].dist_nm < d))
      d = got.planes[i].dist_nm;
  uint16_t step = at;
  for (uint16_t s = next_step(u, own); s != 0 && s < at; s = next_step(u, s))
    if (to_nm(s, u) >= d) {
      step = s;
      break;
    }
  Nearby in = got;
  in.own_nm = to_nm(step, u);
  this->near_ = nearby_own(in);
  this->near_.air = this->near_.ground = 0;
  for (uint8_t i = 0; i < this->near_.n; i++)
    (this->near_.planes[i].tier == Tier::GROUND ? this->near_.ground : this->near_.air)++;
  this->shown_wide_ = step;
  // Read a step past it: drifting planes stay found
  const uint16_t next = next_step(u, step);
  this->wide_ = next != 0 && next < at ? next : at;
  this->widen_s_ = now;
}

void FlightsApp::frame(int w, int h, int64_t now, espn::AppFrame &out) const {
  this->frame_(w, h, now, out);
  if (out.sky.w == 0)
    return;
  const int who = this->view_ - (3 + (int) kTails);
  if (!this->sample_ && who >= 0 && who < (int) kFollows) {
    // The sky where it is, else over where it starts
    const FollowLive &l = this->live_[who];
    const float lat = std::isfinite(l.plane.lat) ? l.plane.lat : l.from.lat,
                lon = std::isfinite(l.plane.lat) ? l.plane.lon : l.from.lon;
    const bool at = std::isfinite(lat) && std::isfinite(lon);
    espn::sky_fill(out.sky, l.plane.hex, at ? (int32_t) lroundf(lat * 10000) : this->prefs_.lat_e4,
                   at ? (int32_t) lroundf(lon * 10000) : this->prefs_.lon_e4, now);
    return;
  }
  if (!this->sample_ && this->view_ >= 2 && this->view_ < 2 + (int) kTails) {
    // The sky where that plane is
    const Plane &p = this->track_.planes[this->view_ - 2];
    espn::sky_fill(out.sky, p.hex, (int32_t) lroundf(p.lat * 10000), (int32_t) lroundf(p.lon * 10000), now);
    return;
  }
  espn::sky_fill(out.sky, this->card_hex_, this->prefs_.lat_e4, this->prefs_.lon_e4, now);
}

void FlightsApp::put_follow_(const FollowFrame &ff, espn::AppFrame &out) const {
  put_text(out, ff.f);
  if (ff.bar_w > 0) {
    out.fills.push_back(espn::AppFill{ff.bar_x, (int16_t) kFollowBarY, ff.bar_w, 1, kColBar});
    if (ff.bar_on > 0)
      out.fills.push_back(espn::AppFill{(int16_t) (ff.bar_x + (ff.bar_left ? ff.bar_w - ff.bar_on : 0)),
                                        (int16_t) kFollowBarY, ff.bar_on, 1, ff.bar_color});
  }
  if (ff.arrow >= 0) {
    espn::AppArt a;
    a.x = kArrowX;
    a.y = kArrowY;
    a.w = a.h = kArrowPx;
    a.bits = follow_arrow(ff.arrow);
    a.ink[0] = ff.arrow_color;
    out.art.push_back(a);
  }
}

void FlightsApp::frame_(int w, int h, int64_t now, espn::AppFrame &out) const {
  FrameOpts o;
  o.w = w;
  o.h = h;
  o.units = this->units_();
  // 128x64 has no scrolling row: the card and list use it
  o.detail = w == 128 && h == 64;
  o.ticker = !o.detail;
  if (this->sample_ && o.detail) {
    if (this->sample_s_ == 0 || now < this->sample_s_)
      this->sample_s_ = now;
    if (now - this->sample_s_ >= kSampleS * kFollowSamples * kSampleRounds)
      this->sample_ = false;
  }
  if (this->sample_ && o.detail) {
    const int step = (int) ((now - this->sample_s_) / kSampleS) % kFollowSamples;
    this->next_ms_ = (uint32_t) (kSampleS - (now - this->sample_s_) % kSampleS) * 1000;
    this->put_follow_(follow_sample(step, follow_units(this->follow_, o.units), now), out);
    return;
  }
  const Home home = prefs_home(this->prefs_);
  const bool radar = radar_room(w, h);
  const bool card = home.valid() && this->got_s_ != 0 && now - this->got_s_ <= kOldS && this->near_.n > 0;
  // Card and list take turns, or radar and list; then the tracked
  const int view = this->view_at_(now, card, card && this->more_.list_s != 0 && (w < 192 || radar),
                                  o.detail && this->more_.qr_s != 0 && this->qr_ready_(), o.detail,
                                  o.detail && home.valid() && this->weather_on_(now) && this->wx_.ok(now));
  if (view == 4 + (int) kTails + (int) kFollows) {
    put_text(out, wx_frame(this->wx_, this->units_(), this->none_near_(now)));
    return;
  }
  const int who = view - (3 + (int) kTails);
  if (who >= 0) {
    const Units u = follow_units(this->follow_, o.units);
    if (who == (int) kFollows)
      put_text(out, follow_list(this->now_, this->live_, u, now));
    else
      this->put_follow_(follow_card(this->now_.people[who], this->live_[who], this->followed_((size_t) who, now), u, now),
                        out);
    return;
  }
  if (view == 2 + (int) kTails) {
    this->qr_frame_(out);
    return;
  }
  if (view >= 2) {
    Nearby one;
    one.planes[0] = this->track_.planes[view - 2];
    one.tier = one.planes[0].tier;
    one.n = 1;
    o.tracked = true;
    put_text(out, flight_frame(one, &this->routes_, o, (uint32_t) now));
    return;
  }
  if (!home.valid()) {
    put_text(out, note_frame(Note::NO_HOME, o, home.radius_nm));
    return;
  }
  if (this->got_s_ == 0 || now - this->got_s_ > kOldS) {
    put_text(out, note_frame(this->fails_ >= kNoDataFails ? Note::NO_DATA : Note::LOADING, o, home.radius_nm));
    return;
  }
  const DistUnit unit = (DistUnit) this->prefs_.radius_unit;
  if (this->near_.n == 0) {
    // Still widening, or none out to the widest
    const uint16_t at = this->empty_at_ != 0 ? this->empty_at_ : this->prefs_.radius;
    put_text(out, note_frame(this->capped_() ? Note::NONE_NEAR : Note::WIDENING, o, to_nm(at, unit)));
    return;
  }
  if (this->shown_wide_ != 0) {
    o.wide_nm = to_nm(this->shown_wide_, unit);
    o.own_nm = home.radius_nm;
  }
  const bool list = view == 1;
  o.card = this->card_ < this->near_.n ? this->card_ : 0;
  o.list = w < 192 && !radar && list;
  if (!radar) {
    put_text(out, flight_frame(this->near_, &this->routes_, o, (uint32_t) now));
    return;
  }
  // The 128x64 card, the radar or list beside
  o.w = 128;
  o.h = 64;
  o.ticker = false;
  Frame fr = flight_frame(this->near_, &this->routes_, o, (uint32_t) now);
  const int hx = h == 64 ? 128 : 0, hy = h == 64 ? 0 : 64;
  // The card's plane alone: the radar stays
  if (list && this->near_.n > 1)
    radar_list(fr, this->near_, o.card, o, hx, hy, kRadarH);
  else
    radar_map(this->near_, o.card, this->prefs_, this->shown_wide_, hx, hy, out.map);
  fr.ticker = flight_ticker(this->near_, &this->routes_, o, (uint32_t) now);
  put_text(out, fr);
}

}
