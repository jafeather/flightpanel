// The flight display: settings, reads and screens; pure.
#pragma once

#include <cstdint>
#include <string>

#include "apps.h"
#include "flights.h"
#include "follow.h"
#include "weather.h"

namespace flights {

// Its set keys, nullptr-ended; tests/web/mock_device.py reads this list.
constexpr const char *kFlightSetKeys[] = {"flyhome", "flyplace", "flyradius", "flyreceiver",
                                          "flytails", "flycardsec", "flylistsec", "flytracksec", "flyqrsec", "flywxsec",
                                          "flyfollow", "flyfolstart", "flyfolkeep", "flyfolstay", "flyfolsec",
                                          "flyfolspeed", "flyfolsample", "flylink", "flylinkname", "flylinkread", nullptr};

static const int32_t kNoCoord = INT32_MIN;
static const uint16_t kRadiusDefault = 10;
static const size_t kPlaceMax = 47;
static const size_t kReceiverMax = 95;

// Saved as it is: a new size resets it.
struct Prefs {
  int32_t lat_e4{kNoCoord};  // degrees times 10,000
  int32_t lon_e4{kNoCoord};
  uint16_t radius{kRadiusDefault};
  uint8_t radius_unit{0};  // a DistUnit, saved as a byte
  uint8_t spare0{0};
  char place[kPlaceMax + 1]{};
  char receiver[kReceiverMax + 1]{};
  uint8_t spare[8]{};
} __attribute__((packed));
static_assert(sizeof(Prefs) == 164, "Prefs is saved as it is: a new size resets the Flight Tracker's settings");

static const uint8_t kViewSec = 8;
static const uint8_t kViewSecMin = 3;
static const uint8_t kViewSecMax = 120;

// Saved apart from Prefs, so an update keeps the home.
struct MorePrefs {
  char tails[kTails][kTailMax + 1]{};
  uint8_t card_s{kViewSec};
  uint8_t list_s{kViewSec};  // 0: no list
  uint8_t track_s{kViewSec};  // each tracked plane
  uint8_t qr_s{kViewSec};  // the settings page's code; 0: none
  uint8_t wx_s{0};  // airport weather in every round; 0: only with no planes near
  uint8_t spare[3]{};
} __attribute__((packed));
static_assert(sizeof(MorePrefs) == 80, "MorePrefs is saved as it is: a new size resets the tails and timing");
void more_clean(MorePrefs &p);
espn::AppSet more_set(MorePrefs &p, const std::string &key, const std::string &value);
espn::AppSet follow_set(FollowPrefs &p, const std::string &key, const std::string &value);
espn::AppSet link_set(LinkPrefs &p, const std::string &key, const std::string &value);

// Each unit's largest radius, all within kMaxRadiusNm.
uint16_t radius_max(DistUnit u);
// The next wider read past from; 0 past radius_max.
uint16_t next_step(DistUnit u, uint16_t from);
const char *dist_unit_key(DistUnit u);
Home prefs_home(const Prefs &p);
// Out-of-range or unterminated fields back to defaults.
void prefs_clean(Prefs &p);
// "40.6413,-73.7781"; "" when unset.
std::string coord_text(int32_t lat_e4, int32_t lon_e4);
// "lat,lon", "lat, lon" or "lat lon", read digit by digit.
bool parse_coords(const std::string &v, int32_t &lat_e4, int32_t &lon_e4);
// "10", "10mi", "25km" or "5nm"; capped at radius_max.
bool parse_radius(const std::string &v, uint16_t &n, uint8_t &unit);
// US and UK time zones: feet, mph and miles.
Units units_for_zone(int tz_index);
// Shared by the display and the settings tests.
espn::AppSet prefs_set(Prefs &p, const std::string &key, const std::string &value);
void prefs_state(const Prefs &p, const Units &u, JsonObject out);

// Four wide, or 2x2 Full screen: the card beside a radar.
bool radar_room(int w, int h);
static const int kRadarW = 128, kRadarH = 56, kRadarRing = 26, kRadarRows = 6;
// The radar's rings, planes, numbers and tag at x, y.
// wide: the distance read past the owner's; 0 none.
void radar_map(const Nearby &n, uint8_t card, const Prefs &p, uint16_t wide, int x, int y, espn::AppMap &out);

class FlightsApp final : public espn::App {
 public:
  // The redraw before the first frame says when.
  static const uint32_t kScreenMs = 8000;
  // Data this old shows a note, not planes.
  static const int64_t kOldS = 180;
  // Failed position reads in a row before "Can't reach".
  static const uint8_t kNoDataFails = 3;
  // A wider read holds this long before narrowing.
  static const int64_t kWidenHoldS = 300;
  // Reads at the widest, empty: no more often.
  // Each sample screen's time.
  static const int64_t kSampleS = 6;
  static const int kSampleRounds = 2;
  static const uint32_t kCapPollMs = 120 * 1000;
  // Between reads of the calendar.
  static const uint32_t kLinkGapMs = 10 * 60 * 1000;

  const char *const *hosts() const override;
  void *prefs() override { return &this->prefs_; }
  size_t prefs_size() const override { return sizeof(Prefs); }
  void *more_prefs() override { return &this->more_; }
  size_t more_prefs_size() const override { return sizeof(MorePrefs); }
  void *follow_prefs() override { return &this->follow_; }
  size_t follow_prefs_size() const override { return sizeof(FollowPrefs); }
  void *link_prefs() override { return &this->link_; }
  size_t link_prefs_size() const override { return sizeof(LinkPrefs); }
  bool secret(const std::string &key) const override { return key == "flylink"; }
  void setup() override;
  const char *const *set_keys() const override { return kFlightSetKeys; }
  espn::AppSet set(const std::string &key, const std::string &value) override;
  void state(JsonObject out, int64_t now) const override;
  void shown(bool on) override;
  bool home(int32_t &lat_e4, int32_t &lon_e4, std::string *place) const override;
  // Planes on screen keep Off or dim lit.
  bool lit(int64_t now) const override;
  void ended(const espn::AppResult &r) override {
    this->status_ = r.status;
    this->retry_ms_ = r.retry_after_ms;
  }
  uint32_t poll_ms(int64_t now) const override;
  bool request(int64_t now, espn::AppRequest &out) override;
  bool parse(espn::AppStream &in, int64_t now) override;
  void apply(bool ok, int64_t now) override;
  void frame(int w, int h, int64_t now, espn::AppFrame &out) const override;
  uint32_t redraw_ms() const override { return this->next_ms_; }

  const Nearby &nearby() const { return this->near_; }
  Source source() const { return this->got_src_; }
  const Feed &feed() const { return this->feed_; }
  // The next read's distance past the owner's; 0 none.
  uint16_t wide() const { return this->wide_; }
  // The next read is the airport weather, now.
  bool weather_due(int64_t now) const {
    const Next n = this->next_(now);
    return n.read == Read::WEATHER && n.in_ms == 0;
  }

 private:
  enum class Read : uint8_t { NONE = 0, POSITIONS, ROUTESET, ADSBDB, TRACKED, FOLLOWED, WEATHER, LINK };
  struct Next {
    Read read{Read::NONE};
    Source source{Source::FR24};
    uint32_t in_ms{UINT32_MAX};
    uint8_t who{0};  // FOLLOWED: which person
  };
  Next next_(int64_t now) const;
  void near_next_(uint32_t now_ms, const Home &home, Next &best) const;
  // Planes inside the owner's distance, else read wider
  void widen_(int64_t now);
  // None inside the owner's distance, once read wider.
  bool none_near_(int64_t now) const {
    return this->got_s_ != 0 && now - this->got_s_ <= kOldS && (this->shown_wide_ != 0 || this->capped_());
  }
  bool weather_on_(int64_t now) const { return this->more_.wx_s != 0 || this->none_near_(now); }
  // An empty read at the widest step.
  bool capped_() const;
  void link_failed_(bool refused, uint32_t now_ms);
  // A read that never came back counts as failed.
  void lost_(uint32_t now_ms);
  uint32_t rnd_();
  Units units_() const { return units_for_zone(espn::app_env().tz); }
  void frame_(int w, int h, int64_t now, espn::AppFrame &out) const;
  // Heard from lately.
  bool tracked_live_(size_t i, int64_t now) const {
    return this->more_.tails[i][0] != '\0' && this->track_s_[i] != 0 && now - this->track_s_[i] <= kOldS;
  }
  bool any_tracked_(int64_t now) const;
  bool has_tails_() const;
  // Moves to the next view once this one's time is up.
  // card: a plane's card, else its note; list, qr, wx: those views
  int view_at_(int64_t now, bool card, bool list, bool qr, bool follow, bool wx) const;
  FollowState followed_(size_t i, int64_t now) const {
    return follow_state(this->now_.people[i], this->live_[i], this->follow_, now);
  }
  // Who is followed now, typed and from the calendar.
  void merge_(int64_t now);
  // An earlier leg under the same number isn't down yet.
  bool leg_waits_(size_t i, int64_t now) const;
  // How many are in the air.
  int flying_(int64_t now) const;
  // Planes nearby and followed that need a route.
  RouteAsk asks_(int64_t now) const;
  // One leaving soon, whose route needs no position.
  std::string early_ask_(int64_t now) const;
  // Shared partners need a route that fits.
  bool code_ok_(const FollowPerson &p, const FollowCode &c, int64_t now) const;
  void pick_code_(size_t who, int64_t now);
  void follow_routes_(int64_t now);
  void put_follow_(const FollowFrame &ff, espn::AppFrame &out) const;
  // The settings page's code and address, 128x64.
  bool qr_ready_() const;
  void qr_frame_(espn::AppFrame &out) const;

  Prefs prefs_;
  Feed feed_;
  Nearby near_;
  Nearby pending_;  // the fetch task's
  mutable RouteCache routes_;
  RouteCache pending_routes_;
  espn::HostWait im_wait_, db_wait_;
  uint32_t im_last_ms_{0}, db_last_ms_{0};
  // The read in flight, as request() left it
  Read read_{Read::NONE};
  Source read_src_{Source::FR24};
  Home read_home_;
  RouteAsk ask_;
  char db_callsign_[9]{};
  int status_{-1};
  uint32_t retry_ms_{0};
  int64_t last_req_s_{0};
  // The planes shown and where they came from
  int64_t got_s_{0};
  Source got_src_{Source::FR24};
  uint8_t fails_{0};
  uint8_t card_{0};
  char card_hex_[7]{};
  uint32_t seed_{0x9E3779B9u};
  // Distances in the owner's unit; 0: the owner's own
  uint16_t wide_{0};        // the next position read's
  uint16_t read_wide_{0};   // the read in flight's
  uint16_t shown_wide_{0};  // planes shown from past the owner's
  uint16_t empty_at_{0};    // the last read found none this far
  int64_t widen_s_{0};
  MorePrefs more_;
  char read_tails_[kTails][kTailMax + 1]{};  // the read in flight's
  Tracked track_, pending_track_;
  int64_t track_s_[kTails]{};  // last heard, 0 never
  uint32_t track_last_ms_{0};
  // The code's 21x21 modules, two bits each, for qr_ip_
  mutable std::string qr_ip_;
  mutable uint8_t qr_bits_[2][(21 * 21 + 3) / 4]{};
  mutable uint8_t qr_at_{0};
  mutable bool qr_ok_{false};
  FollowPrefs follow_;
  FollowPrefs now_;  // follow_ with the calendar's flights too
  LinkPrefs link_;
  LinkList linked_, pending_link_;
  char read_name_[kFollowNameMax + 1]{};  // the read in flight's
  espn::HostWait link_wait_;
  uint32_t link_last_ms_{0};
  int64_t link_s_{0};  // last read, 0 never
  uint8_t link_fails_{0};
  FollowLive live_[kFollows];
  uint32_t live_ms_[kFollows]{};  // each one's last read, 0 never
  uint32_t follow_last_ms_{0};
  uint8_t read_who_{0};  // the read in flight's
  char read_flight_[9]{};
  Plane pending_plane_;
  bool pending_found_{false};
  AirportWx wx_, pending_wx_;
  bool pending_wx_found_{false};
  espn::HostWait wx_wait_;
  uint32_t wx_last_ms_{0};
  uint8_t wx_reach_{1};
  mutable bool sample_{false};  // ends by itself
  mutable int64_t sample_s_{0};
  // 0 the card, 1 the list, the tracked tails, the code, the followed, all,
  // the weather
  mutable int view_{0};
  mutable bool had_card_{false};
  mutable uint32_t next_ms_{kScreenMs};
  mutable int64_t screen_s_{0};
};

}
