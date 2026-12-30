// Host tests for the parts around the flights. Build with `make` in tests/.
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

#include <ArduinoJson.h>

#include "auto_update.h"
#include "board_layout.h"
#include "captive.h"
#include "guard.h"
#include "health.h"
#include "http_date.h"
#include "hotspot.h"
#include "idle.h"
#include "logo_lru.h"
#include "panel_text.h"
#include "scroll_speed.h"
#include "connect_card.h"
#include "setup_qr.h"
#include "poll_timing.h"
#include "timezones.h"
#include "update_mirror.h"
#include "wifi_history.h"
#include "../components/crash_report/capture.h"

using namespace espn;

static int failures = 0;
static int checks = 0;

#define CHECK(cond)                                                            \
  do {                                                                         \
    checks++;                                                                  \
    if (!(cond)) {                                                             \
      failures++;                                                              \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                   \
    }                                                                          \
  } while (0)

#define CHECK_EQ(a, b)                                                         \
  do {                                                                         \
    checks++;                                                                  \
    auto va = (a);                                                             \
    auto vb = (b);                                                             \
    if (!(va == vb)) {                                                         \
      failures++;                                                              \
      std::ostringstream os;                                                   \
      os << va << " != " << vb;                                                \
      printf("FAIL %s:%d: %s: %s\n", __FILE__, __LINE__, #a, os.str().c_str()); \
    }                                                                          \
  } while (0)


static void test_http_date() {
  // HTTP Date headers, as ESPN sends them.
  CHECK_EQ(parse_http_date("Sat, 17 Oct 2026 23:39:29 GMT"), (int64_t) 1792280369);
  CHECK_EQ(parse_http_date("Sat, 05 Sep 2026 19:30:00 GMT"), (int64_t) 1788636600);
  CHECK_EQ(parse_http_date("Sun, 01 Mar 2048 00:00:00 GMT"), (int64_t) 2466633600);
  CHECK_EQ(parse_http_date(""), (int64_t) 0);
  CHECK_EQ(parse_http_date("Sat, 17 Oct 2026 23:39:29 UTC"), (int64_t) 0);
  CHECK_EQ(parse_http_date("Sat, 17 Okt 2026 23:39:29 GMT"), (int64_t) 0);
  CHECK_EQ(parse_http_date("Sat, 7 Oct 2026 23:39:29 GMT"), (int64_t) 0);
  CHECK_EQ(parse_http_date("Sat, 17 Oct 2026 24:39:29 GMT"), (int64_t) 0);
  CHECK_EQ(parse_http_date("Sat, 17 Oct 2O26 23:39:29 GMT"), (int64_t) 0);
  CHECK_EQ(parse_http_date("Thu, 01 Jan 1970 00:00:00 GMT"), (int64_t) 0);  // outside 2020 to 2099
  CHECK_EQ(parse_http_date("Saturday, 17-Oct-26 23:39:29 GMT"), (int64_t) 0);
  CHECK_EQ(parse_http_date("Sat Oct 17 23:39:29 2026"), (int64_t) 0);
}

// The plain HTTP read of ESPN after joining Wi-Fi (captive.h). Only a clear
// portal answer is a sign-in network; anything ESPN could have sent is not.
static void test_captive() {
  // The check's own reply: 204, no body
  CHECK(classify_probe(204, "", "", "") == Probe::OPEN);
  // or JSON
  CHECK(classify_probe(200, "", "application/json;charset=UTF-8", "{}") == Probe::OPEN);
  CHECK(classify_probe(200, "", "", "  \r\n[1]") == Probe::OPEN);
  CHECK(classify_probe(200, "", "application/json", "") == Probe::OPEN);
  CHECK(classify_probe(200, "", "", "\xEF\xBB\xBF{\"a\":1}") == Probe::OPEN);
  // JSON is a service's answer, not a sign-in page
  CHECK(classify_probe(404, "", "application/json", "{\"code\":404}") == Probe::OPEN);
  // Portals: a redirect to their sign-in page, over HTTP or HTTPS
  CHECK(classify_probe(302, "http://192.168.10.1:8002/index.php?zone=guest", "text/html", "") == Probe::CAPTIVE);
  CHECK(classify_probe(302, "https://login.hotelwifi.example/portal?mac=aa:bb", "", "") == Probe::CAPTIVE);
  CHECK(classify_probe(307, "HTTPS://Splash.Example.NET/", "", "") == Probe::CAPTIVE);
  CHECK(classify_probe(301, "http://user@portal.example/x", "", "") == Probe::CAPTIVE);
  // or their page in the check's place, or the status made for it
  CHECK(classify_probe(200, "", "text/html", "<!DOCTYPE html><html><head><title>Sign in") == Probe::CAPTIVE);
  CHECK(classify_probe(200, "", "", "\n  <html>") == Probe::CAPTIVE);
  CHECK(classify_probe(200, "", "text/html; charset=utf-8", "") == Probe::CAPTIVE);
  CHECK(classify_probe(511, "", "text/html", "<html>") == Probe::CAPTIVE);
  CHECK(classify_probe(511, "", "", "") == Probe::CAPTIVE);
  // The check's own host moving to HTTPS one day still answered
  CHECK(classify_probe(301, "https://connectivitycheck.gstatic.com/generate_204", "", "") == Probe::OPEN);
  CHECK(classify_probe(302, "https://ConnectivityCheck.gstatic.com:443/x", "", "") == Probe::OPEN);
  // but a host that only looks like it is not
  CHECK(classify_probe(302, "http://notconnectivitycheck.gstatic.com/login", "", "") == Probe::CAPTIVE);
  CHECK(classify_probe(302, "http://connectivitycheck.gstatic.com.portal.example/login", "", "") == Probe::CAPTIVE);
  // Proves nothing: no answer, a relative or missing redirect, an error page, an empty or odd body
  CHECK(classify_probe(0, "", "", "") == Probe::UNKNOWN);
  CHECK(classify_probe(-1, "", "", "") == Probe::UNKNOWN);
  CHECK(classify_probe(302, "/login", "", "") == Probe::UNKNOWN);
  CHECK(classify_probe(302, "", "", "") == Probe::UNKNOWN);
  CHECK(classify_probe(403, "", "text/html", "<HTML><HEAD>\n<TITLE>Access Denied</TITLE>") == Probe::UNKNOWN);
  CHECK(classify_probe(503, "", "text/html", "<html>") == Probe::UNKNOWN);
  CHECK(classify_probe(200, "", "", "") == Probe::UNKNOWN);
  CHECK(classify_probe(200, "", "text/plain", "OK") == Probe::UNKNOWN);

  // When to probe: once per join
  CHECK(probe_due(false, false, false, 0));
  CHECK(probe_due(false, true, true, 0));
  CHECK(!probe_due(true, false, false, 10 * 60 * 1000));
  // again every minute on a sign-in network
  CHECK(!probe_due(true, true, false, kProbeCaptiveRecheckMs - 1));
  CHECK(probe_due(true, true, false, kProbeCaptiveRecheckMs));
  // every two while reads fail on one that looked open
  CHECK(!probe_due(true, false, true, kProbeFailingRecheckMs - 1));
  CHECK(probe_due(true, false, true, kProbeFailingRecheckMs));
}

// Where a portal's redirect points. A relative link stays on whoever
// answered, even when its query carries the asked address back, and a link
// that starts with "//" names another host.
static void test_captive_redirect_host() {
  CHECK_EQ(::espn::detail::url_host("/login?next=http://connectivitycheck.gstatic.com/x"), std::string(""));
  CHECK_EQ(::espn::detail::url_host("login.php?u=https://espn.com"), std::string(""));
  CHECK_EQ(::espn::detail::url_host("#a://espn.com"), std::string(""));
  CHECK_EQ(::espn::detail::url_host("//Portal.Example:8080/login"), std::string("portal.example"));
  CHECK_EQ(::espn::detail::url_host("http://portal.example/x?r=https://espn.com"), std::string("portal.example"));
  CHECK(classify_probe(302, "/login?next=http://connectivitycheck.gstatic.com/apis/x", "", "") == Probe::UNKNOWN);
  CHECK(classify_probe(302, "/portal?u=http://gstatic.com", "text/html", "") == Probe::UNKNOWN);
  CHECK(classify_probe(302, "//portal.example/login?mac=aa:bb", "", "") == Probe::CAPTIVE);
  CHECK(classify_probe(301, "//connectivitycheck.gstatic.com/x", "", "") == Probe::OPEN);
}

// The ticker's speed (scroll_speed.h): Scroll Speed 1 to 10 as pixels per
// second, and the scroll time that keeps a line of any width at that pace.
static void test_ticker_speed() {
  using esphome::gameday::ticker_px_per_s;
  using esphome::gameday::ticker_scroll_ms;
  CHECK(std::fabs(ticker_px_per_s(1) - 8.0f) < 0.01f);
  CHECK(std::fabs(ticker_px_per_s(10) - 32.0f) < 0.01f);
  // A new panel's 5: about 15 px/s, three letters of the 5 px font a second
  CHECK(ticker_px_per_s(5) > 14.0f && ticker_px_per_s(5) < 16.0f);
  // Every step faster than the last, by the same ratio
  for (int s = 1; s < 10; s++) {
    CHECK(ticker_px_per_s(s + 1) > ticker_px_per_s(s));
    CHECK(std::fabs(ticker_px_per_s(s + 1) / ticker_px_per_s(s) - ticker_px_per_s(2) / ticker_px_per_s(1)) < 0.001f);
  }
  // Out of range and NaN clamp instead of running away
  CHECK(ticker_px_per_s(0) == ticker_px_per_s(1));
  CHECK(ticker_px_per_s(42) == ticker_px_per_s(10));
  CHECK(ticker_px_per_s(NAN) == ticker_px_per_s(1));
  // 120 px of line and a 15 px gap at 1 (8 px/s): 135 px in 16.875 s
  CHECK_EQ(ticker_scroll_ms(120, 15, 1), (uint32_t) 16875);
  // The same line at 10 (32 px/s): 4.2 s, never a blur
  CHECK_EQ(ticker_scroll_ms(120, 15, 10), (uint32_t) 4219);
  // Twice the width takes twice the time at the same setting
  CHECK(ticker_scroll_ms(240, 0, 5) > 2 * ticker_scroll_ms(120, 0, 5) - 2);
  CHECK(ticker_scroll_ms(240, 0, 5) < 2 * ticker_scroll_ms(120, 0, 5) + 2);
  CHECK_EQ(ticker_scroll_ms(0, 0, 5), (uint32_t) 1);
}

// The connect card's address and code (setup_qr.h, connect_card.h)
static void test_setup_qr() {
  using esphome::gameday::connect_qr;
  using esphome::gameday::connect_url;
  using esphome::gameday::hotspot_ssid;
  using esphome::gameday::kCodeBufLen;
  CHECK_EQ(hotspot_ssid("flightpanel-2f6a70"), std::string("Flight Setup 2f6a70"));
  CHECK_EQ(hotspot_ssid("gameday"), std::string("Flight Setup "));
  CHECK_EQ(esphome::gameday::hotspot_suffix("flightpanel-2f6a70"), std::string("2f6a70"));
  // Wi-Fi names stop at 32 bytes
  CHECK(hotspot_ssid("flightpanel-2f6a70").size() <= 32);
  CHECK_EQ(std::string(esphome::gameday::kHotspotIp), std::string("192.168.4.1"));

  CHECK_EQ(connect_url("192.168.1.50"), std::string("HTTP://192.168.1.50"));
  CHECK_EQ(connect_url(""), std::string(""));
  // Every IPv4 form: version 1, 21x21
  uint8_t qr[kCodeBufLen], tmp[kCodeBufLen];
  for (const char *ip : {"1.1.1.1", "10.0.0.2", "192.168.4.1", "192.168.1.50", "192.168.100.200", "172.16.254.199",
                         "255.255.255.255"}) {
    const bool ok = connect_qr(ip, qr, tmp);
    CHECK(ok);
    if (ok) {
      CHECK_EQ(qrcodegen_getSize(qr), 21);
    }
  }
  // No address, or one too long: no code
  CHECK(!connect_qr("", qr, tmp));
  CHECK(!connect_qr("2001:db8::1:2:3:4:5", qr, tmp));
}

// Address line runs 30 s after a join, IP first.
static void test_join_ticker() {
  using esphome::gameday::join_ticker_on;
  using esphome::gameday::join_ticker_text;
  using esphome::gameday::kJoinTickerMs;
  CHECK_EQ(join_ticker_text("192.168.1.23", "flightpanel-2f6a70"),
           std::string("Open 192.168.1.23 | flightpanel-2f6a70.local | "));
  CHECK_EQ(join_ticker_text("192.168.1.23", ""), std::string("Open 192.168.1.23 | "));
  // Off Wi-Fi: nothing, not a bare IP label.
  CHECK_EQ(join_ticker_text("", "flightpanel-2f6a70"), std::string(""));

  CHECK_EQ(kJoinTickerMs, (uint32_t) 30000);
  CHECK(!join_ticker_on(0, 5000));  // clock never started
  CHECK(join_ticker_on(1000, 1000));
  CHECK(join_ticker_on(1000, 30999));
  CHECK(!join_ticker_on(1000, 31000));
  CHECK(!join_ticker_on(1000, 90000));
  // Started just before millis() wrapped
  CHECK(join_ticker_on(0xFFFFF000u, 0x00001000u));
  CHECK(!join_ticker_on(0xFFFFF000u, 0x00008000u));
}

// Off Wi-Fi, the hotspot sends every page to setup.
static void test_hotspot_route() {
  using esphome::gameday::hotspot_route;
  using esphome::gameday::HotspotRoute;
  using esphome::gameday::panel_route;
  // Captive-portal probes from each OS, plus / by hand.
  const char *const probes[] = {"/generate_204", "/gen_204", "/hotspot-detect.html", "/library/test/success.html",
                                "/connecttest.txt", "/ncsi.txt", "/redirect", "/canonical.html", "/success.txt",
                                "/check_network_status.txt", "/", "/config.json", "/wifisave"};
  for (const char *p : probes) {
    CHECK(hotspot_route(true, false, true, p) == HotspotRoute::SETUP_PAGE);
    // On Wi-Fi the hotspot is going: usual routes.
    CHECK(hotspot_route(true, true, true, p) == HotspotRoute::USUAL);
    CHECK(hotspot_route(false, false, true, p) == HotspotRoute::USUAL);
  }
  // Off Wi-Fi even device page files get setup.
  CHECK(hotspot_route(true, false, true, "/0.js") == HotspotRoute::SETUP_PAGE);
  // The panel's own routes stay behind the password.
  CHECK(hotspot_route(true, false, true, "/gameday/state") == HotspotRoute::LOCKED);
  CHECK(hotspot_route(true, false, true, "/gameday/crash") == HotspotRoute::LOCKED);
  CHECK(hotspot_route(true, true, true, "/gameday/state") == HotspotRoute::USUAL);
  // Not a GET: a setting, an update upload
  CHECK(hotspot_route(true, false, false, "/gameday/set") == HotspotRoute::USUAL);
  CHECK(hotspot_route(true, false, false, "/update") == HotspotRoute::USUAL);
  CHECK(hotspot_route(true, false, false, "/wifisave") == HotspotRoute::USUAL);

  CHECK(panel_route("/gameday/state"));
  CHECK(!panel_route("/gameday"));
  CHECK(!panel_route("/gamedays/x"));
  CHECK(!panel_route(""));
}

// A first join says JOINING, never "Wi-Fi lost".
static void test_off_wifi_view() {
  using esphome::gameday::off_wifi_view;
  using esphome::gameday::OffWifiView;
  // New panel given a network 60 s after its start.
  CHECK(off_wifi_view(true, false, false, false, 60000, 0, true) == OffWifiView::JOINING);
  CHECK(off_wifi_view(true, false, false, false, 80000, 29999, true) == OffWifiView::JOINING);
  CHECK(off_wifi_view(true, false, false, false, 90000, 30000, true) == OffWifiView::CANT_JOIN);
  // No network yet: setup.
  CHECK(off_wifi_view(false, false, false, false, 60000, 0, true) == OffWifiView::SETUP);
  // Saved before this start: connecting, then lost after 30 s.
  CHECK(off_wifi_view(true, true, false, true, 10000, 0, false) == OffWifiView::CONNECTING);
  CHECK(off_wifi_view(true, true, false, true, 30001, 0, true) == OffWifiView::LOST);
  // A drop after joining is lost at once, even for a first network.
  CHECK(off_wifi_view(true, false, true, true, 5000, 0, false) == OffWifiView::LOST);
  // A failed Bluetooth handover cleared a real network: still lost.
  CHECK(off_wifi_view(false, true, false, true, 40000, 0, true) == OffWifiView::LOST);
}

// Each surface keeps its own two picture sets.
static void test_icon_pins() {
  espn::IconPins main, area;
  const uint32_t photo[] = {7, 8};
  CHECK(main.empty() && !main.has(7));
  CHECK(area.set(photo, 2) && !area.set(photo, 2));
  // The main board's radar turns a frame each draw.
  for (uint32_t frame = 100; frame < 120; frame++) {
    const uint32_t keys[] = {frame};
    CHECK(main.set(keys, 1));
  }
  CHECK(area.has(7) && area.has(8));
  CHECK(main.has(119) && main.has(118) && !main.has(117));
  // One shared history would have dropped the photo.
  espn::IconPins shared;
  shared.set(photo, 2);
  const uint32_t a[] = {100}, b[] = {101};
  shared.set(a, 1);
  shared.set(b, 1);
  CHECK(!shared.has(7));
  // The last set stays pinned while the next goes up.
  const uint32_t next[] = {9};
  area.set(next, 1);
  CHECK(area.has(9) && area.has(7) && area.has(8));
  // More than fit: the first eight.
  uint32_t many[12];
  for (uint32_t i = 0; i < 12; i++)
    many[i] = 200 + i;
  area.set(many, 12);
  CHECK(area.n[0] == espn::IconPins::kMax && area.has(207) && !area.has(208));
  CHECK(area.same(many, 12) && area.same(many, 8) && !area.same(many, 7));
  // An empty set still keeps the last one.
  const uint32_t none[1] = {0};
  area.set(none, 0);
  CHECK(!area.empty() && area.has(200));
}

// The wait before a failed logo is asked for again: per logo, growing with each
// failure in a row, longer after a refusal, cleared when it loads.
static void test_logo_backoff() {
  uint8_t fails = 0;
  uint32_t wait = 0;
  // Ordinary failures: 30 s doubling to 10 min, jittered into the upper half.
  espn::logo_failed(fails, wait, false, 0, 0);
  CHECK_EQ(fails, 1);
  CHECK_EQ(wait, 15000u);
  espn::logo_failed(fails, wait, false, 0, 0);
  CHECK_EQ(wait, 30000u);
  espn::logo_failed(fails, wait, false, 0, 0);
  CHECK_EQ(wait, 60000u);
  espn::logo_failed(fails, wait, false, 0, 0);
  CHECK_EQ(fails, 4);
  CHECK_EQ(wait, 120000u);
  for (int i = 0; i < 20; i++)
    espn::logo_failed(fails, wait, false, 0, 300000);
  CHECK_EQ(wait, 600000u);
  // Each failure waits at least as long as the one before it, with no jitter.
  uint8_t f = 0;
  uint32_t w = 0, prev_floor = 0;
  for (int i = 0; i < 12; i++) {
    espn::logo_failed(f, w, false, 0, 0);
    CHECK(w >= prev_floor);
    prev_floor = w;
  }
  // A 403 or 429 starts at 5 min and stops at an hour.
  fails = 0;
  espn::logo_failed(fails, wait, true, 0, 0);
  CHECK_EQ(wait, 150000u);
  espn::logo_failed(fails, wait, true, 0, 300000);
  CHECK_EQ(wait, 600000u);
  for (int i = 0; i < 20; i++)
    espn::logo_failed(fails, wait, true, 0, 1800000);
  CHECK_EQ(wait, 3600000u);
  // Retry-After longer than the schedule is honored, up to the hour.
  fails = 0;
  espn::logo_failed(fails, wait, true, 900000, 0);
  CHECK_EQ(wait, 900000u);
  fails = 0;
  espn::logo_failed(fails, wait, true, 9000000, 0);
  CHECK_EQ(wait, 3600000u);
  // A refusal after plain failures lands on the refusal schedule for its place in the run.
  fails = 2;
  espn::logo_failed(fails, wait, true, 0, 300000);
  CHECK_EQ(wait, 900000u);
  // The count saturates instead of wrapping back to a short wait.
  fails = 255;
  wait = 0;
  espn::logo_failed(fails, wait, false, 0, 0);
  CHECK_EQ(fails, 255);
  CHECK_EQ(wait, 300000u);
  // A logo that loads clears its own wait and count, and the next failure starts over.
  espn::logo_loaded(fails, wait);
  CHECK_EQ(fails, 0);
  CHECK_EQ(wait, 0u);
  espn::logo_failed(fails, wait, false, 0, 0);
  CHECK_EQ(fails, 1);
  CHECK_EQ(wait, 15000u);
  // Two logos keep separate runs: one failing for the fifth time does not slow the other's first retry.
  uint8_t fails_a = 4, fails_b = 0;
  uint32_t wait_a = 0, wait_b = 0;
  espn::logo_failed(fails_a, wait_a, false, 0, 0);
  espn::logo_failed(fails_b, wait_b, false, 0, 0);
  CHECK_EQ(wait_a, 240000u);
  CHECK_EQ(wait_b, 15000u);
}

static void test_timezone_index() {
  // Names first: callers send one, so a reordered list can't pick a wrong zone.
  CHECK_EQ(espn::timezone_index("US Central"), 1);
  CHECK_EQ(espn::timezone_index("America/Chicago"), 1);
  CHECK_EQ(espn::timezone_index("Australia Eastern"), 12);
  CHECK_EQ(espn::timezone_index("Australia/Sydney"), 12);
  CHECK_EQ(espn::timezone_index("UTC"), 13);
  // Canada's rows came later, after UTC
  CHECK_EQ(espn::timezone_index("America/Vancouver"), 14);
  CHECK_EQ(espn::timezone_index("Canada Eastern"), 17);
  // Positions still work for the device page, which is built from this list.
  CHECK_EQ(espn::timezone_index("0"), 0);
  CHECK_EQ(espn::timezone_index("13"), 13);
  CHECK_EQ(espn::timezone_index("17"), 17);
  CHECK_EQ(espn::timezone_index("18"), -1);
  CHECK_EQ(espn::timezone_index("99999999999999999999"), -1);
  // Nothing close enough to guess at.
  CHECK_EQ(espn::timezone_index("us central"), -1);
  CHECK_EQ(espn::timezone_index("America/Detroit"), -1);
  CHECK_EQ(espn::timezone_index("-1"), -1);
  CHECK_EQ(espn::timezone_index("1a"), -1);
  CHECK_EQ(espn::timezone_index(""), -1);
  CHECK_EQ(espn::timezone_index(nullptr), -1);
  // Every row answers to its own name and IANA name.
  for (size_t i = 0; i < espn::kTimezoneCount; i++) {
    CHECK_EQ(espn::timezone_index(espn::kTimezones[i].name), (int) i);
    CHECK_EQ(espn::timezone_index(espn::kTimezones[i].iana), (int) i);
  }
}

static void test_backoff() {
  // Jitter lands in the upper half of the doubled delay.
  CHECK_EQ(backoff_ms(1, false, 0, 0), 15000u);
  CHECK_EQ(backoff_ms(1, false, 0, 15000), 30000u);
  CHECK_EQ(backoff_ms(1, false, 0, 15001), 15000u);  // wraps, never past the delay
  CHECK_EQ(backoff_ms(2, false, 0, 30000), 60000u);
  CHECK_EQ(backoff_ms(3, false, 0, 60000), 120000u);
  // Ordinary failures stop doubling at 10 minutes, even after a long run.
  CHECK_EQ(backoff_ms(6, false, 0, 300000), 600000u);
  CHECK_EQ(backoff_ms(200, false, 0, 300000), 600000u);
  CHECK_EQ(backoff_ms(200, false, 0, 0), 300000u);
  // 403/429 start at 5 minutes and stop at an hour.
  CHECK_EQ(backoff_ms(1, true, 0, 150000), 300000u);
  CHECK_EQ(backoff_ms(1, true, 0, 0), 150000u);
  CHECK_EQ(backoff_ms(2, true, 0, 300000), 600000u);
  CHECK_EQ(backoff_ms(250, true, 0, 1800000), 3600000u);
  // Every jitter value stays inside its window.
  for (uint32_t r = 0; r < 100000; r += 977) {
    uint32_t w = backoff_ms(4, false, 0, r * 7919u);
    CHECK(w >= 120000u && w <= 240000u);
  }
  // Retry-After is honored when it is longer, capped at the hour, with up to
  // a quarter on top. A shorter one does not cut the backoff.
  CHECK_EQ(backoff_ms(1, true, 900000, 0), 900000u);
  CHECK_EQ(backoff_ms(1, true, 900000, 225000), 1125000u);
  CHECK_EQ(backoff_ms(1, true, 9000000, 0), 3600000u);
  CHECK_EQ(backoff_ms(1, true, 10000, 0), 150000u);
  CHECK_EQ(backoff_ms(1, false, 900000, 0), 15000u);  // only a refusal carries it
  CHECK_EQ(parse_retry_after_ms("120"), 120000u);
  CHECK_EQ(parse_retry_after_ms("0"), 0u);
  CHECK_EQ(parse_retry_after_ms(""), 0u);
  CHECK_EQ(parse_retry_after_ms("Wed, 21 Oct 2015 07:28:00 GMT"), 0u);
  CHECK_EQ(parse_retry_after_ms("1234567"), 0u);
  CHECK(is_throttle_status(403));
  CHECK(is_throttle_status(429));
  CHECK(!is_throttle_status(404));
  CHECK(!is_throttle_status(503));
  // ESPN's edge refuses most other agents: every read and logo sends this one.
  CHECK_EQ(std::string(kUserAgent), std::string("curl/8.0"));
}

// Every wait lands in the upper half of its doubled delay, for any run length
// and any random number, so a fleet that failed together spreads out and no
// panel ever waits past its schedule. Retry-After only lengthens a refusal's
// wait, to at most the cap plus a quarter.
static void test_backoff_windows() {
  const uint32_t rnds[] = {0u, 1u, 7919u, 150000u, 2654435761u, 0xFFFFFFFFu};
  for (int throttled = 0; throttled < 2; throttled++) {
    const uint32_t base = throttled ? kThrottleBaseMs : kBackoffBaseMs;
    const uint32_t cap = throttled ? kThrottleCapMs : kBackoffCapMs;
    uint32_t d = base;  // the doubled delay for this many failures in a row
    bool inside = true;
    for (uint32_t fails = 1; fails <= 300 && inside; fails++) {
      for (uint32_t rnd : rnds) {
        uint32_t w = backoff_ms(fails, throttled != 0, 0, rnd);
        if (w < d / 2 || w > d) {
          printf("  fails %u throttled %d rnd %u: %u outside %u to %u\n", (unsigned) fails, throttled,
                 (unsigned) rnd, (unsigned) w, (unsigned) (d / 2), (unsigned) d);
          inside = false;
        }
      }
      d = d >= cap / 2 ? cap : d * 2;
    }
    CHECK(inside);
  }
  // No failure counted yet waits like the first one.
  CHECK_EQ(backoff_ms(0, false, 0, 0), backoff_ms(1, false, 0, 0));
  CHECK_EQ(backoff_ms(0, true, 0, 0xFFFFFFFFu), backoff_ms(1, true, 0, 0xFFFFFFFFu));

  // A first refusal with a Retry-After past its window: the Retry-After, up
  // to the hour, plus up to a quarter, whatever the random number.
  const uint32_t ras[] = {300001u, 900000u, kThrottleCapMs - 1, kThrottleCapMs, kThrottleCapMs + 1, 999999000u};
  for (uint32_t ra : ras) {
    const uint32_t lo = ra < kThrottleCapMs ? ra : kThrottleCapMs;
    for (uint32_t rnd : rnds) {
      uint32_t w = backoff_ms(1, true, ra, rnd);
      CHECK(w >= lo && w <= lo + lo / 4);
    }
  }
  // The longest Retry-After the header can carry still stops at the hour.
  CHECK_EQ(backoff_ms(1, true, parse_retry_after_ms("999999"), 0), kThrottleCapMs);

  // Retry-After is whole seconds and nothing else.
  CHECK_EQ(parse_retry_after_ms("999999"), 999999000u);
  CHECK_EQ(parse_retry_after_ms("000120"), 120000u);
  CHECK_EQ(parse_retry_after_ms(" 120"), 0u);
  CHECK_EQ(parse_retry_after_ms("120 "), 0u);
  CHECK_EQ(parse_retry_after_ms("+120"), 0u);
  CHECK_EQ(parse_retry_after_ms("-1"), 0u);
  CHECK_EQ(parse_retry_after_ms("1.5"), 0u);
  CHECK_EQ(parse_retry_after_ms("12a"), 0u);
}

static void test_update_mirror() {
  // On the primary: nothing until a read or install fails.
  MirrorInputs in;
  in.clock_valid = true;
  CHECK(mirror_step(in) == MirrorStep::NONE);
  in.answered = true;  // a good read on the primary is none of the mirror's business
  CHECK(mirror_step(in) == MirrorStep::NONE);
  in.error = true;
  CHECK(mirror_step(in) == MirrorStep::TRY_MIRROR);
  // The boot check, before the clock is set, fails TLS everywhere: no mirror read.
  in.clock_valid = false;
  CHECK(mirror_step(in) == MirrorStep::NO_CLOCK);
  in.error = false;
  CHECK(mirror_step(in) == MirrorStep::NONE);

  // On the mirror, its read in flight (the error was cleared to start it).
  MirrorInputs m;
  m.on_mirror = true;
  CHECK(mirror_step(m) == MirrorStep::NONE);
  m.waited_ms = kMirrorWaitMs - 1;
  CHECK(mirror_step(m) == MirrorStep::NONE);
  m.waited_ms = kMirrorWaitMs;
  CHECK(mirror_step(m) == MirrorStep::TIMED_OUT);
  m.waited_ms = 5000;
  m.answered = true;
  CHECK(mirror_step(m) == MirrorStep::ANSWERED);
  m.answered = false;
  m.error = true;
  CHECK(mirror_step(m) == MirrorStep::FAILED);
  m.answered = true;  // an error wins: a failed read publishes nothing
  CHECK(mirror_step(m) == MirrorStep::FAILED);
  m.waited_ms = kMirrorWaitMs * 2;
  CHECK(mirror_step(m) == MirrorStep::FAILED);
  // millis() wraps every 49 days; the unsigned difference still counts up.
  uint32_t since = 0xFFFFF000u;
  uint32_t now = since + kMirrorWaitMs;
  m = MirrorInputs{};
  m.on_mirror = true;
  m.waited_ms = now - since;
  CHECK(mirror_step(m) == MirrorStep::TIMED_OUT);
}

static void test_update_mark() {
  UpdateMark m{};
  CHECK(update_mark_boot(m, "2026.10.0", false) == UpdateOutcome::NONE);
  CHECK(!update_failed_here(m, "2026.10.0"));
  CHECK(!update_failed_here(m, ""));

  // Installed and running it: settled only once the boot is good.
  update_mark_set(m.installing, "2026.10.1");
  CHECK(update_mark_boot(m, "2026.10.1", false) == UpdateOutcome::PENDING);
  CHECK_EQ(std::string(m.installing), std::string("2026.10.1"));
  CHECK(m.failed[0] == '\0');
  // The bootloader's flag can be left over from an older rollback; running
  // the new version still means it took.
  CHECK(update_mark_boot(m, "2026.10.1", true) == UpdateOutcome::PENDING);

  // Rolled back: the old firmware boots and remembers the version.
  m = UpdateMark{};
  update_mark_set(m.installing, "2026.10.1");
  CHECK(update_mark_boot(m, "2026.10.0", true) == UpdateOutcome::ROLLED_BACK);
  CHECK(m.installing[0] == '\0');
  CHECK_EQ(std::string(m.failed), std::string("2026.10.1"));
  CHECK(update_failed_here(m, "2026.10.1"));
  CHECK(!update_failed_here(m, "2026.10.2"));  // a later release still installs
  CHECK(!update_failed_here(m, "2026.10.1.1"));
  // Later boots keep it while the panel stays behind it.
  CHECK(update_mark_boot(m, "2026.10.0", true) == UpdateOutcome::NONE);
  CHECK(update_failed_here(m, "2026.10.1"));

  // A manual install of it that takes, or anything newer, drops it.
  UpdateMark k = m;
  CHECK(update_mark_boot(k, "2026.10.1", false) == UpdateOutcome::NONE);
  CHECK(k.failed[0] == '\0');
  k = m;
  update_mark_set(k.installing, "2026.10.2");
  CHECK(update_mark_boot(k, "2026.10.2", false) == UpdateOutcome::PENDING);
  CHECK(k.failed[0] == '\0');
  // A later release that rolls back too replaces it.
  k = m;
  update_mark_set(k.installing, "2026.10.2");
  CHECK(update_mark_boot(k, "2026.10.0", true) == UpdateOutcome::ROLLED_BACK);
  CHECK_EQ(std::string(k.failed), std::string("2026.10.2"));

  // Still on the old firmware with no rollback (power cut mid-download): not a failure.
  m = UpdateMark{};
  update_mark_set(m.installing, "2026.10.1");
  CHECK(update_mark_boot(m, "2026.10.0", false) == UpdateOutcome::NOT_INSTALLED);
  CHECK(m.installing[0] == '\0');
  CHECK(m.failed[0] == '\0');

  // A rollback from a version that isn't newer (a manual downgrade) is
  // nothing automatic installs anyway.
  m = UpdateMark{};
  update_mark_set(m.installing, "1.5.5");
  CHECK(update_mark_boot(m, "2026.10.0", true) == UpdateOutcome::ROLLED_BACK);
  CHECK(m.failed[0] == '\0');

  // Beta versions fit, a longer string is cut and still ends.
  m = UpdateMark{};
  update_mark_set(m.installing, "2026.10.0-beta.812");
  CHECK(update_mark_boot(m, "2026.10.0-beta.811", true) == UpdateOutcome::ROLLED_BACK);
  CHECK(update_failed_here(m, "2026.10.0-beta.812"));
  CHECK(!update_failed_here(m, "2026.10.0-beta.813"));
  update_mark_set(m.installing, std::string(40, '9'));
  CHECK_EQ(strlen(m.installing), kUpdateVersionLen - 1);
  // Flash that holds garbage with no end still reads as a string.
  memset(m.failed, '7', sizeof(m.failed));
  m.installing[0] = '\0';
  update_mark_boot(m, "1.0", false);
  CHECK(strlen(m.failed) < kUpdateVersionLen);
  CHECK(m.failed[0] == '\0');  // no readable version, so it never holds back a release
  // Both fields full with no end in either: each reads as its first
  // kUpdateVersionLen - 1 bytes, never on into the next field or past the
  // mark. The bytes after the mark end so a misread stays inside `g`.
  struct {
    UpdateMark m;
    char after[8];
  } g;
  auto garbage = [&g]() {
    memset(&g, '9', sizeof(g));
    memset(g.m.failed, '7', sizeof(g.m.failed));
    g.after[sizeof(g.after) - 1] = '\0';
  };
  garbage();
  CHECK(update_mark_boot(g.m, std::string(kUpdateVersionLen - 1, '9'), false) == UpdateOutcome::PENDING);
  CHECK_EQ(strlen(g.m.installing), kUpdateVersionLen - 1);
  CHECK(g.m.failed[0] == '\0');  // 23 sevens is no version
  garbage();
  CHECK(update_mark_boot(g.m, "1.0", false) == UpdateOutcome::NOT_INSTALLED);
  CHECK(g.m.installing[0] == '\0');
  CHECK(g.m.failed[0] == '\0');
  garbage();
  CHECK(update_mark_boot(g.m, "1.0", true) == UpdateOutcome::ROLLED_BACK);
  CHECK(g.m.installing[0] == '\0');
  CHECK(g.m.failed[0] == '\0');  // nor is 23 nines, so nothing is held back
  garbage();
  update_mark_terminate(g.m);
  CHECK_EQ(strlen(g.m.installing), kUpdateVersionLen - 1);
  CHECK_EQ(strlen(g.m.failed), kUpdateVersionLen - 1);
}

static void test_boot_log() {
  const int64_t now = 1792000000;  // 2026-10-16
  const uint32_t build_a = 111, build_b = 222;
  // RTC memory after a power cut is noise; the log starts over.
  BootLog log;
  memset(&log, 0xA5, sizeof(log));
  CHECK(!boot_log_valid(log));
  CHECK(boot_log_start(log, kResetPowerOn, build_a, 0) == Restart::POWER);
  CHECK(boot_log_valid(log));
  CHECK_EQ(log.boots, 1u);
  CHECK_EQ((int) log.fault, 0);
  CHECK_EQ(boot_log_fault_ago(log, now, 50), (int64_t) -1);

  // A crash: kept, and as old as the uptime while it's this start.
  CHECK(boot_log_start(log, kResetPanic, build_a, now) == Restart::CRASH);
  CHECK_EQ(log.boots, 2u);
  CHECK(log.fault == (uint8_t) Restart::CRASH);
  CHECK_EQ(boot_log_fault_ago(log, now + 600, 600), (int64_t) 600);
  // The owner presses Reboot: the start says restart, the crash stays.
  boot_log_planned(log);
  CHECK(boot_log_start(log, kResetSoftware, build_a, now + 3600) == Restart::RESTART);
  CHECK(log.fault == (uint8_t) Restart::CRASH);
  CHECK_EQ(boot_log_fault_ago(log, now + 7200, 3600), (int64_t) 7200);
  // Without a clock, an earlier fault's age isn't known.
  CHECK_EQ(boot_log_fault_ago(log, 0, 3600), (int64_t) -1);

  // The S3 sometimes reports esp_restart() as a watchdog; the mark says not.
  boot_log_planned(log);
  CHECK(boot_log_start(log, kResetWdt, build_a, now) == Restart::RESTART);
  CHECK(boot_log_start(log, kResetWdt, build_a, now) == Restart::WATCHDOG);  // unmarked
  CHECK(log.fault == (uint8_t) Restart::WATCHDOG);

  // A planned restart into a different build is an update, either way.
  boot_log_planned(log);
  CHECK(boot_log_start(log, kResetSoftware, build_b, now) == Restart::UPDATE);
  boot_log_planned(log);
  CHECK(boot_log_start(log, kResetWdt, build_a, now) == Restart::UPDATE);
  // An unmarked software reset is still a restart, and the mark is used once.
  CHECK(boot_log_start(log, kResetSoftware, build_b, now) == Restart::RESTART);
  CHECK_EQ((int) log.planned, 0);

  // A brownout at a start with no clock yet gets its time once it's set.
  CHECK(boot_log_start(log, kResetBrownout, build_b, 0) == Restart::BROWNOUT);
  CHECK_EQ(log.fault_at, (int64_t) 0);
  boot_log_clock(log, 1000);  // not a real time
  CHECK_EQ(log.fault_at, (int64_t) 0);
  boot_log_clock(log, now);
  CHECK_EQ(log.fault_at, (int64_t) now);
  boot_log_clock(log, now + 5);  // only the first
  CHECK_EQ(log.fault_at, (int64_t) now);
  CHECK(boot_log_start(log, kResetSoftware, build_b, now + 60) == Restart::RESTART);
  boot_log_clock(log, now + 60);  // not this start's fault
  CHECK_EQ(log.fault_at, (int64_t) now);
  CHECK_EQ(boot_log_fault_ago(log, now + 90, 30), (int64_t) 90);
  CHECK(boot_log_start(log, kResetPowerGlitch, build_b, now) == Restart::BROWNOUT);
  // A fault at a start that already had the clock keeps that time.
  boot_log_clock(log, now + 30);
  CHECK_EQ(log.fault_at, (int64_t) now);
  // A clock that reads before the fault (set back, or wrong) gives no age.
  CHECK(boot_log_start(log, kResetSoftware, build_b, now + 60) == Restart::RESTART);
  CHECK_EQ(boot_log_fault_ago(log, now - 100, 10), (int64_t) -1);
  CHECK_EQ(boot_log_fault_ago(log, now + 100, 10), (int64_t) 100);

  // Power: a log that survived it is cleared anyway, faults and all.
  CHECK(boot_log_start(log, kResetPowerOn, build_b, now) == Restart::POWER);
  CHECK_EQ(log.boots, 1u);
  CHECK_EQ((int) log.fault, 0);
  // A flipped bit and the log starts over.
  CHECK(boot_log_start(log, kResetPanic, build_b, now) == Restart::CRASH);
  log.boots ^= 4;
  CHECK(!boot_log_valid(log));
  CHECK_EQ(boot_log_fault_ago(log, now, 10), (int64_t) -1);
  CHECK(boot_log_start(log, kResetSoftware, build_b, now) == Restart::RESTART);
  CHECK_EQ(log.boots, 1u);
  CHECK_EQ((int) log.fault, 0);
  memset(&log, 0, sizeof(log));
  boot_log_planned(log);  // no effect on an invalid log
  CHECK(!boot_log_valid(log));

  CHECK(classify_restart(kResetTaskWdt, true, false) == Restart::WATCHDOG);
  CHECK(classify_restart(kResetIntWdt, false, false) == Restart::WATCHDOG);
  CHECK(classify_restart(kResetCpuLockup, false, false) == Restart::CRASH);
  CHECK(classify_restart(kResetUsb, false, false) == Restart::USB);
  CHECK(classify_restart(kResetExternal, false, false) == Restart::POWER);
  CHECK(classify_restart(kResetDeepSleep, false, false) == Restart::OTHER);
  CHECK(classify_restart(kResetUnknown, true, true) == Restart::OTHER);
  CHECK(classify_restart(kResetJtag, false, false) == Restart::USB);
  CHECK(classify_restart(kResetSdio, false, false) == Restart::OTHER);
  CHECK(classify_restart(kResetEfuse, false, false) == Restart::OTHER);
  CHECK(classify_restart(kResetSoftware, true, false) == Restart::RESTART);
  CHECK(classify_restart(kResetSoftware, false, true) == Restart::RESTART);  // unmarked: not an update
  CHECK(classify_restart(99, false, false) == Restart::OTHER);
  CHECK_EQ(std::string(restart_key(Restart::BROWNOUT)), std::string("brownout"));
  CHECK_EQ(std::string(restart_key(Restart::OTHER)), std::string("other"));
}

static void test_boot_log_panel() {
  BootLog log{};
  const uint32_t build_a = 100, build_b = 200;
  boot_log_panel(log, false);  // no effect on an invalid log
  CHECK(!boot_log_valid(log));
  CHECK(!boot_log_panel_off(log, kResetSoftware));
  CHECK(boot_log_start(log, kResetPowerOn, build_a, 0) == Restart::POWER);
  CHECK(!boot_log_panel_off(log, kResetSoftware));
  // Off, then an update: stays off.
  boot_log_panel(log, false);
  CHECK(boot_log_valid(log));
  CHECK_EQ((int) log.panel_off, 1);
  boot_log_planned(log);
  CHECK(boot_log_panel_off(log, kResetSoftware));
  CHECK(boot_log_start(log, kResetSoftware, build_b, 0) == Restart::UPDATE);
  CHECK(boot_log_panel_off(log, kResetSoftware));
  // The S3's watchdog restart, a crash and a brownout keep it too.
  CHECK(boot_log_panel_off(log, kResetWdt));
  CHECK(boot_log_panel_off(log, kResetPanic));
  CHECK(boot_log_panel_off(log, kResetBrownout));
  // Plugging in, a USB flash or an unknown start lights it.
  CHECK(!boot_log_panel_off(log, kResetPowerOn));
  CHECK(!boot_log_panel_off(log, kResetExternal));
  CHECK(!boot_log_panel_off(log, kResetUsb));
  CHECK(!boot_log_panel_off(log, kResetUnknown));
  // On again: the next restart lights it.
  boot_log_panel(log, true);
  CHECK(boot_log_valid(log));
  CHECK(!boot_log_panel_off(log, kResetSoftware));
  // A power cut that left RTC memory clears it.
  boot_log_panel(log, false);
  CHECK(boot_log_start(log, kResetPowerOn, build_b, 0) == Restart::POWER);
  CHECK_EQ((int) log.panel_off, 0);
  // Older firmware left the byte 0: on.
  BootLog old{};
  CHECK(boot_log_start(old, kResetPowerOn, build_a, 0) == Restart::POWER);
  CHECK(!boot_log_panel_off(old, kResetSoftware));
  // Off here, then a start on older firmware: the byte is stale.
  BootLog mixed{};
  boot_log_start(mixed, kResetPowerOn, build_a, 0);
  boot_log_panel(mixed, false);
  mixed.boots++;  // what an older build's start does
  mixed.build = build_b;
  boot_log_seal(mixed);
  CHECK(!boot_log_panel_off(mixed, kResetSoftware));
  CHECK(boot_log_start(mixed, kResetSoftware, build_a, 0) == Restart::RESTART);
  CHECK_EQ((int) mixed.panel_off, 0);
  CHECK(!boot_log_panel_off(mixed, kResetSoftware));
  // Every reason, against off, on and an invalid log
  const struct {
    int reason;
    bool keeps;
  } table[] = {
      {kResetUnknown, false},   {kResetPowerOn, false},    {kResetExternal, false}, {kResetSoftware, true},
      {kResetPanic, true},      {kResetIntWdt, true},      {kResetTaskWdt, true},   {kResetWdt, true},
      {kResetDeepSleep, false}, {kResetBrownout, true},    {kResetSdio, false},     {kResetUsb, false},
      {kResetJtag, false},      {kResetEfuse, false},      {kResetPowerGlitch, true}, {kResetCpuLockup, true},
  };
  for (const auto &t : table) {
    BootLog l{};
    CHECK(!boot_log_panel_off(l, t.reason));
    boot_log_start(l, kResetPowerOn, build_a, 0);
    CHECK(!boot_log_panel_off(l, t.reason));
    boot_log_panel(l, false);
    CHECK(boot_log_panel_off(l, t.reason) == t.keeps);
    // The same answer once this start is recorded
    BootLog after = l;
    boot_log_start(after, t.reason, build_a, 0);
    CHECK(boot_log_panel_off(after, t.reason) == t.keeps);
    boot_log_panel(l, true);
    CHECK(!boot_log_panel_off(l, t.reason));
  }
}

// Every reset reason the chip can give lands somewhere, and the keys are the
// ones the device page names (RESTARTS in app.js).
static void test_restart_reasons() {
  CHECK(classify_restart(kResetUnknown, false, false) == Restart::OTHER);
  CHECK(classify_restart(kResetSdio, false, false) == Restart::OTHER);
  CHECK(classify_restart(kResetEfuse, false, false) == Restart::OTHER);
  CHECK(classify_restart(kResetJtag, false, false) == Restart::USB);
  CHECK(classify_restart(-1, true, true) == Restart::OTHER);
  // The restart mark only tells a software reset or the S3's stray watchdog
  // apart. A crash, a hang or a power dip on the way down is still one, and
  // power on is power on.
  CHECK(classify_restart(kResetPanic, true, true) == Restart::CRASH);
  CHECK(classify_restart(kResetIntWdt, true, false) == Restart::WATCHDOG);
  CHECK(classify_restart(kResetBrownout, true, false) == Restart::BROWNOUT);
  CHECK(classify_restart(kResetPowerGlitch, true, true) == Restart::BROWNOUT);
  CHECK(classify_restart(kResetPowerOn, true, true) == Restart::POWER);
  CHECK(classify_restart(kResetUsb, true, false) == Restart::USB);
  // Unmarked, a new build is no update: the firmware didn't ask for it.
  CHECK(classify_restart(kResetSoftware, false, true) == Restart::RESTART);
  CHECK(classify_restart(kResetWdt, false, true) == Restart::WATCHDOG);
  // Only a crash, a hang or a power dip is kept as the last fault.
  for (uint8_t r = 0; r <= (uint8_t) Restart::OTHER; r++) {
    const Restart k = (Restart) r;
    CHECK_EQ(restart_is_fault(k), k == Restart::CRASH || k == Restart::WATCHDOG || k == Restart::BROWNOUT);
  }
  const char *keys[] = {"none", "power", "restart", "update", "crash", "watchdog", "brownout", "usb", "other"};
  for (uint8_t r = 0; r <= (uint8_t) Restart::OTHER; r++)
    CHECK_EQ(std::string(restart_key((Restart) r)), std::string(keys[r]));
  // A sealed log is valid only with a fault this firmware knows.
  BootLog log{};
  log.magic = kBootLogMagic;
  log.fault = (uint8_t) Restart::OTHER;
  boot_log_seal(log);
  CHECK(boot_log_valid(log));
  log.fault = (uint8_t) Restart::OTHER + 1;
  boot_log_seal(log);
  CHECK(!boot_log_valid(log));
}

static void test_crash_save() {
  using namespace esphome::crash_report;
  CHECK(save_for_start(kResetPanic, false) == Save::REPORT);
  CHECK(save_for_start(kResetPanic, true) == Save::REPORT);  // a crash on the way down is still one
  CHECK(save_for_start(kResetTaskWdt, true) == Save::REPORT);
  CHECK(save_for_start(kResetIntWdt, false) == Save::REPORT);
  CHECK(save_for_start(kResetWdt, false) == Save::REPORT);
  // The owner's Reboot or an update that came back as the RTC watchdog.
  CHECK(save_for_start(kResetWdt, true) == Save::NOTHING);
  CHECK(save_for_start(kResetBrownout, false) == Save::REASON);
  CHECK(save_for_start(kResetBrownout, true) == Save::REASON);
  CHECK(save_for_start(kResetPowerOn, false) == Save::NOTHING);
  CHECK(save_for_start(kResetSoftware, true) == Save::NOTHING);
  CHECK(save_for_start(kResetUsb, false) == Save::NOTHING);
  // The crash report saves exactly the starts the health block calls a
  // fault (health.h), for every reason the S3 gives (up to kResetEfuse).
  for (int reason = kResetUnknown; reason <= kResetEfuse; reason++) {
    for (int planned = 0; planned < 2; planned++) {
      const bool saves = save_for_start(reason, planned != 0) != Save::NOTHING;
      const bool fault = restart_is_fault(classify_restart(reason, planned != 0, false));
      if (saves != fault)
        printf("  reason %d planned %d: crash report %d, health %d\n", reason, planned, (int) saves, (int) fault);
      CHECK(saves == fault);
    }
  }
  // The time saved is the start's, also when the clock comes minutes later.
  const int64_t now = 1792000000;  // 2026-10-16
  CHECK_EQ(boot_time(now, 2), (uint32_t) (now - 2));
  CHECK_EQ(boot_time(now + 3600, 3600), (uint32_t) now);
  CHECK_EQ(boot_time(1000, 5), 0u);  // no clock yet
  CHECK_EQ(boot_time(CLOCK_VALID - 1, 0), 0u);
}

static void test_heat_guard() {
  HeatGuard g;
  uint32_t t = 1000;
  CHECK(!g.feed(NAN, t));
  CHECK(!g.feed(60.0f, t));
  CHECK_EQ((int) g.step, 0);
  // The first hot reading steps down at once, then one step per kHotStepMs.
  CHECK(g.feed(kHotC, t += 15000));
  CHECK_EQ((int) g.step, 1);
  CHECK(!g.feed(kHotC + 1, t += kHotStepMs - 1));
  CHECK(g.feed(kHotC + 1, t += 1));
  CHECK_EQ((int) g.step, 2);
  CHECK(g.feed(kHotC + 1, t += kHotStepMs));
  CHECK(!g.feed(kHotC + 1, t += kHotStepMs));  // already the dimmest
  CHECK_EQ((int) g.step, (int) kHeatSteps);
  // Between the two limits it holds, however long.
  CHECK(!g.feed(kCoolC + 1, t += 10 * kCoolStepMs));
  CHECK_EQ((int) g.step, (int) kHeatSteps);
  // Under kCoolC it waits a whole kCoolStepMs before each step back.
  CHECK(!g.feed(kCoolC - 1, t += 15000));
  CHECK(!g.feed(kCoolC - 1, t += kCoolStepMs - 15001));
  CHECK(g.feed(kCoolC - 1, t += 15001));
  CHECK_EQ((int) g.step, (int) kHeatSteps - 1);
  CHECK(!g.feed(kCoolC - 1, t += kCoolStepMs - 1));
  CHECK(g.feed(kCoolC - 1, t += 1));
  // Warm again in between restarts the wait.
  CHECK(!g.feed(kCoolC, t += kCoolStepMs));
  CHECK(!g.feed(kCoolC - 1, t += 15000));
  CHECK_EQ((int) g.step, 1);
  CHECK(g.feed(kCoolC - 1, t += kCoolStepMs));
  CHECK_EQ((int) g.step, 0);
  CHECK(!g.feed(20.0f, t += kCoolStepMs));
  // Past the floor it goes straight to the dimmest step.
  CHECK(g.feed(kHotFloorC, t += 15000));
  CHECK_EQ((int) g.step, (int) kHeatSteps);
  CHECK(g.last_c == kHotFloorC);
  // millis() wrapping doesn't stall it.
  HeatGuard w;
  uint32_t m = 0xFFFFFFFFu - 1000;
  CHECK(w.feed(kHotC, m));
  CHECK(w.feed(kHotC, m + kHotStepMs));
  CHECK_EQ((int) w.step, 2);
}

// The first cool reading landing on millis() == 0 (at the wrap) starts the
// cool wait there, the same as at any other moment: no step back up until it
// has read cool for a whole kCoolStepMs.
static void test_heat_guard_cool_at_zero() {
  HeatGuard g;
  const uint32_t hot_at = 0u - 6 * 60 * 1000;  // six minutes before the wrap
  CHECK(g.feed(kHotC, hot_at));
  CHECK_EQ((int) g.step, 1);
  CHECK(!g.feed(kCoolC - 1, 0));
  CHECK_EQ((int) g.step, 1);
  CHECK(!g.feed(kCoolC - 1, kCoolStepMs - 1));
  CHECK(g.feed(kCoolC - 1, kCoolStepMs));
  CHECK_EQ((int) g.step, 0);
}

static void test_power_log() {
  PowerLog log{};
  CHECK(!power_log_start(log, false));
  CHECK(power_log_start(log, true));
  CHECK_EQ(log.brownouts, 1u);
  CHECK_EQ((int) log.capped, 0);
  // A settled run ends the streak; the count stays.
  CHECK(power_log_settled(log));
  CHECK(!power_log_settled(log));
  CHECK(power_log_start(log, true));
  CHECK_EQ((int) log.capped, 0);
  // Two in a row cap it, and power cuts in between don't count either way.
  CHECK(!power_log_start(log, false));
  CHECK(power_log_start(log, true));
  CHECK_EQ((int) log.capped, 1);
  CHECK_EQ(log.brownouts, 3u);
  // Settling doesn't lift the cap; only the owner does.
  CHECK(power_log_settled(log));
  CHECK_EQ((int) log.capped, 1);
  CHECK(power_log_clear(log));
  CHECK(!power_log_clear(log));
  CHECK_EQ((int) log.capped, 0);
  CHECK_EQ(log.brownouts, 3u);
  // The streak doesn't wrap.
  log.streak = 255;
  power_log_start(log, true);
  CHECK_EQ((int) log.streak, 255);
}

static void test_guarded_brightness() {
  CHECK_EQ((int) guarded_brightness(128, 0, false), 128);
  CHECK_EQ((int) guarded_brightness(255, 0, false), 255);
  CHECK_EQ((int) guarded_brightness(200, 1, false), 140);
  CHECK_EQ((int) guarded_brightness(200, kHeatSteps, false), 50);
  CHECK_EQ((int) guarded_brightness(200, 9, false), 50);  // past the last step
  CHECK_EQ((int) guarded_brightness(200, 0, true), (int) kPowerCap);
  CHECK_EQ((int) guarded_brightness(40, 0, true), 40);  // already under the cap
  CHECK_EQ((int) guarded_brightness(255, kHeatSteps, true), (int) kPowerCap);
  CHECK_EQ((int) guarded_brightness(1, kHeatSteps, true), 1);  // never off
  CHECK(guard_mark(0, false) == GuardMark::NONE);
  CHECK(guard_mark(2, false) == GuardMark::HEAT);
  CHECK(guard_mark(2, true) == GuardMark::POWER);

  char buf[96];
  PowerLog log{};
  log.brownouts = 4;
  log.capped = 1;
  guard_json_keys(buf, sizeof(buf), 47.25f, 2, log);
  CHECK_EQ(std::string(buf), std::string(",\"temp\":47.2,\"heat\":2,\"brownouts\":4,\"power\":\"capped\""));
  log.capped = 0;
  guard_json_keys(buf, sizeof(buf), NAN, 0, log);
  CHECK_EQ(std::string(buf), std::string(",\"heat\":0,\"brownouts\":4,\"power\":\"ok\""));
}

// Full brightness at each heat step, the cap's edge, a panel turned off, and
// a missed temperature reading in the middle of a cool-down.
static void test_guard_steps() {
  const int full[kHeatSteps + 1] = {255, 179, 115, 64};
  for (uint8_t s = 0; s <= kHeatSteps; s++)
    CHECK_EQ((int) guarded_brightness(255, s, false), full[s]);
  CHECK_EQ((int) guarded_brightness(kPowerCap, 0, true), (int) kPowerCap);
  CHECK_EQ((int) guarded_brightness(kPowerCap + 1, 0, true), (int) kPowerCap);
  CHECK_EQ((int) guarded_brightness(0, kHeatSteps, true), 0);  // off stays off
  CHECK_EQ((int) guarded_brightness(2, kHeatSteps, false), 1);
  CHECK(guard_mark(0, true) == GuardMark::POWER);

  // A reading the sensor missed (NAN) neither restarts the cool-down nor
  // counts as warm.
  HeatGuard g;
  uint32_t t = 5000;
  CHECK(g.feed(kHotFloorC, t));
  CHECK_EQ((int) g.step, (int) kHeatSteps);
  t += kCoolStepMs;
  CHECK(!g.feed(kCoolC - 5, t));  // cool from here
  CHECK(!g.feed(NAN, t + kCoolStepMs / 2));
  CHECK(g.last_c == kCoolC - 5);
  CHECK(g.feed(kCoolC - 5, t + kCoolStepMs));
  CHECK_EQ((int) g.step, (int) kHeatSteps - 1);

  // The keys fit the buffer guard.h sets for health_json_, cold or hot.
  char buf[kGuardJsonSize];
  PowerLog log{};
  log.brownouts = 0xFFFFFFFFu;
  log.capped = 1;
  int n = guard_json_keys(buf, sizeof(buf), -40.0f, kHeatSteps, log);
  CHECK(n > 0 && n < (int) sizeof(buf));
  CHECK_EQ(std::string(buf), std::string(",\"temp\":-40.0,\"heat\":3,\"brownouts\":4294967295,\"power\":\"capped\""));
  n = guard_json_keys(buf, sizeof(buf), 125.0f, 0, log);
  CHECK(n > 0 && n < (int) sizeof(buf));
}

// JSON has no inf or nan, so a reading that is neither a number nor finite
// leaves temp out like no reading at all, and the state document stays JSON.
static void test_guard_json_finite() {
  char buf[kGuardJsonSize];
  PowerLog log{};
  const std::string no_temp = ",\"heat\":3,\"brownouts\":0,\"power\":\"ok\"";
  for (float c : {INFINITY, -INFINITY, NAN}) {
    int n = guard_json_keys(buf, sizeof(buf), c, kHeatSteps, log);
    CHECK(n > 0 && n < (int) sizeof(buf));
    CHECK_EQ(std::string(buf), no_temp);
  }
  guard_json_keys(buf, sizeof(buf), 0.0f, kHeatSteps, log);
  CHECK_EQ(std::string(buf), std::string(",\"temp\":0.0") + no_temp);
}

static void test_wifi_history() {
  CHECK(wifi_cause(200) == WifiCause::SIGNAL);  // beacon timeout
  CHECK(wifi_cause(3) == WifiCause::ROUTER);    // deauth from the router
  CHECK(wifi_cause(206) == WifiCause::ROUTER);  // the router restarted
  CHECK(wifi_cause(15) == WifiCause::PASSWORD);
  CHECK(wifi_cause(207) == WifiCause::ROAM);
  CHECK(wifi_cause(8) == WifiCause::PANEL);
  CHECK(wifi_cause(1) == WifiCause::OTHER);
  CHECK_EQ(std::string(wifi_cause_key(WifiCause::PASSWORD)), std::string("password"));

  static int8_t rssi[kWifiMinutes];
  static WifiDrop drops[kWifiDrops];

  // No buffers (no PSRAM): no history, only the total.
  WifiHistory none;
  none.sample(0, true, -60);
  none.up(0);
  none.down(10, WifiCause::SIGNAL);
  none.up(15);
  CHECK_EQ(none.json(20, true, -60), std::string("{\"rssi\":-60,\"step\":300,\"hist\":[],\"weak\":false,"
                                                 "\"drops\":1,\"day\":0,\"causes\":{}}"));

  // A panel that drops all the time still answers whole JSON.
  {
    static int8_t r2[kWifiMinutes];
    static WifiDrop d2[kWifiDrops];
    WifiHistory flap;
    flap.attach(r2, d2);
    for (uint32_t i = 0; i < 1000000; i++) {
      flap.up(i * 2);
      flap.down(i * 2 + 1, WifiCause::OTHER);
    }
    std::string fj = flap.json(2000000, false, -127);
    CHECK(fj.find("\"weak\":false,\"drops\":1000000,\"day\":64,\"causes\":{\"other\":64},\"last\":\"other\",\"last_ago\":1}") !=
          std::string::npos);
    CHECK(fj.back() == '}');
  }

  // A minute keeps the mean of its readings; a minute off Wi-Fi keeps 0.
  WifiHistory h;
  h.attach(rssi, drops);
  h.up(0);
  h.sample(0, true, -60);
  h.sample(10, true, -62);
  h.sample(20, true, -65);
  CHECK_EQ(h.minutes(), 0u);
  h.sample(60, false, -127);
  CHECK_EQ(h.minutes(), 1u);
  CHECK_EQ((int) rssi[0], -62);
  h.sample(120, true, -70);
  CHECK_EQ((int) rssi[1], 0);
  CHECK_EQ(h.json(130, false, -127), std::string("{\"step\":300,\"hist\":[-62],\"weak\":false,"
                                                  "\"drops\":0,\"day\":0,\"causes\":{}}"));

  // A loop that stalled past several minutes fills them in as off Wi-Fi.
  h.sample(400, true, -70);
  CHECK_EQ(h.minutes(), 6u);
  CHECK_EQ((int) rssi[2], -70);
  CHECK_EQ((int) rssi[3], 0);
  // Points end at the newest minute: [-62] then [off, -70, off, off, off]
  CHECK(h.json(400, true, -70).find("\"hist\":[-62,-70]") != std::string::npos);

  // Drops: the cause, how long it lasted, and the panel leaving on purpose
  // or a roam not counted as trouble.
  h.down(1000, WifiCause::SIGNAL);
  std::string j = h.json(1010, false, -127);
  CHECK(j.find("\"drops\":1,\"day\":1,\"causes\":{\"signal\":1},\"last\":\"signal\",\"last_ago\":10}") !=
        std::string::npos);
  h.up(1042);
  CHECK(h.json(1100, true, -60).find("\"last_ago\":100,\"last_down\":42}") != std::string::npos);
  h.up(1050);  // already up
  CHECK(h.json(1100, true, -60).find("\"last_down\":42}") != std::string::npos);
  h.down(1200, WifiCause::PANEL);
  h.up(1210);
  h.down(1300, WifiCause::ROAM);
  h.up(1301);
  h.down(1400, WifiCause::ROUTER);
  h.down(1401, WifiCause::SIGNAL);  // already down: the first cause stands
  h.up(1460);
  CHECK_EQ(h.total(), 2u);
  j = h.json(1500, true, -60);
  CHECK(j.find("\"drops\":2,\"day\":2,\"causes\":{\"signal\":1,\"router\":1,\"roam\":1},"
               "\"last\":\"router\",\"last_ago\":100,\"last_down\":60}") != std::string::npos);
  // A day later the drops are history: still in the total, out of the day.
  j = h.json(1400 + 24 * 3600, true, -60);
  CHECK(j.find("\"drops\":2,\"day\":0,\"causes\":{},\"last\":\"router\"") != std::string::npos);

  // The weak-signal hint: a median under -75 dBm over the last half hour,
  // from at least ten minutes on Wi-Fi.
  WifiHistory w;
  w.attach(rssi, drops);
  uint32_t t = 0;
  // n minutes of one reading each, then a reading-less sample that closes
  // the last of them
  auto run = [&](int n, bool on, int8_t v) {
    for (int m = 0; m < n; m++, t += 60)
      w.sample(t, on, v);
    w.sample(t, false, -127);
  };
  run(9, true, -80);
  CHECK(!w.weak());  // nine minutes so far
  run(1, true, -80);
  CHECK(w.weak());
  run(9, true, -60);
  CHECK(w.weak());  // 10 weak of 19
  run(2, true, -60);
  CHECK(!w.weak());  // 10 weak of 21
  run(30, true, -60);
  CHECK(!w.weak());
  run(25, false, -127);
  run(5, true, -80);
  CHECK(!w.weak());  // five readings in the last half hour: too few to say
  run(30, false, -127);
  CHECK(!w.weak());  // off Wi-Fi: no readings, no hint
  CHECK(w.json(t, false, -127).find("-80,null,null,null,null,null,null]") != std::string::npos);

  // The ring holds a day: after 25 hours the JSON has 288 points.
  WifiHistory d;
  d.attach(rssi, drops);
  for (uint32_t m = 0; m <= 25 * 60; m++)
    d.sample(m * 60, true, (int8_t) (m < 24 * 60 ? -50 : -77));
  CHECK_EQ(d.minutes(), 25u * 60);
  j = d.json(25 * 3600, true, -77);
  size_t points = 1;
  for (char c : j.substr(j.find("\"hist\":["), j.find(']') - j.find("\"hist\":[")))
    if (c == ',')
      points++;
  CHECK_EQ(points, (size_t) (kWifiMinutes / kWifiStep));
  CHECK(j.find(",-77]") != std::string::npos);
  CHECK(d.weak());
}

// Each ESP-IDF disconnect reason wifi_cause() names, and the keys the device
// page reads (WIFI_CAUSES in app.js).
static void test_wifi_causes() {
  const int signal[] = {200, 201, 205, 209, 212, 34, 39};
  const int router[] = {2, 3, 4, 5, 6, 7, 47, 206};
  const int password[] = {14, 15, 16, 23, 202, 204};
  for (int r : signal)
    CHECK(wifi_cause(r) == WifiCause::SIGNAL);
  for (int r : router)
    CHECK(wifi_cause(r) == WifiCause::ROUTER);
  for (int r : password)
    CHECK(wifi_cause(r) == WifiCause::PASSWORD);
  CHECK(wifi_cause(12) == WifiCause::ROAM);
  CHECK(wifi_cause(207) == WifiCause::ROAM);
  CHECK(wifi_cause(8) == WifiCause::PANEL);
  // A link lost with no disconnect event comes in as 0.
  CHECK(wifi_cause(0) == WifiCause::OTHER);
  CHECK(wifi_cause(-1) == WifiCause::OTHER);
  CHECK(wifi_cause(203) == WifiCause::OTHER);  // ASSOC_FAIL
  const char *keys[] = {"signal", "router", "password", "roam", "other", "panel"};
  for (uint8_t c = 0; c <= (uint8_t) WifiCause::PANEL; c++)
    CHECK_EQ(std::string(wifi_cause_key((WifiCause) c)), std::string(keys[c]));
  CHECK_EQ((int) kWifiCauses, (int) WifiCause::PANEL);  // the counted ones come before PANEL
}

// Night hours: start included, end excluded, wrapping midnight.
static void test_idle_night_window() {
  const int ten_pm = 22 * 60, seven_am = 7 * 60;
  CHECK(in_night(ten_pm, ten_pm, seven_am));
  CHECK(in_night(23 * 60 + 59, ten_pm, seven_am));
  CHECK(in_night(0, ten_pm, seven_am));  // minute 0 is midnight
  CHECK(in_night(seven_am - 1, ten_pm, seven_am));
  CHECK(!in_night(seven_am, ten_pm, seven_am));
  CHECK(!in_night(12 * 60, ten_pm, seven_am));
  CHECK(!in_night(ten_pm - 1, ten_pm, seven_am));
  // Inside one day: 1 AM to 6 AM
  CHECK(in_night(60, 60, 360));
  CHECK(in_night(359, 60, 360));
  CHECK(!in_night(360, 60, 360));
  CHECK(!in_night(59, 60, 360));
  CHECK(!in_night(23 * 60, 60, 360));
  // Equal start and end means no night, not all day.
  for (int m = 0; m < kDayMinutes; m += 37)
    CHECK(!in_night(m, 600, 600));
  // 10 PM to 7 AM is nine hours.
  int night = 0;
  for (int m = 0; m < kDayMinutes; m++)
    night += in_night(m, ten_pm, seven_am) ? 1 : 0;
  CHECK_EQ(night, 9 * 60);
  // From the last minute of the day to the first.
  CHECK(in_night(23 * 60 + 59, 23 * 60 + 59, 0));
  CHECK(!in_night(0, 23 * 60 + 59, 0));
}

static void test_idle_hhmm() {
  CHECK_EQ(parse_hhmm("22:00"), 22 * 60);
  CHECK_EQ(parse_hhmm("07:05"), 7 * 60 + 5);
  CHECK_EQ(parse_hhmm("7:05"), 7 * 60 + 5);
  CHECK_EQ(parse_hhmm("00:00"), 0);
  CHECK_EQ(parse_hhmm("23:59"), 23 * 60 + 59);
  CHECK_EQ(parse_hhmm("24:00"), -1);
  CHECK_EQ(parse_hhmm("12:60"), -1);
  CHECK_EQ(parse_hhmm("1200"), -1);
  CHECK_EQ(parse_hhmm(""), -1);
  CHECK_EQ(parse_hhmm(":30"), -1);
  CHECK_EQ(parse_hhmm("1:5"), -1);
  CHECK_EQ(parse_hhmm("001:00"), -1);
  CHECK_EQ(parse_hhmm("ab:cd"), -1);
  CHECK_EQ(parse_hhmm("-1:00"), -1);
  CHECK_EQ(parse_hhmm("10:00 PM"), -1);
  CHECK_EQ(clock_hhmm(7 * 60 + 5), std::string("07:05"));
  CHECK_EQ(clock_hhmm(22 * 60), std::string("22:00"));
  CHECK_EQ(clock_hhmm(kDayMinutes), std::string("00:00"));
  CHECK_EQ(clock_hhmm(-5), std::string("00:00"));
  for (int m = 0; m < kDayMinutes; m += 7)
    CHECK_EQ(parse_hhmm(clock_hhmm(m)), m);
}

// A night brightness change holds until the night hours end.
static void test_idle_night_override() {
  NightOverride o;
  o.update(true, false);
  o.brightness_changed(false);  // in the day: nothing to hold
  CHECK(!o.on);
  o.update(true, true);  // 10 PM, night
  CHECK(!o.on);
  o.brightness_changed(true);
  CHECK(o.on);
  o.update(true, true);
  CHECK(o.on);
  // Time briefly unknown: the owner's change still holds.
  o.update(false, false);
  CHECK(o.on);
  o.update(true, true);
  CHECK(o.on);
  // 7 AM ends it; next night starts fresh.
  o.update(true, false);
  CHECK(!o.on);
  o.update(true, true);
  CHECK(!o.on);
  // Night ending while time was unknown ends it too.
  o.brightness_changed(true);
  o.update(false, false);
  o.update(true, false);
  CHECK(!o.on);
  // A restart at night drops the change.
  NightOverride boot;
  boot.update(true, true);
  CHECK(!boot.on);
}

static void test_auto_update() {
  CHECK(version_newer("2026.10.0", "1.5.5"));
  CHECK(version_newer("1.5.6", "1.5.5"));
  CHECK(version_newer("1.10.0", "1.9.9"));
  CHECK(version_newer("2026.10.1", "2026.10.0"));
  CHECK(!version_newer("1.5.5", "1.5.5"));
  CHECK(!version_newer("1.5.5", "2026.10.0"));  // a test build ahead of the release
  CHECK(!version_newer("", "1.5.5"));
  CHECK(!version_newer("v1.5.6", "1.5.5"));
  CHECK(version_newer("1.5.5.1", "1.5.5"));
  CHECK(!version_newer("1.5.5-beta", "1.5.5"));

  CHECK(auto_update_slot(0, 0) == 0);
  CHECK(auto_update_slot(0xA9, 0x94) == (0xA994 % 60));
  for (int i = 0; i < 256; i++)
    CHECK(auto_update_slot(0x12, (uint8_t) i) < kAutoUpdateSpreadMinutes);
  CHECK(auto_update_day(2026, 286) != auto_update_day(2026, 287));
  CHECK(auto_update_day(2026, 365) != auto_update_day(2027, 1));

  // 3:20 AM, slot minute 15, tonight's read done, a newer release out
  AutoUpdateInputs in;
  in.enabled = true;
  in.clock_valid = true;
  in.hour = 3;
  in.minute = 20;
  in.today = auto_update_day(2026, 286);
  in.tried_day = auto_update_day(2026, 280);
  in.checked_day = in.today;
  in.slot = 15;
  in.check_done = true;
  in.available = true;
  in.newer = true;
  CHECK(auto_update_step(in) == AutoUpdateStep::INSTALL);

  AutoUpdateInputs t = in;
  t.enabled = false;  // off: nothing, ever
  CHECK(auto_update_step(t) == AutoUpdateStep::IDLE);
  t = in;
  t.clock_valid = false;
  CHECK(auto_update_step(t) == AutoUpdateStep::IDLE);
  t = in;
  t.tried_day = in.today;  // tried tonight already (failed, or cut off)
  CHECK(auto_update_step(t) == AutoUpdateStep::IDLE);
  t.today = auto_update_day(2026, 287);  // the next night it goes again
  t.checked_day = t.today;
  CHECK(auto_update_step(t) == AutoUpdateStep::INSTALL);
  t = in;
  t.minute = 14;  // before this panel's minute
  CHECK(auto_update_step(t) == AutoUpdateStep::IDLE);
  t = in;
  t.hour = 2;
  t.minute = 59;
  CHECK(auto_update_step(t) == AutoUpdateStep::IDLE);
  t.hour = 4;  // the second hour still counts
  t.minute = 59;
  CHECK(auto_update_step(t) == AutoUpdateStep::INSTALL);
  t.hour = 5;
  t.minute = 0;
  CHECK(auto_update_step(t) == AutoUpdateStep::IDLE);
  t.hour = 15;  // 3 PM is not 3 AM
  t.minute = 30;
  CHECK(auto_update_step(t) == AutoUpdateStep::IDLE);
  t = in;
  t.checked_day = auto_update_day(2026, 285);  // not read tonight yet
  CHECK(auto_update_step(t) == AutoUpdateStep::CHECK);
  t = in;
  t.check_done = false;  // read still out
  CHECK(auto_update_step(t) == AutoUpdateStep::IDLE);
  t = in;
  t.available = false;
  CHECK(auto_update_step(t) == AutoUpdateStep::IDLE);
  t = in;
  t.newer = false;  // a different version, but not a newer one
  CHECK(auto_update_step(t) == AutoUpdateStep::IDLE);

  // Daylight saving in a zone that changes at 3 or 4 AM. Spring forward
  // skips 3:00 to 3:59: a panel whose minute was in it still goes at 4:00.
  t = in;
  t.slot = 59;
  t.checked_day = auto_update_day(2026, 285);
  t.hour = 4;
  t.minute = 0;
  CHECK(auto_update_step(t) == AutoUpdateStep::CHECK);
  // Fall back repeats an hour: the try counts for the date, so the second
  // pass through 3 AM installs nothing.
  t = in;
  CHECK(auto_update_step(t) == AutoUpdateStep::INSTALL);
  t.tried_day = t.today;
  t.hour = 3;
  t.minute = 30;
  CHECK(auto_update_step(t) == AutoUpdateStep::IDLE);
  // New Year: a try on December 31 leaves January 1 its own night.
  t = in;
  t.tried_day = auto_update_day(2026, 365);
  t.today = auto_update_day(2027, 1);
  t.checked_day = t.today;
  CHECK(auto_update_step(t) == AutoUpdateStep::INSTALL);
  t.tried_day = auto_update_day(2028, 366);  // a leap year's last night
  t.today = auto_update_day(2029, 1);
  t.checked_day = t.today;
  CHECK(auto_update_step(t) == AutoUpdateStep::INSTALL);

  // Beta channel versions: betas order by their build number after "-beta.",
  // and all come before the release they lead up to.
  CHECK(version_newer("2026.10.0-beta.813", "2026.10.0-beta.812"));
  CHECK(!version_newer("2026.10.0-beta.812", "2026.10.0-beta.812"));
  CHECK(!version_newer("2026.10.0-beta.811", "2026.10.0-beta.812"));
  CHECK(!version_newer("2026.10.1-beta.812", "2026.10.1"));  // a panel on the release skips its betas
  CHECK(version_newer("2026.10.1", "2026.10.1-beta.812"));  // Follow beta off: the release replaces its beta
  CHECK(version_newer("2026.10.1", "2026.10.1-beta.999999999"));
  CHECK(version_newer("2026.10.1-beta.1", "2026.10.0"));  // the next release's first beta
  CHECK(!version_newer("2026.10.0", "2026.10.1-beta.1"));
  CHECK(version_newer("2026.10.1-beta.1", "2026.10.1-beta.0"));  // a bar panel flashed from a dev build
  CHECK(!version_newer("2026.10.1-beta.0", "2026.10.1"));  // "-beta.0" still comes before the release
  CHECK(version_newer("2026.10.1-beta.900", "2026.10.0-beta.950"));
  CHECK(version_newer("2026.10.1-beta.900", "2026.10.0"));
  CHECK(version_newer("2026.10-beta.2", "2026.10.0-beta.1"));  // a missing part is still 0
  CHECK(!version_newer("2026.10.1-beta", "2026.10.1"));  // no dot: not the beta tag, so ignored
  CHECK(!version_newer("2026.10.1", "2026.10.1-rc.1"));  // only "-beta." marks a beta
  CHECK(!version_newer("2026.10.1-rc.1", "2026.10.1"));
  CHECK(!version_newer("1.5.5.1-beta.3", "1.5.5.1"));  // the tag also follows a fourth part
  CHECK(version_newer("1.5.5.1", "1.5.5.1-beta.3"));
  CHECK(version_newer("2026.10.0-beta.1000", "2026.10.0-beta.999"));
  CHECK(!version_newer("2026.10.0-beta.", "2026.10.0"));
  CHECK(!version_newer("2026.10.0-dev", "2026.10.0"));
  // Malformed: a number must be plain digits, right after its separator.
  CHECK(!version_newer("2026.+11.0", "2026.10.0"));
  CHECK(!version_newer("2026. 11.0", "2026.10.0"));
  CHECK(!version_newer("2026..1", "2026.0.0"));
  CHECK(!version_newer("2026.10.0-beta.+5", "2026.10.0"));
  CHECK(!version_newer("2026.10.0-beta. 5", "2026.10.0"));
  CHECK(!version_newer("2026.10.1.", "2026.10.0"));
  CHECK(!version_newer("2026.10.0-beta.1234567890", "2026.10.0-beta.5"));
  CHECK(!version_newer("2026.10.1", "2026.-10.0"));  // or the panel's own
  CHECK(version_newer("2026.10.0-beta.123456789", "2026.10.0-beta.5"));
  CHECK(version_newer("2026.10.1", "2026.10.0-dev"));  // a bench build's suffix still ends the numbers
  CHECK(!version_newer("2026.10.0", "2026.10.1-dev"));

  // A release that rolled back here: skipped every night.
  t = in;
  t.failed = true;
  CHECK(auto_update_step(t) == AutoUpdateStep::SKIP_FAILED);
  t.today = auto_update_day(2026, 293);  // a week later, still skipped
  t.checked_day = t.today;
  CHECK(auto_update_step(t) == AutoUpdateStep::SKIP_FAILED);
  t.check_done = false;  // nothing to say before tonight's read is back
  CHECK(auto_update_step(t) == AutoUpdateStep::IDLE);
}

// Versions with a part missing or a fifth part
// and a panel whose minute is the last of the first hour.
static void test_auto_update_edges() {
  CHECK(version_newer("2026.10.1", "2026.10"));  // a missing part counts as 0
  CHECK(!version_newer("2026.10", "2026.10.0"));
  CHECK(!version_newer("2026.10.0", "2026.10"));
  CHECK(version_newer("2026.010.0", "2026.9.0"));  // parts are numbers, not text
  CHECK(version_newer("10.0.0", "9.99.99"));
  CHECK(!version_newer("1.5.6", "v1.5.5"));  // a running version that isn't a number never updates
  CHECK(!version_newer("1.5.5.1.1", "1.5.5.1"));  // four parts are compared, no more


  CHECK_EQ(auto_update_slot(0xFF, 0xFF), 0xFFFF % kAutoUpdateSpreadMinutes);
  AutoUpdateInputs in;
  in.enabled = true;
  in.clock_valid = true;
  in.today = auto_update_day(2026, 300);
  in.tried_day = auto_update_day(2026, 299);
  in.checked_day = in.today;
  in.check_done = true;
  in.available = true;
  in.newer = true;
  in.slot = kAutoUpdateSpreadMinutes - 1;
  in.hour = kAutoUpdateStartHour;
  in.minute = 58;
  CHECK(auto_update_step(in) == AutoUpdateStep::IDLE);
  in.minute = 59;
  CHECK(auto_update_step(in) == AutoUpdateStep::INSTALL);
  in.hour = kAutoUpdateEndHour - 1;
  in.minute = 0;
  CHECK(auto_update_step(in) == AutoUpdateStep::INSTALL);
  in.slot = 0;
  in.hour = kAutoUpdateStartHour;
  CHECK(auto_update_step(in) == AutoUpdateStep::INSTALL);
  in.hour = kAutoUpdateStartHour - 1;
  in.minute = 59;
  CHECK(auto_update_step(in) == AutoUpdateStep::IDLE);
}

// A release waits a night before installing on its own.
static void test_auto_update_new_release() {
  CHECK(offer_from_beta("2026.11.7-beta.20"));
  CHECK(!offer_from_beta("2026.11.6"));
  CHECK(!offer_from_beta(""));
  CHECK_EQ(kAutoUpdateNightShiftHours, 19);  // 4:59 AM stays that day, 5 AM moves on

  const int32_t n1 = auto_update_day(2026, 319);
  const int32_t n2 = auto_update_day(2026, 320);
  UpdateSeen s{};
  CHECK(!update_seen_tonight(s, "2026.11.6", n1));  // nothing noted yet
  CHECK(update_seen_note(s, "2026.11.6", n1));
  CHECK(!update_seen_note(s, "2026.11.6", n2));  // the first night sticks
  CHECK(update_seen_tonight(s, "2026.11.6", n1));
  CHECK(!update_seen_tonight(s, "2026.11.6", n2));
  CHECK(!update_seen_tonight(s, "2026.11.7", n1));  // a different release
  CHECK(update_seen_note(s, "2026.11.7", n2));  // a newer one starts over
  CHECK(update_seen_tonight(s, "2026.11.7", n2));
  CHECK(!update_seen_note(s, "", n2));
  CHECK(!update_seen_note(s, "2026.11.8-beta.3", n2));  // betas don't wait
  CHECK(!update_seen_tonight(s, "2026.11.8-beta.3", n2));
  CHECK_EQ(std::string(s.version), std::string("2026.11.7"));
  // Too long for the record: noted only once.
  const std::string longer = "2026.11.7.1234567890123456789";
  CHECK(update_seen_note(s, longer, n1));
  CHECK(!update_seen_note(s, longer, n2));
  CHECK(update_seen_tonight(s, longer, n1));
  // Flash can hold anything; the record still ends.
  memset(&s, 'x', sizeof(s));
  CHECK(!update_seen_tonight(s, "2026.11.6", n1));
  CHECK(update_seen_note(s, "2026.11.6", n1));
  CHECK(update_seen_tonight(s, "2026.11.6", n1));

  // 3:20 AM, first seen tonight: waits a night.
  AutoUpdateInputs in;
  in.enabled = true;
  in.clock_valid = true;
  in.hour = 3;
  in.minute = 20;
  in.today = n1;
  in.tried_day = auto_update_day(2026, 300);
  in.checked_day = in.today;
  in.check_done = true;
  in.available = true;
  in.newer = true;
  in.fresh = true;
  CHECK(auto_update_step(in) == AutoUpdateStep::WAIT_NEW);
  AutoUpdateInputs t = in;
  t.failed = true;  // rolled back here: still skipped
  CHECK(auto_update_step(t) == AutoUpdateStep::SKIP_FAILED);
  t = in;
  t.check_done = false;
  CHECK(auto_update_step(t) == AutoUpdateStep::IDLE);
  t = in;
  t.hour = 15;  // outside the window, nothing
  CHECK(auto_update_step(t) == AutoUpdateStep::IDLE);
  t = in;
  t.today = n2;  // the next night it installs
  t.checked_day = n2;
  t.fresh = false;
  CHECK(auto_update_step(t) == AutoUpdateStep::INSTALL);
}

static void test_health_json() {
  Health h{};
  h.uptime_s = 7260;
  h.start = Restart::RESTART;
  h.boots = 3;
  h.fault = Restart::BROWNOUT;
  h.fault_ago = 9000;
  h.heap_kb = 143.24f;
  h.block_kb = 40.0f;
  h.psram_kb = 4100.5f;
  h.wifi = true;
  h.rssi = -58;
  h.version = "2026.10.0";
  h.built = 1792285260;  // 2026-10-18 1:01 AM UTC
  h.channel = "beta";
  char buf[512];
  int n = health_json(buf, sizeof(buf), h);
  CHECK(n > 0 && n < (int) sizeof(buf));
  CHECK_EQ(std::string(buf),
           std::string("{\"up\":7260,\"start\":\"restart\",\"boots\":3,\"fault\":\"brownout\",\"fault_ago\":9000,"
                       "\"heap_kb\":143.2,\"block_kb\":40.0,\"psram_kb\":4100.5,\"rssi\":-58,"
                       "\"version\":\"2026.10.0\",\"built\":1792285260,"
                       "\"channel\":\"beta\"}"));
  // Parses, and the optional keys go when they mean nothing.
  JsonDocument doc;
  CHECK(!deserializeJson(doc, buf));
  CHECK_EQ(doc["rssi"].as<int>(), -58);
  h.fault_ago = -1;
  h.wifi = false;
  health_json(buf, sizeof(buf), h);
  doc.clear();
  CHECK(!deserializeJson(doc, buf));
  CHECK_EQ(std::string(doc["fault"].as<const char *>()), std::string("brownout"));
  CHECK(doc["fault_ago"].isNull());
  CHECK(doc["rssi"].isNull());
  h.fault = Restart::NONE;
  health_json(buf, sizeof(buf), h);
  doc.clear();
  CHECK(!deserializeJson(doc, buf));
  CHECK(doc["fault"].isNull());

  // The longest it gets fits the firmware's buffer: every optional key, the
  // widest numbers each field can hold and a version as long as the crash report
  // keeps.
  h.uptime_s = INT64_MAX;
  h.start = Restart::WATCHDOG;
  h.boots = UINT32_MAX;
  h.fault = Restart::WATCHDOG;
  h.fault_ago = INT64_MAX;
  h.heap_kb = 512.0f;
  h.block_kb = 512.0f;
  h.psram_kb = 32768.0f;
  h.wifi = true;
  h.rssi = INT32_MIN;
  h.version = "2026.12.31-beta.1234567";
  h.built = INT64_MAX;
  h.channel = "stable";
  n = health_json(buf, sizeof(buf), h);
  CHECK(n > 0 && n < (int) kHealthJsonSize);
  doc.clear();
  CHECK(!deserializeJson(doc, buf));
  CHECK_EQ(std::string(doc["channel"].as<const char *>()), std::string("stable"));
  CHECK_EQ(doc["fault_ago"].as<int64_t>(), INT64_MAX);
  // Too small a buffer says so, as snprintf does.
  CHECK(health_json(buf, 64, h) >= 64);
}

// The crash handler's console line for one of its ESP_LOGE calls, as
// ESPHome's logger hands it to a log listener: color, header, text, reset.
static std::string crash_line(const std::string &text) {
  return "\033[1;31m[E][esp32.crash:439]: " + text + "\033[0m";
}

static size_t crash_feed(char *report, size_t size, size_t len, const std::string &line) {
  return esphome::crash_report::report_append(report, size, len, line.data(), line.size());
}

static void test_crash_capture() {
  using namespace esphome::crash_report;
  // What the crash handler logs for a fault on core 0, with the other core's
  // backtrace and the two addr2line hints (ESPHome 2026.10).
  const char *lines[] = {
      "*** CRASH DETECTED ON PREVIOUS BOOT ***",
      "  Reason: Fault - LoadProhibited (cause 28)",
      "  Crashed core: 0",
      "  PC:  0x40055EBF  (fault location)",
      "  EXCVADDR: 0x00000008  (faulting address)",
      "  BT0: 0x40386CDF  (backtrace)",
      "  BT1: 0x421736DD  (backtrace)",
      "  Other core (1) backtrace:",
      "  BT0: 0x4038665D  (backtrace)",
      "Use: addr2line -pfiaC -e firmware.elf 0x40055EBF 0x40386CDF 0x421736DD",
      "Other core: addr2line -pfiaC -e firmware.elf 0x4038665D",
  };
  char report[REPORT_SIZE];
  report[0] = '\0';
  size_t len = 0;
  for (const char *l : lines)
    len = crash_feed(report, sizeof(report), len, crash_line(l));
  // The text of each line, one per line, without the hints; the same text
  // scripts/crash_report.py --selftest reads.
  const std::string want =
      "*** CRASH DETECTED ON PREVIOUS BOOT ***\n"
      "  Reason: Fault - LoadProhibited (cause 28)\n"
      "  Crashed core: 0\n"
      "  PC:  0x40055EBF  (fault location)\n"
      "  EXCVADDR: 0x00000008  (faulting address)\n"
      "  BT0: 0x40386CDF  (backtrace)\n"
      "  BT1: 0x421736DD  (backtrace)\n"
      "  Other core (1) backtrace:\n"
      "  BT0: 0x4038665D  (backtrace)\n";
  CHECK_EQ(std::string(report), want);
  CHECK_EQ(len, want.size());

  // A line without the header's ": " is not one of the handler's; one
  // without the color reset keeps all its text.
  len = crash_feed(report, sizeof(report), len, "no header here\033[0m");
  CHECK_EQ(len, want.size());
  len = crash_feed(report, sizeof(report), len, "[E][esp32.crash:1]: plain");
  CHECK_EQ(std::string(report), want + "plain\n");

  // The longest report the handler writes still fits: the longest reason,
  // a faulting address and 16 backtrace addresses for each core.
  std::string full = crash_line("*** CRASH DETECTED ON PREVIOUS BOOT ***");
  len = 0;
  len = crash_feed(report, sizeof(report), len, full);
  len = crash_feed(report, sizeof(report), len,
                   crash_line("  Reason: Debug exception - Interrupt wdt timeout on CPU0 (cause 63)"));
  len = crash_feed(report, sizeof(report), len, crash_line("  Crashed core: 1"));
  len = crash_feed(report, sizeof(report), len, crash_line("  PC:  0x40055EBF  (fault location)"));
  len = crash_feed(report, sizeof(report), len, crash_line("  EXCVADDR: 0x3FCEBF00  (faulting address)"));
  for (int core = 0; core < 2; core++) {
    if (core == 1)
      len = crash_feed(report, sizeof(report), len, crash_line("  Other core (0) backtrace:"));
    for (int i = 0; i < 16; i++) {
      char bt[64];
      snprintf(bt, sizeof(bt), "  BT%d: 0x%08X  (backtrace)", i, 0x42000000u + i * 0x100u);
      len = crash_feed(report, sizeof(report), len, crash_line(bt));
    }
  }
  CHECK(len < REPORT_SIZE);
  const std::string last = "  BT15: 0x42000F00  (backtrace)\n";
  CHECK_EQ(std::string(report).substr(len - last.size()), last);

  // A line that doesn't fit is left out, and the report stays terminated.
  char small[64];
  small[0] = '\0';
  len = crash_feed(small, sizeof(small), 0, crash_line("*** CRASH DETECTED ON PREVIOUS BOOT ***"));
  len = crash_feed(small, sizeof(small), len, crash_line("  Reason: Abort"));
  CHECK_EQ(len, (size_t) 56);
  len = crash_feed(small, sizeof(small), len, crash_line("  Crashed core: 0"));
  CHECK_EQ(len, (size_t) 56);
  CHECK_EQ(std::string(small), std::string("*** CRASH DETECTED ON PREVIOUS BOOT ***\n  Reason: Abort\n"));

  // The starts that read the crash handler, and their names.
  CHECK(reset_crashed(kResetPanic) && reset_crashed(kResetIntWdt) && reset_crashed(kResetTaskWdt) &&
        reset_crashed(kResetWdt));
  CHECK(!reset_crashed(kResetPowerOn) && !reset_crashed(kResetSoftware) && !reset_crashed(kResetBrownout));
  CHECK_EQ(std::string(reason_name(kResetPanic)), std::string("crash"));
  CHECK_EQ(std::string(reason_name(kResetTaskWdt)), std::string("task watchdog"));
  CHECK_EQ(std::string(reason_name(kResetBrownout)), std::string("brownout"));
  CHECK_EQ(std::string(reason_name(kResetSoftware)), std::string("other"));
}

// Every byte of a panel_text() result is printable ASCII or part of a Latin-1
// character the fonts list (U+00A1 to U+00FF without the soft hyphen), the
// only glyphs the panel's fonts carry.
static bool panel_drawable(const std::string &s) {
  for (size_t i = 0; i < s.size(); i++) {
    const uint8_t c = (uint8_t) s[i];
    if (c >= 0x20 && c < 0x7F)
      continue;
    if ((c == 0xC2 || c == 0xC3) && i + 1 < s.size() && ((uint8_t) s[i + 1] & 0xC0) == 0x80) {
      if (c == 0xC2 && ((uint8_t) s[i + 1] < 0xA1 || (uint8_t) s[i + 1] == 0xAD))
        return false;
      i++;
      continue;
    }
    return false;
  }
  return true;
}

static void test_panel_text() {
  using esphome::gameday::panel_text;
  // An iPhone hotspot name
  CHECK_EQ(panel_text("Sam\xE2\x80\x99s iPhone"), std::string("Sam's iPhone"));
  CHECK_EQ(panel_text("\xE2\x80\x98Hi\xE2\x80\x99"), std::string("'Hi'"));
  CHECK_EQ(panel_text("Hawai\xCA\xBBi"), std::string("Hawai'i"));
  CHECK_EQ(panel_text("\xE2\x80\x9CHail Mary\xE2\x80\x9D"), std::string("\"Hail Mary\""));
  CHECK_EQ(panel_text("10\xE2\x80\x93" "7 \xE2\x80\x94 run \xE2\x88\x92" "3"), std::string("10-7 - run -3"));
  CHECK_EQ(panel_text("Wait\xE2\x80\xA6"), std::string("Wait..."));
  CHECK_EQ(panel_text("a\xE2\x80\xA2" "b"), std::string("a\xC2\xB7" "b"));
  // Latin-1 letters are in the fonts and pass through untouched.
  CHECK_EQ(panel_text("S\xC3\xA3o Paulo"), std::string("S\xC3\xA3o Paulo"));
  CHECK_EQ(panel_text("Atl\xC3\xA9tico"), std::string("Atl\xC3\xA9tico"));
  CHECK_EQ(panel_text("San Jos\xC3\xA9 State, M\xC3\xBCnchen, Ni\xC3\xB1o, \xC3\x85" "s"),
           std::string("San Jos\xC3\xA9 State, M\xC3\xBCnchen, Ni\xC3\xB1o, \xC3\x85" "s"));
  // Letters past Latin-1 lose the accent.
  CHECK_EQ(panel_text("Don\xC4\x8D" "i\xC4\x87"), std::string("Doncic"));
  CHECK_EQ(panel_text("Be\xC5\x9Fikta\xC5\x9F"), std::string("Besiktas"));
  CHECK_EQ(panel_text("\xC5\x81\xC3\xB3" "d\xC5\xBA"), std::string("L\xC3\xB3" "dz"));
  CHECK_EQ(panel_text("Kad\xC4\xB1k\xC3\xB6y"), std::string("Kadik\xC3\xB6y"));
  CHECK_EQ(panel_text("\xC5\x92uvre"), std::string("OEuvre"));
  CHECK_EQ(panel_text("Ia\xC8\x99i"), std::string("Iasi"));
  // An accent sent as its own character is dropped, keeping the letter.
  CHECK_EQ(panel_text("Pe\xCC\x81rez"), std::string("Perez"));
  // Spaces and invisible characters
  CHECK_EQ(panel_text("a\xC2\xA0" "b\xE2\x80\x89" "c"), std::string("a b c"));
  CHECK_EQ(panel_text("a\xE2\x80\x8B" "b\xC2\xAD" "c\xEF\xBB\xBF"), std::string("abc"));
  CHECK_EQ(panel_text("line\none\ttwo"), std::string("line one two"));
  // The ticker's color marker never gets through.
  CHECK_EQ(panel_text("Rock `n` Roll"), std::string("Rock 'n' Roll"));

  // With lines kept, only the line break stays.
  CHECK_EQ(panel_text("PHI\nFUMBLE RECOVERY", true), std::string("PHI\nFUMBLE RECOVERY"));
  CHECK_EQ(panel_text("a\r\nb\tc", true), std::string("a \nb c"));
  CHECK_EQ(panel_text("Mu\xC3\xB1oz\nGOAL", true), std::string("Mu\xC3\xB1oz\nGOAL"));
  // Anything else is a '?', never a box.
  CHECK_EQ(panel_text("Home \xF0\x9F\x8F\x88"), std::string("Home ?"));
  CHECK_EQ(panel_text("\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD"), std::string("?"));
  CHECK_EQ(panel_text("\xD0\x9C\xD0\xB8\xD1\x80"), std::string("???"));
  // Broken UTF-8 is one '?' per bad byte and doesn't swallow what follows.
  CHECK_EQ(panel_text("a\x80" "b"), std::string("a?b"));
  CHECK_EQ(panel_text("a\xC3"), std::string("a?"));
  CHECK_EQ(panel_text("a\xE2\x80" "b"), std::string("a??b"));
  CHECK_EQ(panel_text("\xC0\xAF"), std::string("??"));
  CHECK_EQ(panel_text("\xED\xA0\x80"), std::string("???"));
  CHECK_EQ(panel_text(""), std::string(""));
  CHECK_EQ(panel_text("TOUCHDOWN!"), std::string("TOUCHDOWN!"));
  // Every code point up to U+FFFF, and some past it, comes out drawable.
  for (uint32_t cp = 0; cp < 0x20000; cp++) {
    if (cp >= 0xD800 && cp <= 0xDFFF)
      continue;
    std::string s;
    if (cp < 0x80) {
      s += (char) cp;
    } else if (cp < 0x800) {
      s += (char) (0xC0 | (cp >> 6));
      s += (char) (0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      s += (char) (0xE0 | (cp >> 12));
      s += (char) (0x80 | ((cp >> 6) & 0x3F));
      s += (char) (0x80 | (cp & 0x3F));
    } else {
      s += (char) (0xF0 | (cp >> 18));
      s += (char) (0x80 | ((cp >> 12) & 0x3F));
      s += (char) (0x80 | ((cp >> 6) & 0x3F));
      s += (char) (0x80 | (cp & 0x3F));
    }
    const std::string out = panel_text(s);
    if (!panel_drawable(out)) {
      CHECK(panel_drawable(out));
      printf("  U+%04X\n", (unsigned) cp);
      break;
    }
  }
}

// Night follows the clock; Off or dim waits for no planes and a connection.
static void test_idle_state() {
  IdleInputs in;
  in.clock_valid = true;
  in.connected = true;
  in.minute = 14 * 60;  // 2 PM, daytime
  in.night_on = true;
  in.night_start = 22 * 60;
  in.night_end = 7 * 60;
  CHECK(!idle_state(in).night && !idle_state(in).dim);
  in.minute = 23 * 60;
  CHECK(idle_state(in).night && !idle_state(in).dim);
  in.night_on = false;
  CHECK(!idle_state(in).night);
  in.show = (uint8_t) IdleShow::OFF;
  CHECK(idle_state(in).dim);
  in.lit = true;  // planes to show
  CHECK(!idle_state(in).dim);
  in.lit = false;
  in.connected = false;  // the setup screens stay lit
  CHECK(!idle_state(in).dim);
  // No clock yet: the owner's brightness.
  in.connected = in.night_on = true;
  in.clock_valid = false;
  CHECK(!idle_state(in).night && !idle_state(in).dim);
  in.clock_valid = true;
  in.show = 9;  // a byte from another firmware
  CHECK(!idle_state(in).dim);
}

static void test_idle_brightness() {
  IdleState day;
  CHECK_EQ((int) idle_brightness(128, day, 20, 0, false), 128);
  IdleState night;
  night.night = true;
  CHECK_EQ((int) idle_brightness(128, night, 20, 0, false), 20);
  // The owner changed the brightness tonight: theirs.
  CHECK_EQ((int) idle_brightness(128, night, 20, 0, true), 128);
  CHECK_EQ((int) idle_brightness(20, night, 60, 0, true), 20);
  // Off: dark, day or night.
  IdleState dark;
  dark.dim = true;
  CHECK_EQ((int) idle_brightness(128, dark, 20, 0, false), 0);
  dark.night = true;
  CHECK_EQ((int) idle_brightness(128, dark, 20, 0, false), 0);
  // Dim: the dim level, never brighter than otherwise.
  IdleState dim;
  dim.dim = true;
  CHECK_EQ((int) idle_brightness(128, dim, 20, 30, false), 30);
  CHECK_EQ((int) idle_brightness(10, dim, 20, 30, false), 10);
  dim.night = true;
  CHECK_EQ((int) idle_brightness(128, dim, 20, 30, false), 20);
  CHECK_EQ((int) idle_brightness(128, dim, 40, 30, false), 30);
  // The heat and power guard applies on top.
  CHECK_EQ((int) guarded_brightness(idle_brightness(200, night, 100, 0, false), 0, true), (int) kPowerCap);
}

// When a failed image is tried again.
static void test_logo_retry() {
  // A failed logo is due once its wait has passed, including across the millis() wrap.
  CHECK(!espn::logo_retry_due(1000, 30000, 1000 + 30000 - 1));
  CHECK(espn::logo_retry_due(1000, 30000, 1000 + 30000));
  CHECK(espn::logo_retry_due(0xFFFFF000u, 30000, 0xFFFFF000u + 30000));
  CHECK(!espn::logo_retry_due(0xFFFFF000u, 30000, 0xFFFFF000u + 29999));
}

int run_set_tests(int &checks);
int run_flight_tests(int &checks);
int run_plane_art_tests(int &checks);
int run_layout_tests(int &checks);
int run_app_tests(int &checks);
int run_logo_decode_tests(int &checks);
int run_request_size_tests(int &checks);
int run_landmark_tests(int &checks);
int run_sky_tests(int &checks);
int run_boot_brand_tests(int &checks);
int run_arcade_tests(int &checks);

int main() {
  test_http_date();
  test_captive();
  test_captive_redirect_host();
  test_ticker_speed();
  test_setup_qr();
  test_join_ticker();
  test_hotspot_route();
  test_off_wifi_view();
  test_icon_pins();
  test_logo_backoff();
  test_timezone_index();
  test_backoff();
  test_backoff_windows();
  test_update_mirror();
  test_update_mark();
  test_boot_log();
  test_boot_log_panel();
  test_restart_reasons();
  test_crash_save();
  test_heat_guard();
  test_heat_guard_cool_at_zero();
  test_power_log();
  test_guarded_brightness();
  test_guard_steps();
  test_guard_json_finite();
  test_wifi_history();
  test_wifi_causes();
  test_idle_night_window();
  test_idle_hhmm();
  test_idle_night_override();
  test_auto_update();
  test_auto_update_edges();
  test_auto_update_new_release();
  test_health_json();
  test_crash_capture();
  test_panel_text();
  test_idle_state();
  test_idle_brightness();
  test_logo_retry();
  failures += run_set_tests(checks);
  failures += run_flight_tests(checks);
  failures += run_plane_art_tests(checks);
  failures += run_layout_tests(checks);
  failures += run_app_tests(checks);
  failures += run_logo_decode_tests(checks);
  failures += run_request_size_tests(checks);
  failures += run_landmark_tests(checks);
  failures += run_sky_tests(checks);
  failures += run_boot_brand_tests(checks);
  failures += run_arcade_tests(checks);
  printf("%d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
