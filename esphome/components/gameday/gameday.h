#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "esphome/components/http_request/http_request.h"
#include "esphome/components/panel_layout/panel_layout.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/components/web_server_base/web_server_base.h"

#include "logo_cache.h"
#include "esphome/core/automation.h"
#include "esphome/core/helpers.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/preferences.h"

#include "apps.h"
#include "auto_update.h"
#include "board_layout.h"
#include "board_view.h"
#include "boot_card.h"
#include "boot_dog.h"
#include "captive.h"
#include "guard.h"
#include "health.h"
#include "hotspot.h"
#include "idle.h"
#include "landmarks.h"
#include "panel_text.h"
#include "poll_timing.h"
#include "set_request.h"
#include "scroll_speed.h"
#include "setup_qr.h"
#include "update_fields.h"
#include "update_mirror.h"
#include "wifi_history.h"
#if defined(GAMEDAY_BETA_CHANNEL) || defined(GAMEDAY_UPDATE_MIRROR)
#include "esphome/components/http_request/update/http_request_update.h"
#endif
#ifdef USE_GAMEDAY_ARCADE
#include "arcade.h"
#include "arcade_button.h"
#endif

namespace esphome {
namespace gameday {

class GamedayComponent;

// Arcade returns read as restarts (arcade.h)
#ifdef USE_GAMEDAY_ARCADE
#define GAMEDAY_RESET_REASON ::espn::arcade_start_reason((int) esp_reset_reason(), arcade_returned())
#else
#define GAMEDAY_RESET_REASON ((int) esp_reset_reason())
#endif

// Panel on across restarts (health.h BootLog)
bool boot_panel_was_off();
void note_panel_power(bool on);

// The flight display: reads the planes, draws them, and serves its settings
// page. The component is also the web handler for /gameday/*: the page reads
// one JSON document and posts settings there instead of driving entities.
//   GET  /gameday/state              settings and planes, "health" (health.h) and "wifi"
//                                    (wifi_history.h), and "arcade" 0/1 (starting)
//                                    where the build has it
//   GET  /gameday/heap               free heap now: internal, largest internal block, PSRAM (KiB)
//   POST /gameday/set?key=value...   (the panel's keys are in set_request.h, the
//                                    flights' in app_flights.cpp)
//   POST /gameday/action?do=refresh|qc|colors|power_ok
//                                    (qc: the factory check, firmware/pages/qc.yaml;
//                                    colors: the color test, firmware/pages/colors.yaml;
//                                    power_ok: lifts the brownout brightness cap, guard.h)
//                                    do=arcade presses the arcade button where the build has it;
//                                    409 {"error":"busy|updating|unconfirmed"} when it would refuse
//   GET  /gameday/wifi               the saved Wi-Fi networks in the order they are tried,
//                                    names only (components/saved_networks)
//   POST /gameday/wifi?forget=<ssid> drops one saved network; 404 when it is not saved
//   POST /gameday/wifi?up=<ssid>     moves one a place up in the order; 404 likewise
//   POST /gameday/wifi               add=<ssid>&password= as a form body: saves one, or a
//                                    saved one's new password; 400 {"error":"name|password"},
//                                    409 {"error":"full|saved"}
//   GET  /gameday/crash              the last crash, watchdog or brownout restart and its
//                                    backtrace, kept in flash (components/crash_report)
//   POST /gameday/crash?clear=1      empties it
//   POST /gameday/landmarks          the map landmarks for the saved home, as
//                                    application/octet-stream (landmarks.h); 400
//                                    unreadable, 409 for another home, 413 too big,
//                                    503 no room
// Requests arrive on the HTTP task; settings are applied on the main loop.
class GamedayComponent : public Component, public AsyncWebHandler {
 public:
  void set_http(http_request::HttpRequestComponent *http) {
    this->http_ = http;
    this->logos_.set_http(http);
  }
  // Airline logos
  LogoCache &logos() { return this->logos_; }
  void set_time(time::RealTimeClock *time) { this->time_ = time; }
  // Registers the hotspot handler first, before any setup().
  void set_web_server_base(web_server_base::WebServerBase *base);
  void set_panel_layout(panel_layout::PanelLayout *p) { this->panels_ = p; }
  void add_on_action_callback(std::function<void(std::string)> &&cb) {
    this->action_callbacks_.push_back(std::move(cb));
  }
  void add_on_update_callback(std::function<void(const UpdateFields &)> &&cb) {
    this->callbacks_.push_back(std::move(cb));
  }

  void select_timezone(const std::string &option);
  std::string hostname() const;  // the device name, with its MAC suffix
  // Reads the planes again now.
  void refresh_now();

  // A home location has been saved.
  bool setup_done() const { return this->flag_(FLAG_SETUP); }
  // The first flight read since boot has been drawn. The boot screen waits
  // for it (boot.yaml, boot_hide).
  bool board_ready() const { return this->board_ready_; }
  void show_join_address();
  // The Wi-Fi answered with a sign-in page (captive.h) and no read has worked
  // since. The boot screen says so over the board (boot.yaml).
  bool captive() const { return this->captive_; }
  // Bench only: read some other address in place of captive.h's kProbeUrl,
  // such as a host on the LAN that answers like a portal. Pass a string
  // literal: only the pointer is kept, and the probe task reads it.
  void set_probe_url(const char *url) { this->probe_url_.store(url); }
  // Bodies read; excludes ~6 KB headers/TLS per request.
  uint64_t read_bytes() const { return this->read_bytes_.load() + this->logos_.bytes_downloaded(); }
  uint32_t requests() const { return this->requests_.load(); }
  // True while a boot screen hold that started at since_ms should go on: until
  // the first flights are drawn, at most kBootHoldMs. 0 means no hold runs.
  bool boot_hold(uint32_t since_ms) const {
    return !this->board_ready_ && since_ms != 0 && millis() - since_ms < kBootHoldMs;
  }
  // Stored inverted so panels from before this setting keep showing it.
  bool show_boot_address() const { return !this->flag_(FLAG_NOBOOTADDR); }
  // True once when the address moved since last saved
  bool boot_ip_changed(const std::string &ip);
  void set_show_boot_address(bool on) { this->set_flag_(FLAG_NOBOOTADDR, !on); }
  // Stored inverted (a "manual" bit) so panels flashed before this existed
  // come up with auto on without touching their saved preferences.
  bool tz_auto() const { return !this->flag_(FLAG_TZMANUAL); }
  void set_tz_auto(bool on) { this->set_flag_(FLAG_TZMANUAL, !on); }
  bool clock_large() const { return (this->prefs8_.sizes & SIZE8_CLOCK) != 0; }
  bool text_large() const { return (this->prefs8_.sizes & SIZE8_TEXT) != 0; }
  Sizes sizes() const { return Sizes{this->clock_large(), this->text_large()}; }
  void set_clock_size(int size) { this->set_size8_(SIZE8_CLOCK, size); }
  void set_text_size(int size) { this->set_size8_(SIZE8_TEXT, size); }
  // The whole panel, every module.
  int panel_w() const { return board_px(this->panels_ != nullptr ? this->panels_->cols() : 1); }
  int panel_h() const { return kBoardRows * (this->panels_ != nullptr ? this->panels_->rows() : 1); }
#ifdef USE_LVGL
  // The map, sky and backdrop the view paints; nullptr without PSRAM.
  AppPics *pics() const { return this->pics_; }
#endif
  // "Install updates automatically", off unless the owner turns it on.
  bool auto_update() const { return this->prefs6_.auto_update != 0; }
  void set_auto_update(bool on);
  // Heat and power protection (guard.h). guard_brightness() is what the
  // display gets for the owner's Brightness; it runs from on_boot before
  // setup(), so it loads the power log itself the first time.
  // 0 stops the HUB75 driver; relight needs gd_repaint.
  uint8_t guard_brightness(uint8_t want, bool idle = true);
  // A connect card's code is up: brighter
  void set_card_floor(bool on);
  // Owner's choice beats night brightness until morning.
  void note_brightness();
  void set_idle(int show);
  void set_idle_dim(int level);
  void set_night(bool on);
  void set_night_start(int minute);
  void set_night_end(int minute);
  void set_night_bri(int level);
  // The chip temperature sensor's readings (firmware/pages/guard.yaml).
  void set_chip_temp(float c);
  // What the panel's corner says: 0 nothing, 1 too warm, 2 check power.
  uint8_t guard_mark() const { return (uint8_t) ::espn::guard_mark(this->heat_.step, this->power_log_.capped != 0); }
  // The owner's clear of the power cap: /gameday/action?do=power_ok.
  void clear_power_cap();
  // "Follow beta": the update entity reads the beta manifest instead of the
  // release one. Off unless the owner turns it on; only in builds with
  // beta_channel (the release builds, gameday-common.yaml).
#ifdef GAMEDAY_BETA_CHANNEL
  void set_beta_channel(http_request::HttpRequestUpdate *update, const char *stable, const char *beta) {
    this->beta_update_ = update;
    this->stable_source_ = stable;
    this->beta_source_ = beta;
  }
  bool follow_beta() const { return this->follow_beta_ != 0; }
#else
  bool follow_beta() const { return false; }
#endif
  void set_follow_beta(bool on);
  // The update feed's second host (update_mirror.h): `mirror` is `source`
  // on the mirror, `beta_mirror` the beta manifest there. Only in a build
  // that configures update_mirror; the release builds have none.
#ifdef GAMEDAY_UPDATE_MIRROR
  void set_update_mirror(http_request::HttpRequestUpdate *update, const char *source, const char *mirror,
                         const char *beta_mirror) {
    this->mirror_update_ = update;
    this->primary_source_ = source;
    this->mirror_source_ = mirror;
    this->beta_mirror_source_ = beta_mirror;
  }
#endif

  void setup() override;
  void loop() override;
  void dump_config() override;
  // Marks the restart as asked for, in the boot log (health.h).
  void on_shutdown() override;
  float get_setup_priority() const override { return setup_priority::LATE; }
#ifdef USE_GAMEDAY_ARCADE
  // Pauses other downloads, as an install does
  void arcade_hold(bool on);
  http_request::HttpRequestComponent *arcade_http() { return this->http_; }
  // The device page presses this one
  void set_arcade(ArcadeButton *b) { this->arcade_ = b; }
#endif

  // AsyncWebHandler (HTTP task)
  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;
  // POST /gameday/landmarks streams its body here first.
  void handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) override;

 protected:
  static constexpr uint32_t kBootHoldMs = 10 * 1000;

  // ---- Settings ----
  // Every blob keeps its key, layout and size from the scoreboard firmware
  // this grew from: one that changes size fails to load and resets, and an
  // older build put back must still read it. Fields marked unused hold what
  // that firmware saved.
  static constexpr uint8_t FLAG_TZMANUAL = 32;     // timezone was picked by hand; page must not override
  static constexpr uint8_t FLAG_SETUP = 64;        // a home location has been saved at least once
  static constexpr uint8_t FLAG_NOBOOTADDR = 128;  // skip the address flash on a configured panel's boot
  static constexpr uint8_t FLAGS_DEFAULT = 2 | 4 | 8 | 16;  // the scoreboard's own defaults

  struct Prefs {
    uint8_t league;    // unused
    uint32_t team_id;  // unused
    uint8_t tz_index;
    uint8_t flags;
  } __attribute__((packed));
  static_assert(sizeof(Prefs) == 7, "Prefs keeps its size, or the timezone and setup reset");
  struct Prefs6 {
    uint8_t auto_update;  // 1 = install new releases on its own
    int32_t tried_day;    // espn::auto_update_day() of the last install try, 0 = never
  } __attribute__((packed));
  static_assert(sizeof(Prefs6) == 5, "Prefs6 keeps its size, or automatic installs reset");
  struct Prefs8 {
    uint8_t unused[3];
    uint8_t sizes;  // SIZE8_*, 0 is both Normal
  } __attribute__((packed));
  static_assert(sizeof(Prefs8) == 4, "Prefs8 keeps its size, or the clock and text sizes reset");
  static constexpr uint8_t SIZE8_CLOCK = 1;
  static constexpr uint8_t SIZE8_TEXT = 2;
  struct IdlePrefs {
    uint8_t idle;
    uint8_t dim;           // Off or dim's level, 0 = dark
    uint8_t night_on;
    uint8_t night_bri;     // night brightness, 1-255
    uint16_t night_start;  // minutes after local midnight
    uint16_t night_end;
    uint8_t spare[4];
  } __attribute__((packed));
  static_assert(sizeof(IdlePrefs) == 12, "IdlePrefs is saved as it is: a new size resets every setting in it");

  ESPPreferenceObject pref_;
  Prefs prefs_{};
  ESPPreferenceObject pref6_;
  Prefs6 prefs6_{};
  ESPPreferenceObject pref8_;
  Prefs8 prefs8_{};
  ESPPreferenceObject idle_pref_;
  IdlePrefs idle_prefs_{};
  ESPPreferenceObject app_pref_;
  ESPPreferenceObject app_more_pref_;
  ESPPreferenceObject app_follow_pref_;
  ESPPreferenceObject app_link_pref_;

  bool flag_(uint8_t f) const { return (this->prefs_.flags & f) != 0; }
  void set_flag_(uint8_t f, bool on);
  void set_size8_(uint8_t f, int size);
  void save_prefs_() { this->pref_.save(&this->prefs_); }
  void save_idle_prefs_() { this->idle_pref_.save(&this->idle_prefs_); }
  void apply_timezone_();
  // A saved home ends setup, once.
  void check_setup_done_();
  void handle_set_(AsyncWebServerRequest *request);
  void apply_set_(const std::vector<std::pair<std::string, std::string>> &kv);
#ifdef USE_GAMEDAY_SAVED_NETWORKS
  void handle_wifi_(AsyncWebServerRequest *request);
#endif

  // ---- The page's state ----
  void rebuild_state_();  // main loop only
  // PSRAM, so a long document cannot split internal RAM
  using StateJson = std::basic_string<char, std::char_traits<char>, PsramAllocator<char>>;
  StateJson current_state_json_();
  std::mutex state_mutex_;
  StateJson state_json_{"{}"};
  // The "health" object, read live on each GET /gameday/state (HTTP task).
  std::string health_json_();
  ::espn::Restart start_reason_{::espn::Restart::NONE};
  bool boot_clock_noted_{false};  // boot_log_clock() ran
  // Loop stack bytes never used, read every 10 s.
  std::atomic<uint32_t> loop_stack_free_{0};

  // ---- Heat and power (guard.h) ----
  // Main loop only; the HTTP task reads their small fields for the health block.
  void load_power_log_();
  void save_power_log_();
  ::espn::HeatGuard heat_;
  ::espn::PowerLog power_log_{};
  bool card_floor_{false};
  ESPPreferenceObject power_pref_;
  bool power_loaded_{false};
  bool power_settled_{false};  // ran kPowerSettledMs without a brownout

  // ---- Wi-Fi history (wifi_history.h) ----
  // Sampled and fed link changes on the main loop, read as the "wifi" object
  // of GET /gameday/state on the HTTP task.
  void wifi_tick_();
  std::string wifi_json_();
  ::espn::WifiHistory wifi_hist_;
  std::mutex wifi_mutex_;
  uint32_t wifi_sample_ms_{0};
  bool wifi_up_{false};  // under wifi_mutex_, as is wifi_rssi_
  int8_t wifi_rssi_{0};  // the last sample
  uint32_t wifi_reason_seen_{0};  // wifi_reason_seq when the link last came up

  // ---- What the panel shows ----
  ::espn::App *app_{nullptr};  // the flights (app_flights.h), in PSRAM
  ::espn::MainView main_view_{::espn::MainView::APP};
  // Draws what is up now; the page's state follows it, except on a timed redraw.
  void redraw_(bool timed = false);
  void app_fields_(UpdateFields &f);
  void mark_board_ready_();
  bool board_ready_{false};
  bool app_shown_{false};    // what the flights were last told
  bool icon_wait_{false};    // drawn without a logo still downloading
  uint32_t app_drawn_ms_{0};
#ifdef USE_LVGL
  AppPics *pics_{nullptr};
#endif
  int64_t epoch_() const { return this->clock_set_() ? (int64_t) this->time_->timestamp_now() : 0; }
  void fire_action_(const std::string &name);
  void apps_setup_();
  bool app_set_(const std::string &key, const std::string &value);

  // ---- Off or dim, and night (idle.h) ----
  ::espn::IdleState idle_;
  ::espn::NightOverride night_;  // owner set brightness during these night hours
  uint32_t idle_tick_ms_{0};
  // Fires the "dim" action when brightness should change; true: redraw.
  bool idle_update_();
  void idle_tick_();
  void dim_soon_();

  // ---- Reads ----
  // One read runs on its own FreeRTOS task so the display loop never waits on
  // the network. The main loop fills a Job, the worker performs the request
  // and parsing into it, and the main loop applies the result.
  struct Job {
    uint32_t generation{0};
    // No time server answer yet: read only the Date header of a reply.
    bool need_clock{false};
    int64_t clock_epoch{0};    // 0 when there was no reply or no usable date
    uint32_t clock_got_ms{0};  // millis() when the reply's headers arrived
    // Else the flights' next read.
    ::espn::AppRequest req;
    int64_t now{0};
    bool ok{false};
    ::espn::AppResult result;
  };
  Job &new_job_();
  void start_worker_();
  static void worker_(void *arg);
  void run_job_();
  bool worker_held_(uint32_t now) const;
  void apply_job_();
  void start_clock_job_();
  void apply_clock_job_();
  void start_app_job_();
  std::shared_ptr<http_request::HttpContainer> open_(const ::espn::AppRequest &req);
  uint32_t busy_since_ms_{0};  // millis() when the worker task was started
  // No worker starts until worker_held_ ends; 0 never.
  uint32_t worker_gave_up_ms_{0};
  uint32_t worker_id_{0};  // PsramTasks' id of the last worker started
  // Bumped by the main loop when it abandons a worker, read by the worker.
  std::atomic<uint32_t> worker_seq_{0};
  Job job_;
  uint32_t generation_{0};  // bumped by a settings change
  bool busy_{false};
  // Set by the worker once job_ is complete. An atomic store and load (not
  // volatile) order the worker's writes to job_ before the main loop's reads
  // of it on the other core.
  std::atomic<bool> job_done_{false};
  uint32_t read_ms_{0};    // millis() the last flight read started, 0: due now
  uint32_t fails_{0};      // failed reads this boot
  uint32_t fail_streak_{0};  // since the last good one
  // Written by the fetch task, read by the main loop and the HTTP task.
  std::atomic<uint64_t> read_bytes_{0};
  std::atomic<uint32_t> requests_{0};
  std::atomic<uint32_t> ok_reads_{0};   // good HTTPS answers: the network is open
  std::atomic<int> read_status_{0};     // the last flight read's, 0 for no answer
  std::atomic<uint32_t> answer_ms_{0};  // millis() when it came, 0 before the first

  // ---- The clock ----
  // Boot, before the first read: Wi-Fi is up but the clock is not set yet.
  void wait_for_clock_();
  bool clock_set_() const { return this->time_ != nullptr && this->time_->now().is_valid(); }
  uint32_t not_ready_ms_{0};    // the last look while Wi-Fi or the clock was missing
  uint32_t wifi_up_ms_{0};      // millis() when the loop first saw Wi-Fi this boot, 0 = not yet
  uint32_t sntp_asked_ms_{0};   // millis() of the last nudge to the time server, 0 = none since Wi-Fi came up
  uint32_t http_clock_ms_{0};   // millis() of the last Date header read, 0 = none since Wi-Fi came up
  bool clock_approx_{false};    // the clock came from a Date header and no time server has answered since
  bool startup_logged_{false};

  // ---- Sign-in Wi-Fi (captive.h) ----
  // The probe runs on its own short task, since it is needed before the clock
  // is set, when no flight read runs.
  void captive_tick_();
  void set_captive_(bool on);
  void start_probe_();
  static void probe_task_(void *arg);
  bool captive_{false};
  // The probe saw a sign-in page while flight reads were still fine: the
  // flights are read at once, and captive_ is set only if that read fails.
  bool captive_suspect_{false};
  uint32_t suspect_fails_mark_{0};
  bool probe_running_{false};     // main loop: a probe task is out
  bool probe_join_done_{false};   // probed since Wi-Fi last came up
  uint32_t probe_ms_{0};          // millis() the last probe started
  uint32_t probe_join_ms_{0};     // millis() Wi-Fi came up, 0 while it is down
  uint32_t probe_ok_mark_{0};     // ok_reads_ when the last probe started
  std::atomic<const char *> probe_url_{::espn::kProbeUrl};
  // Written by the probe task, read by the main loop once probe_done_ is set.
  std::atomic<bool> probe_done_{false};
  std::atomic<uint8_t> probe_result_{0};

  // The panel's address along the bottom, after a join
  uint32_t join_addr_ms_{0};
  bool join_addr_shown_{false};

  // ---- Updates (auto_update.h) ----
  void auto_update_tick_();
  uint32_t auto_update_ms_{0};      // last look
  int32_t auto_update_checked_{0};  // the night the manifest was read for it
  uint32_t auto_update_check_ms_{0};
  int32_t auto_update_skipped_{0};  // the night it last logged skipping a rolled-back release
  int32_t auto_update_new_{0};      // the night it last logged WAIT_NEW
  // The install under way and the release that rolled back here, in its own
  // blob so Prefs6 keeps its size (auto_update.h, UpdateMark).
  ESPPreferenceObject update_mark_pref_;
  ::espn::UpdateMark update_mark_{};
  ESPPreferenceObject update_seen_pref_;
  ::espn::UpdateSeen update_seen_{};
  bool update_installing_{false};  // the update entity is installing, mark written
  // No new downloads from install start to its end
  bool install_hold_{false};
  void install_hold_end_();
  void settle_update_mark_();
  void update_state_changed_();
  // A fetch or logo download under way
  bool downloading_() const;
#ifdef GAMEDAY_BETA_CHANNEL
  http_request::HttpRequestUpdate *beta_update_{nullptr};
  const char *stable_source_{nullptr};
  const char *beta_source_{nullptr};
  ESPPreferenceObject beta_pref_;
  uint8_t follow_beta_{0};  // 1 = read the beta manifest
  void apply_channel_();
  uint32_t channel_read_ms_{0};  // last read asked of this channel
  uint8_t channel_retries_{0};
  bool offer_off_channel_() const;
  void channel_tick_();
#endif
#ifdef GAMEDAY_UPDATE_MIRROR
  http_request::HttpRequestUpdate *mirror_update_{nullptr};
  const char *primary_source_{nullptr};
  const char *mirror_source_{nullptr};
  const char *beta_mirror_source_{nullptr};
  uint32_t mirror_since_ms_{0};
  bool on_mirror_{false};
  bool mirror_answered_{false};
  void mirror_tick_();
  void use_primary_();
#endif

  // ---- Map landmarks (landmarks.h) ----
  // One set in PSRAM, kept in NVS.
  void land_load_();
  void land_post_(AsyncWebServerRequest *request);  // on the HTTP task
  void land_take_(uint8_t *p, size_t n);             // on the main loop
  const char *land_state_(int32_t lat_e4, int32_t lon_e4, bool home) const;
  ::espn::LandSet land_{};
  uint8_t *land_stage_{nullptr};  // the HTTP task only
  size_t land_got_{0};
  bool land_bad_{false};
  bool land_saved_{false};  // false: kept only until restart
  std::atomic<uint32_t> land_home_{::espn::kLandNoHome};

  // Registered first so hotspot phones get Wi-Fi setup. HTTP task.
  class HotspotHandler : public AsyncWebHandler {
   public:
    bool canHandle(AsyncWebServerRequest *request) const override;
    void handleRequest(AsyncWebServerRequest *request) override;
  };
  HotspotHandler hotspot_handler_;

  http_request::HttpRequestComponent *http_{nullptr};
  time::RealTimeClock *time_{nullptr};
  web_server_base::WebServerBase *base_{nullptr};
  panel_layout::PanelLayout *panels_{nullptr};
  LogoCache logos_;
  std::vector<std::function<void(const UpdateFields &)>> callbacks_;
  std::vector<std::function<void(std::string)>> action_callbacks_;
#ifdef USE_GAMEDAY_ARCADE
  ArcadeButton *arcade_{nullptr};
#endif
};

class UpdateTrigger : public Trigger<const UpdateFields &> {
 public:
  explicit UpdateTrigger(GamedayComponent *parent) {
    parent->add_on_update_callback([this](const UpdateFields &f) { this->trigger(f); });
  }
};

// Fires on the main loop for POST /gameday/action?do=<name>.
class ActionTrigger : public Trigger<std::string> {
 public:
  explicit ActionTrigger(GamedayComponent *parent) {
    parent->add_on_action_callback([this](std::string name) { this->trigger(std::move(name)); });
  }
};

}  // namespace gameday
}  // namespace esphome
