// What the panel shows, frames and a stand-in display.
#include <ArduinoJson.h>

#include <cstdio>
#include <string>
#include <vector>

#include "apps.h"
#include "health.h"
#include "set_request.h"

using namespace espn;

namespace {

int checks = 0;
int failures = 0;

#define ACHECK(cond)                                         \
  do {                                                       \
    checks++;                                                \
    if (!(cond)) {                                           \
      failures++;                                            \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                        \
  } while (0)

void test_main_view() {
  ACHECK(main_view(false) == MainView::APP);
  // Night hours show the clock.
  ACHECK(main_view(true) == MainView::CLOCK);
}

void test_frame_helpers() {
  AppFrame f;
  ACHECK(!app_frame_board(f));
  f.texts.push_back({});
  ACHECK(app_frame_board(f));
  // No more than the board has labels for
  f.texts.resize(kAppTexts + 5);
  f.icons.resize(kAppIcons + 3);
  f.fills.resize(kAppFills + 1);
  app_frame_trim(f);
  ACHECK(f.texts.size() <= kAppTexts && f.icons.size() <= kAppIcons && f.fills.size() <= kAppFills);
}

void test_units() {
  // US and UK: miles and mph.
  ACHECK(tz_miles(0) && tz_miles(6));
  ACHECK(tz_miles(10));
  ACHECK(!tz_miles(7) && !tz_miles(13) && !tz_miles(-1) && !tz_miles(200));
  // Every Canadian row: km
  for (int tz = 14; tz <= 17; tz++)
    ACHECK(strncmp(kTimezones[tz].name, "Canada ", 7) == 0 && !tz_miles(tz));
}

void test_hosts() {
  ACHECK(url_host("https://API.Example.com:8443/v1?x=1") == "api.example.com");
  ACHECK(url_host("http://example.com") == "example.com");
  ACHECK(url_host("https://example.com/path") == "example.com");
}

void test_timing() {
  ACHECK(app_due(5000, 0, 60000));
  ACHECK(!app_due(5000, 1, 60000) && app_due(60001, 1, 60000));
  ACHECK(app_due(0x00000100u, 0xFFFFFF00u, 0x100));  // across the wrap
}

// A stand-in display: a number from a small JSON body.
class TestApp final : public App {
 public:
  struct Prefs {
    uint8_t unit;
  };
  Prefs saved{0};
  int value{0}, pending{0};
  bool got{false}, on_screen{false};
  const char *const *hosts() const override {
    static const char *const H[] = {"api.example.com", nullptr};
    return H;
  }
  void *prefs() override { return &this->saved; }
  size_t prefs_size() const override { return sizeof(Prefs); }
  const char *const *set_keys() const override {
    static const char *const kKeys[] = {"testunit", nullptr};
    return kKeys;
  }
  AppSet set(const std::string &key, const std::string &v) override {
    if (key != "testunit" || v.size() != 1 || v[0] < '0' || v[0] > '1')
      return AppSet::REFUSED;
    const uint8_t u = (uint8_t) (v[0] - '0');
    if (u == this->saved.unit)
      return AppSet::SAME;
    this->saved.unit = u;
    return AppSet::CHANGED;
  }
  void state(JsonObject out, int64_t /*now*/) const override { out["v"] = this->value; }
  void shown(bool on) override { this->on_screen = on; }
  uint32_t poll_ms(int64_t) const override { return this->got ? 60000 : 0; }
  bool request(int64_t, AppRequest &out) override {
    out.url = "https://api.example.com/v1/price?unit=" + std::to_string(this->saved.unit);
    out.headers.push_back({"User-Agent", "gameday-scoreboard"});
    return true;
  }
  bool parse(AppStream &in, int64_t) override {
    JsonDocument doc;
    if (deserializeJson(doc, in))
      return false;
    this->pending = doc["price"] | -1;
    return this->pending >= 0;
  }
  void apply(bool ok, int64_t) override {
    if (ok) {
      this->value = this->pending;
      this->got = true;
    }
  }
  void frame(int w, int h, int64_t, AppFrame &out) const override {
    AppText t;
    t.text = std::to_string(this->value);
    t.x = (int16_t) (w - 2);
    t.y = (int16_t) (h - 16);
    out.texts.push_back(t);
    out.ticker = "TEST " + std::to_string(this->value);
  }
};

void test_app() {
  TestApp a;
  ACHECK(!a.lit(0));  // the answer by default

  // Through the interface, as the firmware runs it.
  ACHECK(a.set("testunit", "1") == AppSet::CHANGED && a.set("testunit", "1") == AppSet::SAME);
  ACHECK(a.set("testunit", "7") == AppSet::REFUSED && a.saved.unit == 1);
  ACHECK(app_due(1000, 0, a.poll_ms(0)));
  AppRequest req;
  ACHECK(a.request(0, req) && req.url == "https://api.example.com/v1/price?unit=1" && req.body.empty());
  AppTextStream body("{\"price\": 42, \"extra\": [1, 2, 3]}");
  ACHECK(a.parse(body, 0));
  ACHECK(a.value == 0);  // nothing shows before apply
  a.apply(true, 0);
  ACHECK(a.value == 42 && a.poll_ms(0) == 60000);
  AppTextStream bad("not json");
  ACHECK(!a.parse(bad, 0));
  a.apply(false, 0);
  ACHECK(a.value == 42);
  AppFrame f;
  a.frame(128, 64, 0, f);
  app_frame_trim(f);
  ACHECK(app_frame_board(f) && f.texts.size() == 1 && f.texts[0].text == "42");
  JsonDocument doc;
  a.state(doc["test"].to<JsonObject>(), 0);
  ACHECK(doc["test"]["v"].as<int>() == 42);
}

void test_health_apps() {
  std::string out = "{";
  health_app_json(out, "flights", 200, -1);  // none read yet
  health_app_json(out, nullptr, 200, 7);
  ACHECK(out == "{");
  health_app_json(out, "flights", 200, 7);
  health_app_json(out, "other", 999, 4000000000LL);
  out += "}";
  JsonDocument doc;
  out[1] = ' ';  // the leading comma
  ACHECK(!deserializeJson(doc, out));
  ACHECK(doc["flights"].as<int>() == 200 && doc["flights_ago"].as<int>() == 7);
  ACHECK(doc["other"].as<int>() == 999 && doc["other_ago"].as<int64_t>() == 4000000000LL);
  ACHECK(doc["none"].isNull());
}

}  // namespace

int run_app_tests(int &total_checks) {
  test_main_view();
  test_frame_helpers();
  test_units();
  test_hosts();
  test_timing();
  test_app();
  test_health_apps();
  total_checks += checks;
  return failures;
}
