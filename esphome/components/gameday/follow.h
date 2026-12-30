// Followed people's flights: settings, states and screens; pure.
#pragma once

#include <cstdint>
#include <string>

#include "apps.h"
#include "flights.h"

namespace flights {

static const size_t kFollows = 4;
static const size_t kFollowGlyphs = 11;  // the name's room
static const size_t kFollowNameMax = 23;  // its bytes, UTF-8
static const uint8_t kFollowSec = 8;

struct FollowPerson {
  char name[kFollowNameMax + 1]{};
  char callsign[9]{};  // "DAL1234"; empty: a free row
  char from[3]{}, to[3]{};  // IATA, from the calendar; empty: unknown
  uint8_t spare{0};
  int64_t dep{0};  // scheduled, epoch; 0 unknown
  int64_t arr{0};
} __attribute__((packed));

enum class FollowSpeed : uint8_t { AUTO = 0, MPH, KNOTS, KMH };

// Saved apart, so an update keeps the other settings.
struct FollowPrefs {
  FollowPerson people[kFollows];
  uint8_t start_h{2};     // hours before departure
  uint8_t keep_min{30};   // minutes after landing
  uint8_t stay{1};        // in the air: nearby planes wait
  uint8_t view_s{kFollowSec};
  uint8_t speed{0};       // a FollowSpeed
  uint8_t spare[11]{};
} __attribute__((packed));
static_assert(sizeof(FollowPrefs) == 240, "FollowPrefs is saved as it is: a new size resets the people");

// Saved apart too: where the calendar's flights come from.
struct LinkPrefs {
  char id[128]{};  // the online script's, from its address; empty: off
  char name[kFollowNameMax + 1]{};  // for events that name nobody
  uint8_t spare[8]{};
} __attribute__((packed));
static_assert(sizeof(LinkPrefs) == 160, "LinkPrefs is saved as it is: a new size drops the calendar");

// "DL1234" or "dal 1234" as "DAL1234"; false when neither.
bool clean_flight(const std::string &in, char out[9]);
void follow_clean(FollowPrefs &p);
// "name,flight,dep,arr;..." for the whole list, or "none".
bool follow_people(const std::string &value, FollowPerson (&out)[kFollows]);

void link_clean(LinkPrefs &p);
// The script's address or its id alone, as the id.
bool clean_link(const std::string &in, char out[128]);
std::string link_url(const LinkPrefs &p);

// The calendar's flights, kept in memory only.
static const size_t kLinked = 12;
struct Linked {
  FollowPerson p;
  bool done{false};  // over: its place is free
};
struct LinkList {
  Linked f[kLinked];
  uint8_t n{0};
  uint8_t unread{0};  // events that aren't flights it knows
  bool no_calendar{false};
};
// name: for flights that come without one.
bool parse_link_from(espn::AppStream &in, const char *name, LinkList &out);
// The same leg, even if its time moved a little.
bool same_leg(const FollowPerson &a, const FollowPerson &b);
// The rows typed by hand, then the calendar's in the free ones.
void follow_merge(const FollowPrefs &typed, const LinkList &l, FollowPerson (&out)[kFollows]);
// What the reads found, kept in memory only.
struct FollowLive {
  Plane plane;
  int64_t heard{0};
  int64_t landed{0};
  bool airborne{false};
  char flies[9]{};  // the callsign it was heard under
  uint8_t tries{0};  // turns through follow_codes
  Stop from, to;
};

enum class FollowState : uint8_t { NONE = 0, BEFORE, AIR, LOST, LANDED };
static const int64_t kFollowFreshS = 180;

FollowState follow_state(const FollowPerson &p, const FollowLive &l, const FollowPrefs &s, int64_t now);
// Past showing, landed or not.
bool follow_over(const FollowPerson &p, const FollowLive &l, const FollowPrefs &s, int64_t now);
const char *follow_key(FollowState s);
inline bool follow_flying(FollowState s) { return s == FollowState::AIR || s == FollowState::LOST; }
// Seconds between its position reads; 0: none now.
uint32_t follow_gap_s(const FollowPerson &p, const FollowLive &l, int64_t now);
void follow_heard(const FollowPerson &p, FollowLive &l, const Plane &plane, int64_t now);
// The route's leg, once one fits.
void follow_route(const FollowPerson &p, FollowLive &l, const Route &r);
// Its callsign, then the regional partners' with that number.
static const size_t kFollowCodes = 6;
struct FollowCode {
  char callsign[9]{};
  bool shared{false};  // that partner flies for several airlines
};
size_t follow_codes(const FollowPerson &p, FollowCode (&out)[kFollowCodes]);
// The calendar's airports, one after the other.
bool route_fits(const FollowPerson &p, const Route &r);
// Seen or judged from a low last position; 0 no.
int64_t follow_landed(const FollowLive &l, int64_t now);
// Worked out from distance and speed; 0 unknown.
int64_t follow_estimate(const FollowLive &l);
std::string follow_url(Source s, const char *callsign);
Units follow_units(const FollowPrefs &s, Units u);

template<typename S> bool parse_followed_from(S &in, const Home &home, const char *callsign, Plane &out, bool &found) {
  found = false;
  if (!detail::seek_aircraft(in))
    return false;
  Home far = home;
  far.radius_nm = 1e6f;
  JsonDocument filter(json_allocator());
  fill_aircraft_filter(filter);
  JsonDocument doc(json_allocator());
  for (;;) {
    const int c = detail::peek_past_space(in);
    if (c == ']')
      return true;
    if (c == ',') {
      in.read();
      continue;
    }
    if (c != '{' || in.json(doc, filter, 6))
      return false;
    Plane p;
    if (!found && plane_from_json(doc.as<JsonObjectConst>(), far, p) && p.tier != Tier::NOPOS &&
        strcmp(p.callsign, callsign) == 0) {
      out = p;
      found = true;
    }
  }
}

// A flight's screen: labels, then what labels can't draw.
struct FollowFrame {
  Frame f;
  int16_t bar_x{0}, bar_w{0}, bar_on{0};  // under the picture; w 0 none
  bool bar_left{false};  // fills toward the left
  uint32_t bar_color{0};
  int8_t arrow{-1};  // eighths clockwise from north
  uint32_t arrow_color{0};
};
static const int kFollowBarY = 38, kArrowX = 1, kArrowY = 48, kArrowPx = 7;
static const uint32_t kColName = 0xC79BFF, kColLate = 0xFF9A2E, kColOld = 0x707070, kColBar = 0x303030;

// The arrow's 2-bit picture, 7 by 7.
const uint8_t *follow_arrow(int eighth);
FollowFrame follow_card(const FollowPerson &p, const FollowLive &l, FollowState st, const Units &u, int64_t now);
// Everyone in the air: two or more.
Frame follow_list(const FollowPrefs &s, const FollowLive (&live)[kFollows], const Units &u, int64_t now);
// Made-up flights, one screen a step, for a look.
static const int kFollowSamples = 6;
FollowFrame follow_sample(int step, const Units &u, int64_t now);

}  // namespace flights
