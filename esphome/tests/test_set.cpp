// The settings page's set requests (components/gameday/set_request.h). The
// table in fixtures/set_cases.json is the same one tests/web/mock_device.py
// checks itself against.
#include <ArduinoJson.h>

#include <climits>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "app_flights.h"
#include "set_request.h"

using namespace espn;

namespace {

int checks = 0;
int failures = 0;

#define SCHECK(cond, ...)                         \
  do {                                            \
    checks++;                                     \
    if (!(cond)) {                                \
      failures++;                                 \
      printf("FAIL %s:%d: ", __FILE__, __LINE__); \
      printf(__VA_ARGS__);                        \
      printf("\n");                               \
    }                                             \
  } while (0)

std::string slurp(const char *path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

// What the firmware keeps for the settings a set request reaches.
struct Settings {
  int tz{1}, panels{1}, rows{1}, wiring{0}, clocksize{0}, textsize{0};
  bool tz_auto{true}, bootaddr{true}, autoupd{false}, beta{false}, night{false};
  int idle{0}, idledim{0}, nightstart{kNightStartDefault}, nightend{kNightEndDefault},
      nightbri{kNightBrightnessDefault};
  flights::Prefs flights;
};

// The largest layout the panel build takes
constexpr int kMaxCols = 4, kMaxRows = 2;

// A case's starting state, by the page's state names
void load(Settings &s, JsonObjectConst o) {
  auto num = [&](const char *k, int &v) {
    if (o[k].is<int>())
      v = o[k];
  };
  auto flag = [&](const char *k, bool &v) {
    if (o[k].is<bool>())
      v = o[k];
  };
  num("tz", s.tz);
  num("panels", s.panels);
  num("rows", s.rows);
  num("wiring", s.wiring);
  num("clocksize", s.clocksize);
  num("textsize", s.textsize);
  num("idle", s.idle);
  num("idledim", s.idledim);
  num("nightbri", s.nightbri);
  flag("tz_auto", s.tz_auto);
  flag("bootaddr", s.bootaddr);
  flag("autoupd", s.autoupd);
  flag("beta", s.beta);
  flag("night", s.night);
  if (o["nightstart"].is<const char *>())
    s.nightstart = parse_hhmm(o["nightstart"].as<const char *>());
  if (o["nightend"].is<const char *>())
    s.nightend = parse_hhmm(o["nightend"].as<const char *>());
  if (o["flights"].is<JsonObjectConst>()) {
    JsonObjectConst f = o["flights"];
    s.flights = flights::Prefs();
    if (f["home"].is<const char *>())
      flights::prefs_set(s.flights, "flyhome", f["home"].as<const char *>());
    if (f["place"].is<const char *>())
      flights::prefs_set(s.flights, "flyplace", f["place"].as<const char *>());
    if (f["radius"].is<int>())
      flights::prefs_set(s.flights, "flyradius",
                         std::to_string(f["radius"].as<int>()) + (const char *) (f["radius_unit"] | "mi"));
    if (f["receiver"].is<const char *>())
      flights::prefs_set(s.flights, "flyreceiver", f["receiver"].as<const char *>());
  }
}

// What apply_set_'s setters store. layout_ok is the only other refusal.
void apply(Settings &s, const SetOp &op) {
  switch (op.kind) {
    case SetKind::TZ: s.tz = op.value; break;
    case SetKind::TZ_AUTO: s.tz_auto = op.on; break;
    case SetKind::PANELS: {
      // apply_set_ hands PanelLayout::set_layout a byte each.
      const uint8_t cols = (uint8_t) op.value, rows = (uint8_t) op.rows;
      if (panel_layouts::layout_ok(cols, rows, kMaxCols, kMaxRows)) {
        s.panels = cols;
        s.rows = rows;
      }
      break;
    }
    case SetKind::WIRING: s.wiring = op.value; break;
    case SetKind::BOOTADDR: s.bootaddr = op.on; break;
    case SetKind::AUTOUPD: s.autoupd = op.on; break;
    case SetKind::BETA: s.beta = op.on; break;
    case SetKind::CLOCK_SIZE: s.clocksize = op.value; break;
    case SetKind::TEXT_SIZE: s.textsize = op.value; break;
    case SetKind::IDLE: s.idle = op.value; break;
    case SetKind::IDLE_DIM: s.idledim = op.value; break;
    case SetKind::NIGHT: s.night = op.on; break;
    case SetKind::NIGHT_START: s.nightstart = op.value; break;
    case SetKind::NIGHT_END: s.nightend = op.value; break;
    case SetKind::NIGHT_BRI: s.nightbri = op.value; break;
  }
}

void state_doc(const Settings &s, JsonDocument &doc) {
  doc["tz"] = s.tz;
  doc["tz_auto"] = s.tz_auto;
  doc["panels"] = s.panels;
  doc["rows"] = s.rows;
  doc["wiring"] = s.wiring;
  doc["bootaddr"] = s.bootaddr;
  doc["autoupd"] = s.autoupd;
  doc["beta"] = s.beta;
  doc["clocksize"] = s.clocksize;
  doc["textsize"] = s.textsize;
  doc["idle"] = s.idle;
  doc["idledim"] = s.idledim;
  doc["night"] = s.night;
  doc["nightstart"] = clock_hhmm(s.nightstart);
  doc["nightend"] = clock_hhmm(s.nightend);
  doc["nightbri"] = s.nightbri;
  flights::prefs_state(s.flights, flights::units_for_zone(s.tz), doc["flights"].to<JsonObject>());
}

void test_fixture_cases() {
  JsonDocument fx;
  DeserializationError err = deserializeJson(fx, slurp("fixtures/set_cases.json"));
  SCHECK(!err, "fixtures/set_cases.json: %s", err.c_str());
  int n = 0;
  for (JsonObjectConst c : fx["cases"].as<JsonArrayConst>()) {
    n++;
    const char *name = c["name"] | "?";
    Settings s;
    load(s, fx["base"].as<JsonObjectConst>());
    load(s, c["start"].as<JsonObjectConst>());
    // handle_set_: kSetKeys, then its displays' keys; else 400.
    std::vector<std::pair<std::string, std::string>> kv;
    auto take = [&](const char *key) {
      for (JsonArrayConst p : c["set"].as<JsonArrayConst>())
        if (std::string(p[0].as<const char *>()) == key)
          kv.emplace_back(key, p[1].as<const char *>());
    };
    for (const char *key : kSetKeys)
      take(key);
    for (const char *const *k = flights::kFlightSetKeys; *k != nullptr; k++)
      take(*k);
    int status = kv.empty() ? 400 : 200;
    SCHECK(status == (c["status"] | 200), "%s: status %d", name, status);
    SetOp op;
    for (const auto &p : kv) {
      if (parse_set(p.first, p.second, op))
        apply(s, op);
      else
        flights::prefs_set(s.flights, p.first, p.second);
    }
    JsonDocument got;
    state_doc(s, got);
    for (JsonPairConst e : c["expect"].as<JsonObjectConst>()) {
      std::string want, have;
      serializeJson(e.value(), want);
      serializeJson(got[e.key().c_str()], have);
      SCHECK(want == have, "%s: %s is %s, expected %s", name, e.key().c_str(), have.c_str(), want.c_str());
    }
  }
  SCHECK(n >= 50, "only %d cases read from fixtures/set_cases.json", n);
}

void test_parse_set() {
  SetOp op;
  SCHECK(!parse_set("bogus", "1", op), "unknown key");
  SCHECK(parse_set("panels", "7", op) && op.value == 7 && op.rows == 1, "panels passes the count through");
  SCHECK(!parse_set("panels", "257", op), "panels 257 would wrap to 1 in PanelLayout's byte");
  SCHECK(!parse_set("panels", "-254", op), "panels -254 would wrap to 2 in PanelLayout's byte");
  SCHECK(!parse_set("panels", "0", op), "panels 0");
  SCHECK(parse_set("panels", "2x2", op) && op.value == 2 && op.rows == 2, "panels 2x2");
  SCHECK(parse_set("panels", "3x7", op) && op.value == 3 && op.rows == 7, "panels passes wide by high through");
  SCHECK(!parse_set("panels", "2x0", op), "panels with no rows");
  SCHECK(!parse_set("panels", "2x", op), "panels with nothing after the x");
  SCHECK(!parse_set("panels", "2x257", op), "panels rows 257 would wrap in PanelLayout's byte");
  SCHECK(!parse_set("panels", "x2", op), "panels with nothing before the x");
  SCHECK(parse_set("wiring", "0", op) && op.kind == SetKind::WIRING && op.value == 0, "wiring 0");
  SCHECK(parse_set("wiring", "2", op) && op.value == panel_layouts::WIRING_TOP_FLIPPED, "wiring 2");
  const std::string last = std::to_string(kTimezoneCount - 1);
  SCHECK(!parse_set("wiring", "3", op), "wiring past the last");
  SCHECK(!parse_set("wiring", "-1", op), "wiring -1");
  // The arrangements PanelLayout drives with gameday-common.yaml's limits.
  SCHECK(panel_layouts::layout_ok(1, 1, 4, 2) && panel_layouts::layout_ok(4, 1, 4, 2), "one to four wide");
  SCHECK(!panel_layouts::layout_ok(5, 1, 4, 2) && !panel_layouts::layout_ok(0, 1, 4, 2), "five wide, none wide");
  SCHECK(panel_layouts::layout_ok(2, 2, 4, 2), "the 2x2");
  SCHECK(!panel_layouts::layout_ok(2, 2, 4, 1), "no 2x2 on a build with one row");
  SCHECK(!panel_layouts::layout_ok(2, 2, 3, 2), "no 2x2 on a build that chains three");
  SCHECK(!panel_layouts::layout_ok(1, 2, 4, 2) && !panel_layouts::layout_ok(3, 2, 4, 2), "only the 2x2 has two rows");
  SCHECK(!panel_layouts::layout_ok(2, 3, 8, 3), "no third row");
  SCHECK(panel_layouts::bluetooth_ok(1, 1) && panel_layouts::bluetooth_ok(2, 1), "Bluetooth with one or two panels");
  SCHECK(!panel_layouts::bluetooth_ok(3, 1) && !panel_layouts::bluetooth_ok(4, 1) &&
             !panel_layouts::bluetooth_ok(2, 2),
         "no Bluetooth with three or four");
  SCHECK(parse_set("tz", "America/Chicago", op) && op.value == 1, "tz IANA");
  SCHECK(!parse_set("tz", "-1", op), "tz -1");
  SCHECK(parse_set("clocksize", "1", op) && op.kind == SetKind::CLOCK_SIZE && op.value == 1, "clocksize 1");
  SCHECK(parse_set("textsize", "0", op) && op.kind == SetKind::TEXT_SIZE && op.value == 0, "textsize 0");
  SCHECK(parse_set("idle", "4", op) && op.kind == SetKind::IDLE && op.value == 4, "idle 4");
  SCHECK(parse_set("idle", "0", op) && op.value == 0, "idle 0");
  SCHECK(parse_set("idle", "5", op) && op.kind == SetKind::IDLE && op.value == 5, "idle 5");
  SCHECK(!parse_set("idle", "6", op), "idle 6 is past the choices");
  SCHECK(!parse_set("idle", "-1", op), "idle -1");
  SCHECK(parse_set("idledim", "0", op) && op.kind == SetKind::IDLE_DIM && op.value == 0, "idledim 0 is dark");
  SCHECK(parse_set("idledim", "300", op) && op.value == kIdleDimMax, "idledim clamps down");
  SCHECK(parse_set("idledim", "-4", op) && op.value == 0, "idledim clamps up");
  SCHECK(parse_set("night", "1", op) && op.kind == SetKind::NIGHT && op.on, "night 1");
  SCHECK(parse_set("nightstart", "22:30", op) && op.kind == SetKind::NIGHT_START && op.value == 22 * 60 + 30,
         "nightstart");
  SCHECK(parse_set("nightend", "6:45", op) && op.kind == SetKind::NIGHT_END && op.value == 6 * 60 + 45,
         "nightend");
  SCHECK(!parse_set("nightstart", "1350", op), "nightstart in minutes is refused");
  SCHECK(!parse_set("nightend", "25:00", op), "nightend 25:00");
  SCHECK(parse_set("nightbri", "0", op) && op.kind == SetKind::NIGHT_BRI && op.value == kNightBriMin,
         "nightbri never goes dark");
  SCHECK(parse_set("nightbri", "999", op) && op.value == kNightBriMax, "nightbri clamps down");
  SCHECK(parse_set("tz", "0" + last, op) && (size_t) op.value == kTimezoneCount - 1, "tz 0%s", last.c_str());
  SCHECK(!parse_set("tz", "+1", op), "tz +1");
  SCHECK(parse_set("tz", last, op) && (size_t) op.value == kTimezoneCount - 1, "tz last");
  SCHECK(!parse_set("tz", std::to_string(kTimezoneCount), op), "tz one past the last");
  {
    // By name, since earlier keys shift the indexes.
    int panels_at = -1, wiring_at = -1;
    for (int i = 0; i < (int) (sizeof(kSetKeys) / sizeof(kSetKeys[0])); i++) {
      if (std::string(kSetKeys[i]) == "panels")
        panels_at = i;
      if (std::string(kSetKeys[i]) == "wiring")
        wiring_at = i;
    }
    SCHECK(panels_at >= 0 && wiring_at == panels_at + 1, "wiring applies right after panels");
  }
}

}  // namespace

int run_set_tests(int &total_checks) {
  test_parse_set();
  test_fixture_cases();
  total_checks += checks;
  printf("%d set request checks, %d failures\n", checks, failures);
  return failures;
}
