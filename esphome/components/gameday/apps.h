// What the flight display draws, reads and answers to; pure, for host tests.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <new>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <ArduinoJson.h>

#include "board_layout.h"
#include "panel_text.h"
#include "poll_timing.h"
#include "timezones.h"

namespace espn {

// ---- Memory -------------------------------------------------------------------

// The component points these at PSRAM, before any read; host tests use the heap.
struct AppHeap {
  void *(*alloc)(size_t){nullptr};
};
inline AppHeap &app_heap() {
  static AppHeap h;
  return h;
}

inline ArduinoJson::Allocator *&json_allocator_slot() {
  static ArduinoJson::Allocator *slot = nullptr;
  return slot;
}
inline ArduinoJson::Allocator *json_allocator() {
  ArduinoJson::Allocator *a = json_allocator_slot();
  return a != nullptr ? a : ArduinoJson::detail::DefaultAllocator::instance();
}
// The fetch task reads it unlocked.
inline void set_json_allocator(ArduinoJson::Allocator *a) { json_allocator_slot() = a; }

// ---- What the panel shows ------------------------------------------------------

enum class MainView : uint8_t { APP = 0, CLOCK };

// In the night hours the clock, and nothing is read.
inline MainView main_view(bool night) { return night ? MainView::CLOCK : MainView::APP; }

// ---- The frame a display draws ---------------------------------------------------

// Most labels a frame places itself (the view's pool).
constexpr size_t kAppTexts = 44;

enum class AppAlign : uint8_t { LEFT = 0, CENTER, RIGHT };

// A label at an area-local spot, clipped to w.
struct AppText {
  int16_t x{0}, y{0}, w{0};
  esphome::gameday::BoardFont font{esphome::gameday::BoardFont::S8};
  AppAlign align{AppAlign::LEFT};
  uint32_t color{0xFFFFFF};
  std::string text;
};

// Most logos a frame places (the view's pool).
constexpr size_t kAppIcons = 8;

// Source k's URL for key into out; 0: no more.
using AppIconUrl = size_t (*)(const char *key, uint8_t kind, uint8_t k, char *out, size_t n);

// A logo at an area-local spot; first source that loads.
struct AppIcon {
  int16_t x{0}, y{0};
  uint8_t px{7};
  uint8_t kind{0};
  char key[16]{};
  AppIconUrl url{nullptr};
  int8_t alt{-1};    // texts index shown only while no logo draws
  bool mark{false};  // white edges cleared; unreadable counts as missing
};

// A filled box, area-local, under the rows; w 0: none.
struct AppFill {
  int16_t x{0}, y{0}, w{0}, h{0};
  uint32_t color{0};
};

// Most backdrop boxes a frame paints (the view's copy).
constexpr size_t kAppFills = 40;

// A 2-bit picture: 0 clear, 1-3 ink.
struct AppArt {
  int16_t x{0}, y{0};
  uint8_t w{0}, h{0};  // the bits' size, before scale
  const uint8_t *bits{nullptr};  // in flash, row by row, low bits first
  bool flip{false};              // mirrored left to right
  uint8_t scale{1};              // each bit drawn scale by scale
  uint32_t ink[3]{};
};
constexpr size_t kAppArt = 8;
// Drawn size, scale included.
constexpr int kAppArtMaxW = 128, kAppArtMaxH = 48;

// Landmarks under a radar (landmarks.h); compared as bytes.
struct AppMapKeep {
  int16_t x{0}, y{0}, w{0}, h{0};
};
// A plane on the radar, in canvas pixels.
enum : uint8_t { kBlipPlane = 0, kBlipCard, kBlipAlert, kBlipGround };
enum : uint8_t { kBlipTrack = 1, kBlipOnGround = 2, kBlipIsCard = 4 };
struct AppBlip {
  int16_t x{0}, y{0}, track{0};  // track in degrees
  uint8_t ink{kBlipPlane};
  uint8_t flags{0};
  uint8_t number{0};  // its list row; 0 none
  uint8_t pad{0};
};
constexpr int kAppBlips = 8;
struct AppMap {
  int16_t x{0}, y{0}, w{0}, h{0};  // area-local; w 0: none
  int32_t lat_e4{0}, lon_e4{0};    // the map's middle
  int32_t scale_q16{0};            // canvas px per zoom-7 world px
  uint32_t set_id{0};              // the component fills it
  AppMapKeep keep[4]{};            // boxes no place label covers
  uint8_t roads{0};
  uint8_t ring{0};  // a circle's radius labels stay off; 0 none
  // The plane radar's rings, home and planes over the map
  uint8_t radar{0};
  uint8_t inner{0};  // dotted inner ring's radius; 0 none
  char ring_text[6]{};
  char tag[9]{};  // the nearest plane's name
  int8_t tag_of{-1};  // its blip; -1 none
  uint8_t n_blips{0};
  uint8_t wide{0};  // read past the owner's distance
  char inner_text[4]{};  // the inner ring's label
  uint8_t pad[2]{};
  AppBlip blips[kAppBlips]{};
};
static_assert(std::has_unique_object_representations_v<AppMap>, "AppMap compares as bytes");
// The view's canvas buffers' cap.
constexpr int kAppMapMaxW = 128, kAppMapMaxH = 120;

// The weather a sky is drawn with.
struct SkyNow {
  uint8_t cover{0};  // 0 clear to 3 overcast
  uint8_t fall{0};   // 0 none, 1 rain, 2 snow, 3 sleet
  uint8_t fog{0}, wind{0};
};
// kSkyAm: the sun rising
enum : uint8_t { kSkyDay = 1, kSkyStill = 4, kSkyAm = 8, kSkyLandShift = 5 };
// A drawn plane over a scene (sky.h); compared as bytes.
struct AppSky {
  int16_t x{0}, y{0};  // area-local
  uint8_t w{0}, h{0};  // w 0: none
  uint8_t kind{0};     // a flights::PlaneKind; 0 the sky alone
  uint8_t flip{0}, scale{1}, flags{0};
  uint8_t cover{0}, fall{0}, fog{0}, wind{0}, moon{0};
  int8_t elev{45};  // the sun's, degrees, -30 to 60
  uint32_t tail{0};
  uint32_t seed{0};  // the plane's: clouds and stars
  uint32_t home{0};  // the home's: its land
};
static_assert(std::has_unique_object_representations_v<AppSky>, "AppSky compares as bytes");
constexpr int kAppSkyMaxW = 128, kAppSkyMaxH = 80;

// RGB565 then alpha, as runtime_image lays logos out.
inline void app_art_paint(const AppArt &a, uint8_t *out) {
  const int s = a.scale < 1 ? 1 : a.scale, ow = a.w * s, n = ow * a.h * s;
  for (int y = 0; y < a.h * s; y++)
    for (int x = 0; x < ow; x++) {
      const int bx = x / s, src = (y / s) * a.w + (a.flip ? a.w - 1 - bx : bx), i = y * ow + x;
      const uint8_t v = (uint8_t) ((a.bits[src / 4] >> (2 * (src % 4))) & 3);
      const uint32_t c = v == 0 ? 0 : a.ink[v - 1];
      const uint16_t rgb = (uint16_t) (((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
      out[2 * i] = (uint8_t) (rgb & 0xFF);
      out[2 * i + 1] = (uint8_t) (rgb >> 8);
      out[2 * n + i] = v == 0 ? 0 : 0xFF;
    }
}

struct AppFrame {
  std::string message;  // with nothing to draw, the centered words
  std::string ticker;
  std::vector<AppText> texts;
  std::vector<AppIcon> icons;
  std::vector<AppArt> art;
  std::vector<AppFill> fills;  // painted under everything, in order
  AppMap map;
  AppSky sky;
};

// Labels, logos or art, else the message.
inline bool app_frame_board(const AppFrame &f) {
  return !f.texts.empty() || !f.icons.empty() || !f.art.empty() || f.sky.w > 0;
}

// Cut to what the view's pools hold.
inline void app_frame_trim(AppFrame &f) {
  if (f.texts.size() > kAppTexts)
    f.texts.resize(kAppTexts);
  if (f.icons.size() > kAppIcons)
    f.icons.resize(kAppIcons);
  if (f.art.size() > kAppArt)
    f.art.resize(kAppArt);
  if (f.fills.size() > kAppFills)
    f.fills.resize(kAppFills);
  // One that can't be drawn goes
  for (size_t i = f.art.size(); i-- > 0;) {
    const AppArt &a = f.art[i];
    if (a.bits == nullptr || a.w == 0 || a.h == 0 || a.scale < 1 || a.w * a.scale > kAppArtMaxW ||
        a.h * a.scale > kAppArtMaxH)
      f.art.erase(f.art.begin() + i);
  }
  const AppMap &m = f.map;
  if (m.x < 0 || m.y < 0 || m.w < 16 || m.h < 16 || m.w > kAppMapMaxW || m.h > kAppMapMaxH || m.scale_q16 <= 0)
    f.map = AppMap();
  const AppSky &k = f.sky;
  if (k.x < 0 || k.y < 0 || k.w > kAppSkyMaxW || k.h > kAppSkyMaxH || k.scale < 1 || k.w < k.scale || k.h < k.scale)
    f.sky = AppSky();
}

// ---- Reads ----------------------------------------------------------------------

struct AppHeader {
  std::string name, value;
};

// A User-Agent header replaces the panel's curl/8.0.
struct AppRequest {
  std::string url;
  std::string body;  // POST when set
  std::vector<AppHeader> headers;
};

__attribute__((noinline)) inline void app_header(AppRequest &r, const char *name, std::string value) {
  r.headers.push_back(AppHeader{name, std::move(value)});
}
// One response body, read once on the fetch task.
class AppStream {
 public:
  virtual ~AppStream() = default;
  virtual int read() = 0;
  virtual size_t readBytes(char *dst, size_t n) = 0;
  // The next character, left unread; -1 at the end.
  virtual int peek() = 0;
  // One value from here, through the board's JSON reader.
  virtual DeserializationError json(JsonDocument &doc, JsonDocument &filter, uint8_t nesting) = 0;
};

// A whole body in memory, for host tests.
class AppTextStream final : public AppStream {
 public:
  explicit AppTextStream(std::string text) : text_(std::move(text)) {}
  int read() override { return this->at_ < this->text_.size() ? (unsigned char) this->text_[this->at_++] : -1; }
  size_t readBytes(char *dst, size_t n) override {
    const size_t take = std::min(n, this->text_.size() - this->at_);
    memcpy(dst, this->text_.data() + this->at_, take);
    this->at_ += take;
    return take;
  }
  int peek() override { return this->at_ < this->text_.size() ? (unsigned char) this->text_[this->at_] : -1; }
  DeserializationError json(JsonDocument &doc, JsonDocument &filter, uint8_t nesting) override {
    return deserializeJson(doc, *this, DeserializationOption::Filter(filter), DeserializationOption::NestingLimit(nesting));
  }

 private:
  std::string text_;
  size_t at_{0};
};

// "https://api.example.com:443/v1" to "api.example.com"
inline std::string url_host(const std::string &url) {
  const size_t scheme = url.find("://");
  const size_t from = scheme == std::string::npos ? 0 : scheme + 3;
  size_t end = url.find_first_of(":/?#", from);
  if (end == std::string::npos)
    end = url.size();
  std::string host = url.substr(from, end - from);
  for (char &c : host)
    if (c >= 'A' && c <= 'Z')
      c = (char) (c - 'A' + 'a');
  return host;
}

// Never read, or its wait since the last start passed.
inline bool app_due(uint32_t now, uint32_t last_ms, uint32_t wait_ms) {
  return last_ms == 0 || now - last_ms >= wait_ms;
}

// ---- A display ------------------------------------------------------------------

enum class AppSet : uint8_t { REFUSED = 0, SAME, CHANGED };

// How one read ended: its host's answer, if read.
struct AppResult {
  int status{0};  // HTTP status, 0 unread or no answer
  bool refused{false};  // 403 or 429
  uint32_t retry_after_ms{0};
};

// What displays need from the panel; the component sets it.
struct LandSet;

struct AppEnv {
  struct tm (*local)(int64_t epoch){nullptr};  // null reads UTC
  uint8_t tz{0};  // index into kTimezones
  std::string version;  // the firmware's, "2026.11.2"
  uint32_t (*ms)(){nullptr};  // millis(), for animations; null is 0
  const LandSet *land{nullptr};  // the map landmarks, main loop only
  bool still{false};  // night hours or Off or dim: no motion
  std::string (*page_ip)(){nullptr};  // the settings page's IPv4, "" off Wi-Fi
};

inline AppEnv &app_env() {
  static AppEnv e;
  return e;
}

inline uint32_t app_ms() { return app_env().ms != nullptr ? app_env().ms() : 0; }

// US and UK zones: miles, mph and feet.
inline bool tz_miles(int tz) {
  if (tz < 0 || (size_t) tz >= kTimezoneCount)
    return false;
  return strncmp(kTimezones[tz].name, "US ", 3) == 0 || strncmp(kTimezones[tz].name, "UK ", 3) == 0;
}

// Panel-local time; UTC until the component sets it.
inline struct tm app_local(int64_t epoch) {
  if (app_env().local != nullptr)
    return app_env().local(epoch);
  const time_t t = (time_t) epoch;
  struct tm out {};
  gmtime_r(&t, &out);
  return out;
}

// Main loop only, except parse (the fetch task).
class App {
 public:
  virtual ~App() = default;
  // Hosts its reads go to, nullptr-ended.
  virtual const char *const *hosts() const = 0;

  // A fixed-size blob, loaded before setup; none by default.
  virtual void *prefs() { return nullptr; }
  virtual size_t prefs_size() const { return 0; }
  // A second blob, saved apart so adding one never resets prefs.
  virtual void *more_prefs() { return nullptr; }
  virtual size_t more_prefs_size() const { return 0; }
  // A third, for the people followed.
  virtual void *follow_prefs() { return nullptr; }
  virtual size_t follow_prefs_size() const { return 0; }
  // A fourth, for their calendar.
  virtual void *link_prefs() { return nullptr; }
  virtual size_t link_prefs_size() const { return 0; }
  virtual void setup() {}

  // Its own set keys, nullptr-ended.
  virtual const char *const *set_keys() const { return nullptr; }
  // CHANGED saves prefs and drops a read in flight.
  virtual AppSet set(const std::string & /*key*/, const std::string & /*value*/) { return AppSet::REFUSED; }
  // A key whose value is never logged.
  virtual bool secret(const std::string & /*key*/) const { return false; }
  // Its object in the state document.
  virtual void state(JsonObject /*out*/, int64_t /*now*/) const {}

  // On screen now, or not.
  virtual void shown(bool /*on*/) {}
  // Something to show: keeps Off or dim from going dark.
  virtual bool lit(int64_t /*now*/) const { return false; }

  // From one read's start to the next; 0 is now. It backs off each host itself.
  virtual uint32_t poll_ms(int64_t now) const = 0;
  // A home it keeps for others; false for none.
  virtual bool home(int32_t & /*lat_e4*/, int32_t & /*lon_e4*/, std::string * /*place*/) const { return false; }
  // The next read; false for none now.
  virtual bool request(int64_t now, AppRequest &out) = 0;
  // Fetch task: into its own result, in PSRAM.
  virtual bool parse(AppStream & /*in*/, int64_t /*now*/) { return false; }
  // Once per read, before apply; status 0 unread.
  virtual void ended(const AppResult & /*r*/) {}
  // After a read under the current settings.
  virtual void apply(bool ok, int64_t now) = 0;
  // A read dropped by a settings change instead.
  virtual void dropped() {}
  // A w by h area's frame.
  virtual void frame(int w, int h, int64_t now, AppFrame &out) const = 0;
  // Redraws this often on its own; 0 after reads only.
  virtual uint32_t redraw_ms() const { return 0; }
};

// A set value as the log may show it.
inline const char *app_log_value(const App *a, const std::string &key, const std::string &value) {
  return a != nullptr && a->secret(key) ? "(hidden)" : value.c_str();
}

// The display's object in the PSRAM heap, never freed.
template<class T, class... Args> T *app_new(Args &&...args) {
  const AppHeap &h = app_heap();
  void *p = h.alloc != nullptr ? h.alloc(sizeof(T)) : ::operator new(sizeof(T));
  return p != nullptr ? new (p) T(std::forward<Args>(args)...) : nullptr;
}

}  // namespace espn
