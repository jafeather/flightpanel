#include "gameday.h"

#include "esphome/components/json/json_util.h"
#include "esphome/components/network/util.h"
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#include <algorithm>
#include <cstring>
#include <strings.h>
#include <vector>

#include "app_flights.h"
#include "flights.h"
#include "http_date.h"
#include "logo_lru.h"
#include "panel_text.h"
#include "board_view.h"
#include "connect_card.h"
#include "psram_tasks.h"
#include "timezones.h"
#include "timezones_parsed.h"

#ifdef GAMEDAY_TZ_PARSED
#include "esphome/components/time/posix_tz.h"
#endif
#ifdef USE_UPDATE
#include "esphome/components/http_request/update/http_request_update.h"
#include "esphome/components/update/update_entity.h"
#include <esp_ota_ops.h>
#include <esp_system.h>
#endif
#ifdef USE_GAMEDAY_SAVED_NETWORKS
#include "esphome/components/saved_networks/saved_networks.h"
#endif
#ifdef USE_GAMEDAY_CRASH_REPORT
#include "esphome/components/crash_report/crash_report.h"
#endif
#ifdef USE_CAPTIVE_PORTAL
#include "esphome/components/captive_portal/captive_portal.h"
#endif
#ifdef USE_WIFI
#include "esphome/components/wifi/wifi_component.h"
#include <esp_event.h>
#include <esp_wifi.h>
#endif

#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_sntp.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <nvs.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sys/time.h>

namespace esphome {
namespace gameday {

static const char *const TAG = "gameday";

static_assert(::espn::kResetPowerOn == ESP_RST_POWERON && ::espn::kResetSoftware == ESP_RST_SW &&
                  ::espn::kResetPanic == ESP_RST_PANIC && ::espn::kResetWdt == ESP_RST_WDT &&
                  ::espn::kResetBrownout == ESP_RST_BROWNOUT && ::espn::kResetUsb == ESP_RST_USB &&
                  ::espn::kResetPowerGlitch == ESP_RST_PWR_GLITCH && ::espn::kResetCpuLockup == ESP_RST_CPU_LOCKUP,
              "health.h reset reasons no longer match esp_reset_reason_t");

// Survives a restart, a crash and a watchdog (health.h). Keep it the only
// RTC_NOINIT variable in the firmware: one placed before it in link order
// would move it, and the first start after an update would read an invalid
// log and lose the boot count, the last fault and the planned flag.
RTC_NOINIT_ATTR static ::espn::BootLog boot_log;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

// For the crash report (components/crash_report): this start is a restart
// the firmware asked for. It sets up before setup() below clears the flag.
bool boot_was_planned() { return ::espn::boot_log_valid(boot_log) && boot_log.planned != 0; }

// Read once, before any change at boot overwrites it
static bool panel_off_at_start() {
#ifdef USE_GAMEDAY_ARCADE
  static const bool off = ::espn::arcade_panel_off(boot_log, GAMEDAY_RESET_REASON, arcade_returned());
#else
  static const bool off = ::espn::boot_log_panel_off(boot_log, GAMEDAY_RESET_REASON);
#endif
  return off;
}

bool boot_panel_was_off() { return panel_off_at_start(); }

void note_panel_power(bool on) {
  panel_off_at_start();
  ::espn::boot_log_panel(boot_log, on);
}

static const char *const USER_AGENT = ::espn::kUserAgent;

static const uint32_t MINUTE = 60 * 1000;
// For the panel's own trouble (a fetch task that never finished or could not
// start). A failed read backs off in the flights instead (app_flights.cpp).
static const uint32_t RETRY_INTERVAL = MINUTE;
// Wi-Fi and the clock are re-checked this often at boot: every second waited
// here is a second of boot screen.
static const uint32_t NOT_READY_INTERVAL = 500;
// With Wi-Fi up and the clock still unset, the time server is asked again this
// often. lwIP's own wait for a reply is 15 s, so a slow answer is never cut off.
static const uint32_t SNTP_ASK_INTERVAL = 15 * 1000;
// A time server usually answers within about a second of Wi-Fi. With none
// this long after (a network that blocks NTP, or a slow one), the clock is set
// from the Date header of a web reply instead, and a failed read is tried
// again this often. Any HTTPS address will do: only the headers are read.
static const uint32_t HTTP_CLOCK_WAIT = 5 * 1000;
static const uint32_t HTTP_CLOCK_RETRY = 30 * 1000;
static const char *const HTTP_CLOCK_URL = "https://www.gstatic.com/generate_204";
// Install updates automatically: how often loop() looks, and how long a
// manifest read gets before its answer is used (the HTTP timeout is 20 s,
// plus one read from the mirror in a build that configures update_mirror,
// update_mirror.h).
static const uint32_t AUTO_UPDATE_TICK = 10 * 1000;
static const uint32_t AUTO_UPDATE_CHECK_WAIT = 2 * MINUTE;
// Longest an install waits on downloads under way
static const uint32_t INSTALL_QUIET_WAIT = 25 * 1000;
static const uint32_t UPDATE_RECHECK_DELAY = 2 * 1000;
// Follow beta: retry a missed read this often
static const uint32_t CHANNEL_RETRY = 30 * 1000;
static const uint8_t CHANNEL_RETRIES = 4;  // then the 6-hourly read
// After an install, how long the new firmware runs before the update counts
// as taken: past safe_mode's one minute, when the bootloader can no longer
// roll it back.
static const uint32_t UPDATE_GOOD_BOOT = 2 * MINUTE;
// The Wi-Fi signal is read this often; each minute keeps the mean.
static const uint32_t WIFI_SAMPLE_INTERVAL = 10 * 1000;
// Past the request's own timeouts, for a read that trickles on.
static const uint32_t WORKER_DEADLINE = 120 * 1000;
// A cut worker ends after its current 1 KB read.
static const uint32_t WORKER_PARK_WAIT = 10 * MINUTE;
static const uint32_t IDLE_TICK = 1000;

// Feeds the parser straight from the HTTP socket so a reply never has to sit
// in RAM as a whole. Adds what it read to `counter` when done.
class ContainerReader final : public ::espn::AppStream {
 public:
  ContainerReader(std::shared_ptr<http_request::HttpContainer> container, std::atomic<uint64_t> &counter)
      : container_(std::move(container)), counter_(counter) {}
  ~ContainerReader() override { this->counter_ += this->total_; }
  ContainerReader(const ContainerReader &) = delete;
  ContainerReader &operator=(const ContainerReader &) = delete;

  int read() override { return this->fill_() ? static_cast<unsigned char>(this->buf_[this->pos_++]) : -1; }

  size_t readBytes(char *dst, size_t n) override {
    size_t copied = 0;
    while (copied < n) {
      if (!this->fill_())
        break;
      size_t take = std::min(n - copied, this->len_ - this->pos_);
      memcpy(dst + copied, this->buf_ + this->pos_, take);
      this->pos_ += take;
      copied += take;
    }
    return copied;
  }

  int peek() override { return this->fill_() ? static_cast<unsigned char>(this->buf_[this->pos_]) : -1; }

  DeserializationError json(JsonDocument &doc, JsonDocument &filter, uint8_t nesting) override {
    return deserializeJson(doc, *this, DeserializationOption::Filter(filter),
                           DeserializationOption::NestingLimit(nesting));
  }

  size_t total() const { return this->total_; }

 private:
  bool fill_() {
    if (this->pos_ < this->len_)
      return true;
    // A worker given up on stops reading.
    if (this->eof_ || PsramTasks::cut_self()) {
      this->eof_ = true;
      return false;
    }
    int n = this->container_->read(this->buf_, sizeof(this->buf_));
    if (n <= 0) {
      this->eof_ = true;
      return false;
    }
    this->pos_ = 0;
    this->len_ = (size_t) n;
    this->total_ += (size_t) n;
    return true;
  }

  std::shared_ptr<http_request::HttpContainer> container_;
  std::atomic<uint64_t> &counter_;
  uint8_t buf_[1024];
  size_t pos_{0};
  size_t len_{0};
  size_t total_{0};
  bool eof_{false};
};
// ---- GamedayComponent ------------------------------------------------------

#ifdef USE_PSRAM
// Keep parsing and /gameday/state in PSRAM because internal RAM is the
// heap that runs out
static json::SpiRamAllocator json_psram;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
#endif

#ifdef USE_WIFI
// The reason the connection ended, set on the event task. ESPHome's own
// handler logs it but keeps nothing; wifi_tick_() reads it when the link goes
// down, and the sequence says whether one came since the link was up.
static std::atomic<int> wifi_reason{0};           // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
static std::atomic<uint32_t> wifi_reason_seq{0};  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

static void on_wifi_disconnected(void *, esp_event_base_t, int32_t, void *data) {
  // ESPHome marks the link down when its main loop handles this same event,
  // so the one that ended a connection still finds it up. The retries after
  // it (no AP found, a failed sign-in) don't, and keep the first reason.
  auto *w = wifi::global_wifi_component;
  if (w != nullptr && !w->is_connected())
    return;
  wifi_reason.store(((wifi_event_sta_disconnected_t *) data)->reason);
  wifi_reason_seq.fetch_add(1);
}
#endif
void GamedayComponent::setup() {
#ifdef USE_PSRAM
  ::espn::set_json_allocator(&json_psram);
  ::espn::app_heap() = {[](size_t n) { return psram_alloc(n); }};
#endif
  // A restart keeps the wall clock, so a crash a moment ago has its time now.
  this->start_reason_ = ::espn::boot_log_start(boot_log, GAMEDAY_RESET_REASON, (uint32_t) App.get_build_time(),
                                               (int64_t) ::time(nullptr));
  ESP_LOGI(TAG, "Started by %s, start %u since the power came on", ::espn::restart_key(this->start_reason_),
           (unsigned) boot_log.boots);
  if (boot_log.fault != 0 && boot_log.fault_boot != boot_log.boots)
    ESP_LOGW(TAG, "Last trouble: %s, %u start(s) ago", ::espn::restart_key((::espn::Restart) boot_log.fault),
             (unsigned) (boot_log.boots - boot_log.fault_boot));
  this->load_power_log_();  // on_boot has normally done it already
#ifdef USE_WIFI
  // About 2 KB: a day of minutes and the last drops. Without PSRAM (or with
  // it full) there is no history and the "wifi" object only has the total.
  auto *rssi = (int8_t *) heap_caps_calloc(::espn::kWifiMinutes, 1, MALLOC_CAP_SPIRAM);
  auto *drops = (::espn::WifiDrop *) heap_caps_calloc(::espn::kWifiDrops, sizeof(::espn::WifiDrop), MALLOC_CAP_SPIRAM);
  if (rssi != nullptr && drops != nullptr) {
    this->wifi_hist_.attach(rssi, drops);
  } else {
    heap_caps_free(rssi);
    heap_caps_free(drops);
  }
  if (esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &on_wifi_disconnected, nullptr,
                                          nullptr) != ESP_OK)
    ESP_LOGW(TAG, "Can't follow Wi-Fi disconnects; drops will show no cause");
#endif
  this->logos_.setup();
  this->land_load_();
  this->pref_ = global_preferences->make_preference<Prefs>(fnv1_hash("gameday_prefs_v1"));
  if (!this->pref_.load(&this->prefs_)) {
    this->prefs_ = Prefs{};
    this->prefs_.tz_index = ::espn::kDefaultTimezone;
    this->prefs_.flags = FLAGS_DEFAULT;
  }
  if (this->prefs_.tz_index >= ::espn::kTimezoneCount)
    this->prefs_.tz_index = ::espn::kDefaultTimezone;
  this->pref8_ = global_preferences->make_preference<Prefs8>(fnv1_hash("gameday_prefs8_v1"));
  if (!this->pref8_.load(&this->prefs8_))
    this->prefs8_ = Prefs8{};
  this->pref6_ = global_preferences->make_preference<Prefs6>(fnv1_hash("gameday_prefs6_v1"));
  if (!this->pref6_.load(&this->prefs6_) || this->prefs6_.auto_update > 1)
    this->prefs6_ = Prefs6{};
  // Unsaved until changed: missing blob means defaults each boot.
  this->idle_pref_ = global_preferences->make_preference<IdlePrefs>(fnv1_hash("gameday_idle_v1"));
  if (!this->idle_pref_.load(&this->idle_prefs_) || this->idle_prefs_.idle >= ::espn::kIdleCount ||
      this->idle_prefs_.night_on > 1 || this->idle_prefs_.night_bri < ::espn::kNightBriMin ||
      this->idle_prefs_.night_start >= ::espn::kDayMinutes || this->idle_prefs_.night_end >= ::espn::kDayMinutes) {
    this->idle_prefs_ = IdlePrefs{};
    this->idle_prefs_.night_bri = ::espn::kNightBrightnessDefault;
    this->idle_prefs_.night_start = ::espn::kNightStartDefault;
    this->idle_prefs_.night_end = ::espn::kNightEndDefault;
  }
  this->apps_setup_();
#ifdef GAMEDAY_BETA_CHANNEL
  // Before the update entity's first check, which waits for the main loop.
  this->beta_pref_ = global_preferences->make_preference<uint8_t>(fnv1_hash("gameday_beta_v1"));
  if (!this->beta_pref_.load(&this->follow_beta_) || this->follow_beta_ > 1)
    this->follow_beta_ = 0;
  this->apply_channel_();
#endif
  this->settle_update_mark_();
#ifdef GAMEDAY_UPDATE_MIRROR
  // Any state the update entity publishes while it points at the mirror is
  // the mirror's answer (a failed read publishes nothing; mirror_tick_).
  if (this->mirror_update_ != nullptr)
    this->mirror_update_->add_on_state_callback([this]() {
      if (this->on_mirror_)
        this->mirror_answered_ = true;
    });
#endif
  this->apply_timezone_();
  if (this->time_ != nullptr)
    this->time_->add_on_time_sync_callback([this]() {
      if (!this->clock_approx_)
        return;
      ESP_LOGI(TAG, "Time server answered: clock no longer approximate");
      this->clock_approx_ = false;
      this->rebuild_state_();  // drops clock_approx
    });
  this->check_setup_done_();
  this->rebuild_state_();
  if (this->base_ != nullptr)
    this->base_->add_handler(this);
  // The page laid out before the sizes loaded.
  this->defer([this]() {
    this->fire_action_("layout");
    this->redraw_();
  });
}

std::string GamedayComponent::hostname() const { return std::string(App.get_name().c_str()); }

void GamedayComponent::dump_config() {
  ESP_LOGCONFIG(TAG, "Flight display (based on Apollo Automation Pulse):");
  ESP_LOGCONFIG(TAG, "  Timezone: %s", ::espn::kTimezones[this->prefs_.tz_index].name);
  ESP_LOGCONFIG(TAG, "  Flags: 0x%02X", this->prefs_.flags);
#ifdef GAMEDAY_BETA_CHANNEL
  ESP_LOGCONFIG(TAG, "  Follow beta: %s", this->follow_beta() ? "on" : "off");
#endif
}

void GamedayComponent::on_shutdown() { ::espn::boot_log_planned(boot_log); }

void GamedayComponent::loop() {
  PsramTasks::reap();
  bool logo_missed = false;
  const bool logo_ready = this->logos_.loop(logo_missed);
  // A waiting drawing takes the logo, or asks its next source
  if ((logo_ready || logo_missed) && this->icon_wait_)
    this->redraw_(true);
  if (millis() - this->auto_update_ms_ >= AUTO_UPDATE_TICK) {
    this->auto_update_ms_ = millis();
    this->loop_stack_free_.store(uxTaskGetStackHighWaterMark(nullptr), std::memory_order_relaxed);
    this->auto_update_tick_();
#ifdef GAMEDAY_BETA_CHANNEL
    this->channel_tick_();
#endif
    if (!this->power_settled_ && millis() >= ::espn::kPowerSettledMs) {
      // A settled run: the next brownout starts a new streak
      this->power_settled_ = true;
      if (::espn::power_log_settled(this->power_log_))
        this->save_power_log_();
    }
    if (!this->boot_clock_noted_ && this->time_ != nullptr && this->time_->now().is_valid()) {
      // A fault at a start with no clock yet: when it happened
      this->boot_clock_noted_ = true;
      ::espn::boot_log_clock(boot_log, (int64_t) this->time_->now().timestamp - esp_timer_get_time() / 1000000);
    }
  }
#ifdef GAMEDAY_UPDATE_MIRROR
  this->mirror_tick_();
#endif
  this->captive_tick_();
  this->wifi_tick_();
  if (this->join_addr_ms_ != 0 && !join_ticker_on(this->join_addr_ms_, millis())) {
    this->join_addr_ms_ = 0;
    if (this->join_addr_shown_)
      this->redraw_();
  }
#ifdef USE_CAPTIVE_PORTAL
  // Drain DNS bursts, or phones decide there's no internet.
  auto *portal = captive_portal::global_captive_portal;
  if (portal != nullptr && portal->is_active())
    for (int i = 0; i < 7; i++)
      portal->loop();
#endif
  // No new reads while an install starts
  if (this->install_hold_)
    return;
  if (millis() - this->idle_tick_ms_ >= IDLE_TICK) {
    this->idle_tick_ms_ = millis();
    this->idle_tick_();
  }
  // Views take turns and icons move between reads.
  const uint32_t every = this->app_ != nullptr && this->app_shown_ ? this->app_->redraw_ms() : 0;
  if (every != 0 && millis() - this->app_drawn_ms_ >= every)
    this->redraw_(true);
  if (this->busy_) {
    if (this->job_done_) {
      this->busy_ = false;
      this->busy_since_ms_ = 0;
      this->job_done_ = false;
      this->apply_job_();
      return;
    }
    // A worker that died without setting job_done_ would block the loop
    // forever and Refresh Now could never clear it. Give up eventually, but
    // not before a slow-but-honest read could have finished.
    if (millis() - this->busy_since_ms_ >= WORKER_DEADLINE) {
      ESP_LOGW(TAG, "Fetch task did not finish in %us, giving up on it", (unsigned) (WORKER_DEADLINE / 1000));
      this->busy_ = false;
      this->busy_since_ms_ = 0;
      this->worker_seq_++;  // a late finisher must not signal job_done_
      // Per-read timeouts let a trickle run on: cut it.
      PsramTasks::cut(this->worker_id_);
      this->worker_gave_up_ms_ = millis() | 1;
      if (!this->job_.need_clock) {
        this->fails_++;
        this->fail_streak_++;
      }
    }
    return;
  }
  if (this->worker_gave_up_ms_ != 0) {
    if (this->worker_held_(millis()))
      return;
    if (PsramTasks::running(this->worker_id_))
      ESP_LOGE(TAG, "The fetch task given up on never ended; starting another");
    this->worker_gave_up_ms_ = 0;
  }
  if (!network::is_connected() || !this->clock_set_()) {
    const uint32_t now = millis();
    if (now - this->not_ready_ms_ < NOT_READY_INTERVAL)
      return;
    this->not_ready_ms_ = now;
    this->wait_for_clock_();
    if (network::is_connected() && !this->clock_set_() && now - this->wifi_up_ms_ >= HTTP_CLOCK_WAIT &&
        (this->http_clock_ms_ == 0 || now - this->http_clock_ms_ >= HTTP_CLOCK_RETRY))
      this->start_clock_job_();
    return;
  }
  if (!this->startup_logged_) {
    this->startup_logged_ = true;
    const uint32_t now = millis();
    ESP_LOGI(TAG, "Startup: Wi-Fi and clock ready at %u ms, clock set %u ms after Wi-Fi%s", (unsigned) now,
             (unsigned) (this->wifi_up_ms_ != 0 ? now - this->wifi_up_ms_ : 0),
             this->clock_approx_ ? " (from a web server)" : "");
    // Night hours and the drawing depend on the time
    this->idle_update_();
    this->redraw_();
  }
  this->start_app_job_();
}

// ---- The clock ---------------------------------------------------------------
// lwIP's SNTP doubles its wait after each failed try, up to 150 s, and every
// try fails while Wi-Fi is down. A panel that spent minutes in Bluetooth
// setup joined Wi-Fi and then waited over two minutes for the next try, with
// no clock to read flights with. Ask as soon as Wi-Fi is up, and
// again until the clock is set; a restart sends at once and resets the wait.
void GamedayComponent::wait_for_clock_() {
  if (this->clock_set_())
    return;
  if (!network::is_connected()) {
    this->wifi_up_ms_ = 0;
    this->sntp_asked_ms_ = 0;
    this->http_clock_ms_ = 0;
    return;
  }
  const uint32_t now = millis();
  if (this->wifi_up_ms_ == 0)
    this->wifi_up_ms_ = now == 0 ? 1 : now;
  if (this->sntp_asked_ms_ != 0 && now - this->sntp_asked_ms_ < SNTP_ASK_INTERVAL)
    return;
  this->sntp_asked_ms_ = now == 0 ? 1 : now;
  if (esp_sntp_restart())
    ESP_LOGI(TAG, "Clock not set yet: asking the time server now");
}

// UDP 123 is blocked on some networks (guest Wi-Fi, some offices and
// schools), and then no time server ever answers: no clock meant no
// flights. Every web reply carries the time in its Date header, and the TLS
// certificate check means it is the server's and not a captive portal's.
void GamedayComponent::start_clock_job_() {
  const uint32_t now = millis();
  this->http_clock_ms_ = now == 0 ? 1 : now;
  this->new_job_().need_clock = true;
  this->start_worker_();
}

void GamedayComponent::apply_clock_job_() {
  const Job &j = this->job_;
  if (this->clock_set_())
    return;  // a time server answered meanwhile
  if (j.clock_epoch == 0) {
    ESP_LOGW(TAG, "Clock not set yet and no date from a web server; trying again in %us",
             (unsigned) (HTTP_CLOCK_RETRY / 1000));
    return;
  }
  // The header is in whole seconds, so on average half a second behind when
  // it was sent. Add that and the time since it arrived.
  int64_t ms = j.clock_epoch * 1000 + 500 + (int64_t) (millis() - j.clock_got_ms);
  struct timeval tv;
  tv.tv_sec = (time_t) (ms / 1000);
  tv.tv_usec = (suseconds_t) ((ms % 1000) * 1000);
  settimeofday(&tv, nullptr);
  this->clock_approx_ = true;
  ESP_LOGI(TAG, "No time server answer %us after Wi-Fi: clock set from a web reply's Date header until one answers",
           (unsigned) ((millis() - this->wifi_up_ms_) / 1000));
  this->fire_action_("clock_approx");  // gameday-common.yaml checks for an update
}

void GamedayComponent::fire_action_(const std::string &name) {
  for (auto &cb : this->action_callbacks_)
    cb(name);
}

// Saving a home location ends setup: the boot screen's code goes.
void GamedayComponent::check_setup_done_() {
  int32_t lat = 0, lon = 0;
  if (this->flag_(FLAG_SETUP) || this->app_ == nullptr || !this->app_->home(lat, lon, nullptr))
    return;
  this->prefs_.flags |= FLAG_SETUP;
  this->save_prefs_();
  this->fire_action_("setup_done");  // the setup screen listens for this
}

void GamedayComponent::show_join_address() {
  this->join_addr_ms_ = millis() | 1;
  this->redraw_();
}

// ---- Settings ------------------------------------------------------------------

void GamedayComponent::select_timezone(const std::string &option) {
  for (size_t i = 0; i < ::espn::kTimezoneCount; i++) {
    if (option != ::espn::kTimezones[i].name)
      continue;
    this->prefs_.tz_index = (uint8_t) i;
    this->save_prefs_();
    this->apply_timezone_();
    this->idle_update_();
    this->redraw_();
    return;
  }
  ESP_LOGW(TAG, "Unknown timezone option '%s'", option.c_str());
}

// Each flight service still gets its own rest between reads.
void GamedayComponent::refresh_now() {
  this->read_ms_ = 0;
  this->redraw_();
}

void GamedayComponent::set_flag_(uint8_t f, bool on) {
  uint8_t next = on ? (this->prefs_.flags | f) : (this->prefs_.flags & ~f);
  if (next == this->prefs_.flags)
    return;
  this->prefs_.flags = next;
  this->save_prefs_();
  this->rebuild_state_();
}

void GamedayComponent::set_size8_(uint8_t f, int size) {
  if (size < 0 || size >= ::espn::kSizeCount)
    return;
  const uint8_t next = size ? (this->prefs8_.sizes | f) : (this->prefs8_.sizes & ~f);
  if (next == this->prefs8_.sizes)
    return;
  this->prefs8_.sizes = next;
  this->pref8_.save(&this->prefs8_);
  ESP_LOGI(TAG, "Clock size %s, text size %s", this->clock_large() ? "Large" : "Normal",
           this->text_large() ? "Large" : "Normal");
  this->fire_action_("layout");
  this->redraw_();
}

void GamedayComponent::set_auto_update(bool on) {
  if (on == this->auto_update())
    return;
  this->prefs6_.auto_update = on ? 1 : 0;
  this->pref6_.save(&this->prefs6_);
  ESP_LOGI(TAG, "Install updates automatically: %s", on ? "on" : "off");
  this->rebuild_state_();
}

void GamedayComponent::load_power_log_() {
  if (this->power_loaded_)
    return;
  this->power_loaded_ = true;
  this->power_pref_ = global_preferences->make_preference<::espn::PowerLog>(fnv1_hash("gameday_power_v1"));
  if (!this->power_pref_.load(&this->power_log_))
    this->power_log_ = ::espn::PowerLog{};
  const bool brownout =
      ::espn::classify_restart((int) esp_reset_reason(), false, false) == ::espn::Restart::BROWNOUT;
  if (::espn::power_log_start(this->power_log_, brownout)) {
    // Now, not at the next flash write: a weak brick can brown out again
    // within the minute.
    this->save_power_log_();
    ESP_LOGW(TAG, "Brownout restart, %u in a row, %u in all", (unsigned) this->power_log_.streak,
             (unsigned) this->power_log_.brownouts);
  }
  if (this->power_log_.capped)
    ESP_LOGW(TAG, "Brightness capped at %u after brownouts, until cleared on the device page",
             (unsigned) ::espn::kPowerCap);
}

void GamedayComponent::save_power_log_() {
  this->power_pref_.save(&this->power_log_);
  global_preferences->sync();
}

uint8_t GamedayComponent::guard_brightness(uint8_t want, bool idle) {
  this->load_power_log_();
  if (idle) {
    const uint8_t owner = want;
    // Before setup(), zeros mean the owner's setting.
    want = ::espn::idle_brightness(want, this->idle_, this->idle_prefs_.night_bri, this->idle_prefs_.dim,
                                   this->night_.on);
    if (want == 0)
      return 0;
    if (this->card_floor_)
      want = ::espn::card_brightness(want, owner, kCardFloor, this->heat_.step, this->power_log_.capped != 0);
  }
  return ::espn::guarded_brightness(want, this->heat_.step, this->power_log_.capped != 0);
}

bool GamedayComponent::boot_ip_changed(const std::string &ip) {
  if (ip.empty())
    return false;
  auto pref = global_preferences->make_preference<uint32_t>(fnv1_hash("gameday_last_ip_v1"));
  const uint32_t now = fnv1_hash(ip);
  uint32_t was = 0;
  const bool known = pref.load(&was);
  if (known && was == now)
    return false;
  pref.save(&now);
  // The first address saved is no change
  return known;
}

void GamedayComponent::set_card_floor(bool on) {
  if (on == this->card_floor_)
    return;
  this->card_floor_ = on;
  this->dim_soon_();
}

void GamedayComponent::note_brightness() {
  if (!this->idle_.night || this->night_.on)
    return;
  ESP_LOGI(TAG, "Brightness changed in the night hours: keeping it until they end");
  this->night_.brightness_changed(true);
}

// ---- Off or dim, and night (idle.h) -------------------------------------------

void GamedayComponent::dim_soon_() {
  this->defer("idle_dim", [this]() { this->fire_action_("dim"); });
}

void GamedayComponent::set_idle(int show) {
  if (show < 0 || show >= ::espn::kIdleCount || show == this->idle_prefs_.idle)
    return;
  this->idle_prefs_.idle = (uint8_t) show;
  this->save_idle_prefs_();
  ESP_LOGI(TAG, "With no planes near: %s", show == (int) ::espn::IdleShow::OFF ? "off or dim" : "stays lit");
  this->idle_tick_();
  this->rebuild_state_();
}

void GamedayComponent::set_idle_dim(int level) {
  level = ::espn::clamp_idle_dim(level);
  if (level == this->idle_prefs_.dim)
    return;
  this->idle_prefs_.dim = (uint8_t) level;
  this->save_idle_prefs_();
  if (this->idle_.dim)
    this->dim_soon_();
  this->rebuild_state_();
}

void GamedayComponent::set_night(bool on) {
  if ((on ? 1 : 0) == this->idle_prefs_.night_on)
    return;
  this->idle_prefs_.night_on = on ? 1 : 0;
  this->save_idle_prefs_();
  ESP_LOGI(TAG, "Night hours: %s", on ? "on" : "off");
  this->idle_tick_();
  this->rebuild_state_();
}

void GamedayComponent::set_night_start(int minute) {
  if (minute < 0 || minute >= ::espn::kDayMinutes || minute == this->idle_prefs_.night_start)
    return;
  this->idle_prefs_.night_start = (uint16_t) minute;
  this->save_idle_prefs_();
  this->idle_tick_();
  this->rebuild_state_();
}

void GamedayComponent::set_night_end(int minute) {
  if (minute < 0 || minute >= ::espn::kDayMinutes || minute == this->idle_prefs_.night_end)
    return;
  this->idle_prefs_.night_end = (uint16_t) minute;
  this->save_idle_prefs_();
  this->idle_tick_();
  this->rebuild_state_();
}

void GamedayComponent::set_night_bri(int level) {
  level = ::espn::clamp_night_bri(level);
  if (level == this->idle_prefs_.night_bri)
    return;
  this->idle_prefs_.night_bri = (uint8_t) level;
  this->save_idle_prefs_();
  if (this->idle_.night)
    this->dim_soon_();
  this->rebuild_state_();
}

bool GamedayComponent::idle_update_() {
  ::espn::IdleInputs in;
  in.show = this->idle_prefs_.idle;
  in.night_on = this->idle_prefs_.night_on != 0;
  in.night_start = this->idle_prefs_.night_start;
  in.night_end = this->idle_prefs_.night_end;
  // By clock alone, so an overnight update restart stays dark.
  if (this->time_ != nullptr) {
    ESPTime t = this->time_->now();
    in.clock_valid = t.is_valid();
    in.minute = t.hour * 60 + t.minute;
  }
  in.connected = network::is_connected();
  in.lit = this->app_ != nullptr && in.clock_valid && this->app_->lit(this->epoch_());
  const ::espn::IdleState s = ::espn::idle_state(in);
  const ::espn::MainView mv = ::espn::main_view(s.night);
  const bool changed = mv != this->main_view_;
  this->main_view_ = mv;
  // The owner's change lasts until the night hours end.
  const bool was_override = this->night_.on;
  this->night_.update(in.clock_valid, s.night);
  const bool light = s.dim != this->idle_.dim || s.night != this->idle_.night || was_override != this->night_.on;
  this->idle_ = s;
  // Pictures hold still while the panel is dimmed
  ::espn::app_env().still = s.dim || (s.night && !this->night_.on);
  const bool on = mv == ::espn::MainView::APP;
  if (on != this->app_shown_ && this->app_ != nullptr) {
    this->app_shown_ = on;
    this->app_->shown(on);
  }
  if (changed)
    ESP_LOGI(TAG, "Showing %s", on ? "flights" : "the clock (night hours)");
  if (light) {
    ESP_LOGI(TAG, "Brightness: %s", s.dim ? "idle dim" : s.night && !this->night_.on ? "night hours" : "the owner's");
    this->dim_soon_();
  }
  return changed;
}

void GamedayComponent::idle_tick_() {
  const ::espn::IdleState before = this->idle_;
  if (this->idle_update_())
    this->redraw_();
  else if (before != this->idle_)
    this->rebuild_state_();  // the page's night_now and dark
}

// ---- Heat and power (guard.h) ---------------------------------------------------
void GamedayComponent::set_chip_temp(float c) {
  const uint8_t before = this->heat_.step;
  if (!this->heat_.feed(c, millis()))
    return;
  if (this->heat_.step > before)
    ESP_LOGW(TAG, "Chip at %.1f C: dimming to %u%% of the brightness setting", c,
             (unsigned) ::espn::kHeatPercent[this->heat_.step]);
  else
    ESP_LOGI(TAG, "Chip at %.1f C: back to %u%% of the brightness setting", c,
             (unsigned) ::espn::kHeatPercent[this->heat_.step]);
  this->fire_action_("guard");  // pages/guard.yaml applies the brightness and the corner mark
}

void GamedayComponent::clear_power_cap() {
  this->load_power_log_();
  if (!::espn::power_log_clear(this->power_log_))
    return;
  this->save_power_log_();
  ESP_LOGI(TAG, "Power cap cleared by the owner");
  this->fire_action_("guard");
}

// ---- Updates (auto_update.h) -----------------------------------------------------
void GamedayComponent::set_follow_beta(bool on) {
#ifdef GAMEDAY_BETA_CHANNEL
  if (on == this->follow_beta())
    return;
  this->follow_beta_ = on ? 1 : 0;
  this->beta_pref_.save(&this->follow_beta_);
  ESP_LOGI(TAG, "Follow beta: %s", on ? "on" : "off");
  this->apply_channel_();
  // Read the new manifest now, so the page shows what this channel offers.
  if (this->beta_update_ != nullptr) {
    this->channel_read_ms_ = millis();
    this->channel_retries_ = CHANNEL_RETRIES;
    this->beta_update_->update();
  }
  this->rebuild_state_();
#else
  (void) on;  // no beta channel in this build
#endif
}

#ifdef GAMEDAY_BETA_CHANNEL
void GamedayComponent::apply_channel_() {
#ifdef GAMEDAY_UPDATE_MIRROR
  this->on_mirror_ = false;
#endif
  if (this->beta_update_ != nullptr)
    this->beta_update_->set_source_url(this->follow_beta() ? this->beta_source_ : this->stable_source_);
}

// Still the other channel's offer, read before the switch
bool GamedayComponent::offer_off_channel_() const {
  if (this->beta_update_ == nullptr)
    return false;
  const std::string &v = this->beta_update_->update_info.latest_version;
  return !v.empty() && ::espn::offer_from_beta(v) != this->follow_beta();
}

// The switch's read was skipped or failed: again
void GamedayComponent::channel_tick_() {
  if (this->channel_retries_ == 0 || this->install_hold_ || millis() - this->channel_read_ms_ < CHANNEL_RETRY)
    return;
  if (!this->offer_off_channel_()) {
    this->channel_retries_ = 0;
    return;
  }
  this->channel_retries_--;
  this->channel_read_ms_ = millis();
  ESP_LOGI(TAG, "Follow beta: reading the %s manifest again", this->follow_beta() ? "beta" : "release");
  this->beta_update_->update();
}
#endif

#ifdef GAMEDAY_UPDATE_MIRROR
// Points the update entity back at the primary host for its channel.
void GamedayComponent::use_primary_() {
#ifdef GAMEDAY_BETA_CHANNEL
  this->apply_channel_();
#else
  this->on_mirror_ = false;
  this->mirror_update_->set_source_url(this->primary_source_);
#endif
}

// A failed manifest read or install on the primary gets one read from the
// mirror right away (update_mirror.h). Runs every loop: a refused connection
// fails in well under a second.
void GamedayComponent::mirror_tick_() {
  http_request::HttpRequestUpdate *u = this->mirror_update_;
  if (u == nullptr || this->install_hold_)
    return;
  ::espn::MirrorInputs in;
  in.on_mirror = this->on_mirror_;
  in.error = u->status_has_error();
  in.answered = this->mirror_answered_;
  in.waited_ms = millis() - this->mirror_since_ms_;
  // Only read when it matters: now() converts the time, and this runs every loop.
  in.clock_valid = in.error && this->time_ != nullptr && this->time_->now().is_valid();
  switch (::espn::mirror_step(in)) {
    case ::espn::MirrorStep::NONE:
      break;
    case ::espn::MirrorStep::NO_CLOCK:
      u->status_clear_error();
      break;
    case ::espn::MirrorStep::TRY_MIRROR: {
      const char *mirror = this->follow_beta() ? this->beta_mirror_source_ : this->mirror_source_;
      ESP_LOGW(TAG, "Update check or install failed; reading the mirror %s", mirror);
      this->on_mirror_ = true;
      this->mirror_answered_ = false;
      this->mirror_since_ms_ = millis();
      u->set_source_url(mirror);
      // So the mirror's own failure shows (FAILED below).
      u->status_clear_error();
      u->update();
      break;
    }
    case ::espn::MirrorStep::ANSWERED:
      // update_info keeps the mirror's firmware URL, so an install of this
      // update downloads from the mirror.
      ESP_LOGI(TAG, "Update mirror answered: %s at %s", u->update_info.latest_version.c_str(),
               u->update_info.firmware_url.c_str());
      this->use_primary_();
      break;
    case ::espn::MirrorStep::FAILED:
      // Cleared, or the next failure on the primary would look like this one.
      ESP_LOGW(TAG, "Update mirror failed too; the next check starts with the primary");
      u->status_clear_error();
      this->use_primary_();
      break;
    case ::espn::MirrorStep::TIMED_OUT:
      ESP_LOGW(TAG, "Update mirror didn't answer; the next check starts with the primary");
      this->use_primary_();
      break;
  }
}
#endif

// At boot, what became of the last install (auto_update.h, UpdateMark), and
// from now on, note every install as it starts.
void GamedayComponent::settle_update_mark_() {
#if defined(USE_UPDATE) && defined(ESPHOME_PROJECT_VERSION)
  if (App.get_updates().empty())
    return;
  this->update_mark_pref_ = global_preferences->make_preference<::espn::UpdateMark>(fnv1_hash("gameday_update_mark_v1"));
  if (!this->update_mark_pref_.load(&this->update_mark_))
    this->update_mark_ = ::espn::UpdateMark{};
  // Ended first so the copy the log lines below print is a string too.
  ::espn::update_mark_terminate(this->update_mark_);
  const ::espn::UpdateMark before = this->update_mark_;
  const std::string running = ESPHOME_PROJECT_VERSION;
  // A power cut in the new firmware's first minute rolls it back too, but
  // says nothing against the release, so that one is tried again.
  bool rolled_back = esp_ota_get_last_invalid_partition() != nullptr && esp_reset_reason() != ESP_RST_POWERON;
#ifdef USE_GAMEDAY_ARCADE
  // An arcade trip leaves its slot invalid
  rolled_back = rolled_back && !arcade_last_invalid();
#endif
  switch (::espn::update_mark_boot(this->update_mark_, running, rolled_back)) {
    case ::espn::UpdateOutcome::NONE:
      break;
    case ::espn::UpdateOutcome::PENDING:
      // Cleared only once this boot is past the point of rolling back; a
      // crash before then and the old firmware sees the mark instead.
      this->set_timeout("update_mark", UPDATE_GOOD_BOOT, [this]() {
        if (strncmp(this->update_mark_.installing, ESPHOME_PROJECT_VERSION, ::espn::kUpdateVersionLen) != 0)
          return;
        ESP_LOGI(TAG, "Update to %s took", ESPHOME_PROJECT_VERSION);
        this->update_mark_.installing[0] = '\0';
        this->update_mark_pref_.save(&this->update_mark_);
      });
      break;
    case ::espn::UpdateOutcome::ROLLED_BACK:
      ESP_LOGW(TAG, "Update to %s rolled back to %s; automatic installs will skip it", before.installing,
               running.c_str());
      break;
    case ::espn::UpdateOutcome::NOT_INSTALLED:
      ESP_LOGI(TAG, "Update to %s didn't finish; still on %s", before.installing, running.c_str());
      break;
  }
  if (memcmp(&before, &this->update_mark_, sizeof(before)) != 0)
    this->update_mark_pref_.save(&this->update_mark_);
  if (this->update_mark_.failed[0] != '\0')
    ESP_LOGW(TAG, "Update %s rolled back on this panel before", this->update_mark_.failed);
  this->update_seen_pref_ = global_preferences->make_preference<::espn::UpdateSeen>(fnv1_hash("gameday_update_seen_v1"));
  if (!this->update_seen_pref_.load(&this->update_seen_))
    this->update_seen_ = ::espn::UpdateSeen{};
  App.get_updates()[0]->add_on_state_callback([this]() { this->update_state_changed_(); });
#endif
}

#if defined(USE_UPDATE) && defined(ESPHOME_PROJECT_VERSION)
namespace {
// Reaches the entity's protected state from outside
struct UpdateStateAccess : update::UpdateEntity {
  static void republish_installing(update::UpdateEntity *u) {
    u->*(&UpdateStateAccess::state_) = update::UPDATE_STATE_INSTALLING;
    u->publish_state();
  }
};
}  // namespace
#endif

void GamedayComponent::update_state_changed_() {
#if defined(USE_UPDATE) && defined(ESPHOME_PROJECT_VERSION)
  update::UpdateEntity *u = App.get_updates()[0];
  if (u->state == update::UPDATE_STATE_INSTALLING) {
    if (this->update_installing_)
      return;  // a progress update
    // Written to flash before the download starts, since the next thing
    // this firmware may do is restart into the new one.
    this->update_installing_ = true;
    ::espn::update_mark_set(this->update_mark_.installing, u->update_info.latest_version);
    this->update_mark_pref_.save(&this->update_mark_);
    global_preferences->sync();
    // Other tasks' requests cut the download's watchdog to 5 s
    this->install_hold_ = true;
    this->logos_.pause(true);
    this->fire_action_("updating");
    // Queued ahead of the download's own defer
    this->defer([this]() {
      const uint32_t start = millis();
      while (this->install_hold_ && this->downloading_()) {
        if (millis() - start >= INSTALL_QUIET_WAIT) {
          ESP_LOGW(TAG, "Install: a download is still running; going ahead");
          break;
        }
        App.feed_wdt();
        delay(20);
      }
      if (millis() - start >= 100)
        ESP_LOGI(TAG, "Install: waited %u ms for downloads to finish", (unsigned) (millis() - start));
      // Queued behind the download, so runs once it ends
      this->defer([this]() { this->install_hold_end_(); });
    });
  } else if (this->update_installing_) {
    // A manifest read landing before the download starts
    if (this->install_hold_ && !static_cast<http_request::HttpRequestUpdate *>(u)->status_has_error()) {
      // Page and Home Assistant keep seeing it install
      UpdateStateAccess::republish_installing(u);
      return;
    }
    // Back from installing with no restart: it failed before the new image
    // was in place, and this firmware runs on. Not a rollback.
    ESP_LOGI(TAG, "Update to %s didn't install; still on %s", this->update_mark_.installing, ESPHOME_PROJECT_VERSION);
    this->update_installing_ = false;
    this->update_mark_.installing[0] = '\0';
    this->update_mark_pref_.save(&this->update_mark_);
    this->install_hold_end_();
    this->fire_action_("update_ended");
    // The offer may predate the newest publish
    bool recheck = true;
#ifdef GAMEDAY_UPDATE_MIRROR
    recheck = this->mirror_update_ == nullptr;  // mirror_tick_ reads on the error
#endif
    if (recheck)
      this->set_timeout("update_recheck", UPDATE_RECHECK_DELAY, [u]() { u->check(); });
  }
#endif
}

void GamedayComponent::install_hold_end_() {
  if (!this->install_hold_)
    return;
  this->install_hold_ = false;
  this->logos_.pause(false);
}

bool GamedayComponent::downloading_() const {
  return (this->busy_ && !this->job_done_) || this->logos_.busy() ||
         // A cut fetch still ends its current read
         (this->worker_gave_up_ms_ != 0 && PsramTasks::running(this->worker_id_));
}

void GamedayComponent::auto_update_tick_() {
#ifdef USE_UPDATE
  if (this->install_hold_ || this->time_ == nullptr || App.get_updates().empty())
    return;
  update::UpdateEntity *u = App.get_updates()[0];
  ESPTime now = this->time_->now();
  // Noted with the setting off too
  if (now.is_valid() && u->state == update::UPDATE_STATE_AVAILABLE) {
    const ESPTime ahead = ESPTime::from_epoch_local(now.timestamp + ::espn::kAutoUpdateNightShiftHours * 3600);
    if (::espn::update_seen_note(this->update_seen_, u->update_info.latest_version,
                                 ::espn::auto_update_day(ahead.year, ahead.day_of_year)))
      this->update_seen_pref_.save(&this->update_seen_);
  }
  if (!this->auto_update())
    return;
  ::espn::AutoUpdateInputs in;
  in.enabled = true;
  in.clock_valid = now.is_valid();
  in.hour = now.hour;
  in.minute = now.minute;
  in.today = ::espn::auto_update_day(now.year, now.day_of_year);
  in.tried_day = this->prefs6_.tried_day;
  in.checked_day = this->auto_update_checked_;
  uint8_t mac[6];
  get_mac_address_raw(mac);
  in.slot = ::espn::auto_update_slot(mac[4], mac[5]);
  in.check_done = millis() - this->auto_update_check_ms_ >= AUTO_UPDATE_CHECK_WAIT;
  in.available = u->state == update::UPDATE_STATE_AVAILABLE;
#ifdef GAMEDAY_BETA_CHANNEL
  if (this->offer_off_channel_())
    in.available = false;
#endif
  in.newer = ::espn::version_newer(u->update_info.latest_version, u->update_info.current_version);
  in.failed = ::espn::update_failed_here(this->update_mark_, u->update_info.latest_version);
  in.fresh = ::espn::update_seen_tonight(this->update_seen_, u->update_info.latest_version, in.today);
  switch (::espn::auto_update_step(in)) {
    case ::espn::AutoUpdateStep::IDLE:
      break;
    case ::espn::AutoUpdateStep::CHECK:
      ESP_LOGI(TAG, "Auto update: checking for a new release");
      this->auto_update_checked_ = in.today;
      this->auto_update_check_ms_ = millis();
      u->check();
      break;
    case ::espn::AutoUpdateStep::SKIP_FAILED:
      if (this->auto_update_skipped_ != in.today)
        ESP_LOGI(TAG, "Auto update: %s rolled back on this panel, not installing it on its own",
                 u->update_info.latest_version.c_str());
      this->auto_update_skipped_ = in.today;
      break;
    case ::espn::AutoUpdateStep::WAIT_NEW:
      if (this->auto_update_new_ != in.today)
        ESP_LOGI(TAG, "Auto update: %s is new tonight; it installs tomorrow night",
                 u->update_info.latest_version.c_str());
      this->auto_update_new_ = in.today;
      break;
    case ::espn::AutoUpdateStep::INSTALL:
      // Saved, and written to flash now, before the install starts: a power
      // cut partway through boots the old firmware, which must not try again
      // until tomorrow night.
      ESP_LOGI(TAG, "Auto update: installing %s (running %s)", u->update_info.latest_version.c_str(),
               u->update_info.current_version.c_str());
      this->prefs6_.tried_day = in.today;
      this->pref6_.save(&this->prefs6_);
      global_preferences->sync();
      u->perform();
      break;
  }
#endif
}

void GamedayComponent::apply_timezone_() {
  ::espn::app_env().tz = this->prefs_.tz_index;
#ifdef GAMEDAY_TZ_PARSED
  // ESPHome 2026.9+: no POSIX parser on the device, hand the clock the
  // pre-parsed rules (scripts/build_timezones.py keeps the table in step).
  const ::espn::TzParsed &p = ::espn::kTimezonesParsed[this->prefs_.tz_index];
  auto rule = [](const ::espn::TzRule &r) {
    time::DSTRule d{};
    d.time_seconds = r.time_seconds;
    d.day = r.day;
    d.type = (time::DSTRuleType) r.type;
    d.month = r.month;
    d.week = r.week;
    d.day_of_week = r.day_of_week;
    return d;
  };
  time::ParsedTimezone tz{};
  tz.std_offset_seconds = p.std_offset_seconds;
  tz.dst_offset_seconds = p.dst_offset_seconds;
  tz.dst_start = rule(p.dst_start);
  tz.dst_end = rule(p.dst_end);
  time::set_global_tz(tz);
#else
  if (this->time_ != nullptr)
    this->time_->set_timezone(::espn::kTimezones[this->prefs_.tz_index].posix);
#endif
}

// ---- Reads ------------------------------------------------------------------------

// Once the worker has it, job_ is the worker's.
GamedayComponent::Job &GamedayComponent::new_job_() {
  this->job_ = Job{};
  this->job_.generation = this->generation_;
  return this->job_;
}

void GamedayComponent::start_worker_() {
  this->job_done_ = false;
  this->busy_ = true;
  this->busy_since_ms_ = millis();
  // TLS plus a nested JSON parse needs a roomy stack; 16KB has headroom.
  // Stack in PSRAM; loop() frees it once parked.
  if (!PsramTasks::start(&GamedayComponent::worker_, "gameday_fetch", 16384, this, &this->worker_id_)) {
    ESP_LOGW(TAG, "Could not start the fetch task (largest free internal block %u bytes)",
             (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    this->busy_ = false;
    this->worker_gave_up_ms_ = millis() | 1;  // holds the next one RETRY_INTERVAL
  }
}

// A worker given up on owns job_ until it parks.
bool GamedayComponent::worker_held_(uint32_t now) const {
  if (this->worker_gave_up_ms_ == 0)
    return false;
  const uint32_t since = now - this->worker_gave_up_ms_;
  return since < RETRY_INTERVAL || (since < WORKER_PARK_WAIT && PsramTasks::running(this->worker_id_));
}

void GamedayComponent::worker_(void *arg) {
  auto *self = static_cast<GamedayComponent *>(arg);
  uint32_t mine = self->worker_seq_;
  self->run_job_();
  // Given up on: the loop no longer reads this Job.
  if (self->worker_seq_ == mine)
    self->job_done_ = true;
  PsramTasks::park();
}

// Main loop: the flights' next read, when one is due.
void GamedayComponent::start_app_job_() {
  if (this->app_ == nullptr || this->main_view_ != ::espn::MainView::APP) {
    this->mark_board_ready_();  // the night clock reads nothing
    return;
  }
  const int64_t epoch = this->epoch_();
  const uint32_t now = millis();
  if (!::espn::app_due(now, this->read_ms_, this->app_->poll_ms(epoch)))
    return;
  ::espn::AppRequest req;
  if (!this->app_->request(epoch, req)) {
    this->mark_board_ready_();  // no home yet, so no read is coming
    return;
  }
  Job &j = this->new_job_();
  j.req = std::move(req);
  j.now = epoch;
  this->read_ms_ = now | 1;
  this->start_worker_();
}

// Worker task: network and parsing only, no display or entity access.
void GamedayComponent::run_job_() {
  Job &j = this->job_;
  if (j.need_clock) {
    // Any status will do, a 404 or a 503 carries the date just the same.
    std::vector<http_request::Header> headers = {{"User-Agent", USER_AGENT}};
    this->requests_++;
    auto container = this->http_->get(HTTP_CLOCK_URL, headers, {"date"});
    if (container == nullptr) {
      ESP_LOGW(TAG, "Request failed: %s", HTTP_CLOCK_URL);
      return;
    }
    j.clock_got_ms = millis();
    if (container->status_code > 0)
      j.clock_epoch = ::espn::parse_http_date(container->get_response_header("date"));
    container->end();
    return;
  }
  auto container = this->open_(j.req);
  if (container == nullptr)
    return;
  ContainerReader in(container, this->read_bytes_);
  j.ok = this->app_->parse(in, j.now);
  container->end();
  ESP_LOGD(TAG, "Flights: %s (%u bytes)", j.ok ? "read" : "not read", (unsigned) in.total());
}

// Worker task: the job is this task's until it reports done.
std::shared_ptr<http_request::HttpContainer> GamedayComponent::open_(const ::espn::AppRequest &req) {
  // Given up on: no more requests.
  if (PsramTasks::cut_self())
    return nullptr;
  std::vector<http_request::Header> headers = {
      {"User-Agent", USER_AGENT},
      {"Accept", "application/json"},
  };
  for (const auto &h : req.headers) {
    auto same = std::find_if(headers.begin(), headers.end(), [&h](const http_request::Header &x) {
      return strcasecmp(x.name.c_str(), h.name.c_str()) == 0;
    });
    if (same != headers.end())
      same->value = h.value;
    else
      headers.push_back({h.name, h.value});
  }
  this->requests_++;
  auto container =
      this->http_->start(req.url.c_str(), req.body.empty() ? "GET" : "POST", req.body, headers, {"retry-after"});
  ::espn::AppResult &r = this->job_.result;
  r.status = container == nullptr ? 0 : container->status_code;
  this->read_status_ = r.status;
  this->answer_ms_ = millis() | 1;
  // The host alone: the address can hold the home location
  const std::string host = ::espn::url_host(req.url);
  if (container == nullptr) {
    ESP_LOGW(TAG, "Request failed: %s", host.c_str());
    return nullptr;
  }
  if (r.status != 200) {
    ESP_LOGW(TAG, "HTTP %d from %s", r.status, host.c_str());
    if (::espn::is_throttle_status(r.status)) {
      r.refused = true;
      r.retry_after_ms = ::espn::parse_retry_after_ms(container->get_response_header("retry-after"));
    }
    container->end();
    return nullptr;
  }
  // A plain one proves nothing: a sign-in page answers those
  if (req.url.compare(0, 8, "https://") == 0)
    this->ok_reads_++;
  return container;
}

void GamedayComponent::apply_job_() {
  Job &j = this->job_;
  if (j.need_clock) {
    this->apply_clock_job_();
    return;
  }
  if (j.generation != this->generation_) {
    this->app_->dropped();
    this->read_ms_ = 0;  // read again for the new settings
    return;
  }
  this->app_->ended(j.result);
  this->app_->apply(j.ok, j.now);
  if (j.ok) {
    this->fail_streak_ = 0;
  } else {
    this->fails_++;
    this->fail_streak_++;
  }
  this->idle_update_();
  this->redraw_();
  this->mark_board_ready_();
}
// ---- Sign-in Wi-Fi (captive.h) ---------------------------------------------
struct ProbeHeaders {
  std::string location;
  std::string content_type;
};

static esp_err_t probe_event(esp_http_client_event_t *evt) {
  if (evt->event_id != HTTP_EVENT_ON_HEADER || evt->user_data == nullptr || evt->header_key == nullptr ||
      evt->header_value == nullptr)
    return ESP_OK;
  auto *h = static_cast<ProbeHeaders *>(evt->user_data);
  // Only the host matters, and a portal's link can carry a long query.
  if (strcasecmp(evt->header_key, "Location") == 0)
    h->location.assign(evt->header_value, strnlen(evt->header_value, 256));
  else if (strcasecmp(evt->header_key, "Content-Type") == 0)
    h->content_type.assign(evt->header_value, strnlen(evt->header_value, 64));
  return ESP_OK;
}

// Its own esp_http_client rather than http_request, which follows
// redirects: a portal's redirect is the answer, and following it to an HTTPS
// sign-in page with its own certificate would only fail.
static ::espn::Probe run_probe(const char *url) {
  ProbeHeaders h;
  esp_http_client_config_t cfg = {};
  cfg.url = url;
  cfg.timeout_ms = 10000;
  cfg.disable_auto_redirect = true;
  cfg.event_handler = &probe_event;
  cfg.user_data = &h;
  cfg.user_agent = USER_AGENT;
  int status = 0;
  std::string body;
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (client != nullptr) {
    esp_http_client_set_header(client, "Accept", "application/json");
    if (esp_http_client_open(client, 0) == ESP_OK && esp_http_client_fetch_headers(client) >= 0) {
      status = esp_http_client_get_status_code(client);
      char buf[256];
      int n = esp_http_client_read(client, buf, sizeof(buf));
      if (n > 0)
        body.assign(buf, n);
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
  }
  ::espn::Probe r = ::espn::classify_probe(status, h.location, h.content_type, body);
  const bool redirect = status >= 300 && status < 400 && !h.location.empty();
  ESP_LOGI(TAG, "Wi-Fi check: %s (HTTP %d%s%s)", ::espn::probe_name(r), status, redirect ? ", to " : "",
           redirect ? ::espn::detail::url_host(h.location).c_str() : "");
  return r;
}

// park() never returns: free the strings first.
void GamedayComponent::probe_task_(void *arg) {
  auto *self = static_cast<GamedayComponent *>(arg);
  self->probe_result_ = (uint8_t) run_probe(self->probe_url_.load());
  self->probe_done_ = true;
  PsramTasks::park();
}

void GamedayComponent::start_probe_() {
  this->probe_join_done_ = true;
  this->probe_ms_ = millis();
  this->probe_ok_mark_ = this->ok_reads_.load();
  this->probe_done_ = false;
  this->probe_running_ = true;
  // Plain HTTP and a 256 byte read, no TLS: a small stack is plenty.
  if (!PsramTasks::start(&GamedayComponent::probe_task_, "gameday_probe", 6144, this)) {
    ESP_LOGW(TAG, "Could not start the Wi-Fi check (largest free internal block %u bytes)",
             (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    this->probe_running_ = false;
  }
}

void GamedayComponent::set_captive_(bool on) {
  if (on == this->captive_)
    return;
  this->captive_ = on;
  if (on)
    ESP_LOGW(TAG, "This Wi-Fi needs a sign-in: a sign-in page answered in a web server's place");
  else
    ESP_LOGI(TAG, "Wi-Fi sign-in state cleared");
  this->redraw_();
  this->fire_action_(on ? "captive" : "captive_clear");  // boot.yaml shows or hides the screen
}

// Once per join, then again while on a sign-in network or while flight reads
// fail (captive.h, probe_due). Any answer over HTTPS ends the state, so
// a network that only looks like a portal to the probe never covers a board
// that is working.
void GamedayComponent::captive_tick_() {
  const uint32_t now = millis();
  if (this->probe_running_) {
    if (!this->probe_done_.load())
      return;
    this->probe_running_ = false;
    const auto r = (::espn::Probe) this->probe_result_.load();
    if (r == ::espn::Probe::OPEN || this->ok_reads_.load() != this->probe_ok_mark_) {
      this->captive_suspect_ = false;
      this->set_captive_(false);
    } else if (r == ::espn::Probe::CAPTIVE && network::is_connected()) {
      if (this->clock_set_() && this->fail_streak_ == 0 && !this->captive_) {
        // Nothing says the flights are out of reach yet (a DNS block page can
        // look like a portal to the probe): read them now and say so only if
        // that fails too. With no clock nothing can be read to check.
        ESP_LOGI(TAG, "Wi-Fi check saw a sign-in page: reading flights now to check");
        this->captive_suspect_ = true;
        this->suspect_fails_mark_ = this->fails_;
        this->read_ms_ = 0;
      } else {
        this->set_captive_(true);
      }
    }
  }
  if (!network::is_connected()) {
    this->probe_join_ms_ = 0;
    this->probe_join_done_ = false;
    this->captive_suspect_ = false;
    this->set_captive_(false);
    return;
  }
  if (this->probe_join_ms_ == 0)
    this->probe_join_ms_ = now == 0 ? 1 : now;
  if ((this->captive_ || this->captive_suspect_) && this->ok_reads_.load() != this->probe_ok_mark_) {
    ESP_LOGI(TAG, "A flight read worked: this Wi-Fi %s", this->captive_ ? "no longer needs a sign-in" : "is open");
    this->captive_suspect_ = false;
    this->set_captive_(false);
  } else if (this->captive_suspect_ && this->fails_ != this->suspect_fails_mark_) {
    this->captive_suspect_ = false;
    this->set_captive_(true);
  }
  // Nothing is due inside the shortest recheck wait.
  if (this->probe_join_done_ && now - this->probe_ms_ < ::espn::kProbeCaptiveRecheckMs)
    return;
  // A sign-in network usually blocks the time server too, and with no clock
  // nothing is read, so a clock still unset 30 s after joining
  // counts as reads failing.
  const bool failing = this->fail_streak_ > 0 ||
                       (!this->clock_set_() && now - this->probe_join_ms_ >= 30000);
  if (::espn::probe_due(this->probe_join_done_, this->captive_, failing, now - this->probe_ms_))
    this->start_probe_();
}

// ---- What the panel shows -----------------------------------------------------------

void GamedayComponent::apps_setup_() {
  ::espn::AppEnv &env = ::espn::app_env();
  env.local = [](int64_t t) { return ESPTime::from_epoch_local((time_t) t).to_c_tm(); };
  env.ms = []() { return millis(); };
  env.page_ip = []() -> std::string {
    if (!network::is_connected())
      return std::string();
    for (auto &a : network::get_ip_addresses()) {
      if (a.is_set() && a.is_ip4()) {
        char buf[48];
        a.str_to(buf);
        return buf;
      }
    }
    return std::string();
  };
  env.version = App.get_comment().c_str();
  if (!env.version.empty() && env.version[0] == 'v')
    env.version.erase(0, 1);
#ifdef USE_LVGL
  this->pics_ = new (psram_alloc(sizeof(AppPics))) AppPics();
#endif
  ::espn::App *a = ::espn::app_new<::flights::FlightsApp>();
  if (a == nullptr)
    return;
  this->app_pref_ = global_preferences->make_preference(a->prefs_size(), fnv1_hash("gameday_app_flights_v1"));
  this->app_pref_.load((uint8_t *) a->prefs(), a->prefs_size());
  this->app_more_pref_ =
      global_preferences->make_preference(a->more_prefs_size(), fnv1_hash("gameday_app_flights_more_v1"));
  this->app_more_pref_.load((uint8_t *) a->more_prefs(), a->more_prefs_size());
  this->app_follow_pref_ =
      global_preferences->make_preference(a->follow_prefs_size(), fnv1_hash("gameday_app_flights_follow_v1"));
  this->app_follow_pref_.load((uint8_t *) a->follow_prefs(), a->follow_prefs_size());
  this->app_link_pref_ =
      global_preferences->make_preference(a->link_prefs_size(), fnv1_hash("gameday_app_flights_link_v1"));
  this->app_link_pref_.load((uint8_t *) a->link_prefs(), a->link_prefs_size());
  a->setup();
  this->app_ = a;
  this->app_shown_ = true;
  a->shown(true);
}

void GamedayComponent::app_fields_(UpdateFields &f) {
  const int w = this->panel_w(), h = this->panel_h();
  ::espn::AppFrame fr;
  if (this->app_ != nullptr)
    this->app_->frame(w, h, this->epoch_(), fr);
  ::espn::app_frame_trim(fr);
  f.ticker = std::move(fr.ticker);
  f.board = ::espn::app_frame_board(fr);
  if (!f.board) {
    f.message = fr.message.empty() ? "Flight Tracker" : fr.message;
    return;
  }
  f.texts = std::move(fr.texts);
  for (::espn::AppText &t : f.texts)
    t.text = panel_text(t.text);
  f.art = std::move(fr.art);
#ifdef USE_LVGL
  if (AppPics *pics = this->pics_) {
    pics->map = ::espn::AppMap();
    if (fr.map.w > 0 && fr.map.x + fr.map.w <= w && fr.map.y + fr.map.h <= h &&
        (fr.map.radar || ::espn::map_has(fr.map, ::espn::app_env().land))) {
      pics->map = fr.map;
      pics->map.set_id = this->land_.id;
    }
    pics->sky = fr.sky;
    pics->n_fills = (uint8_t) std::min(fr.fills.size(), ::espn::kAppFills);
    std::copy(fr.fills.begin(), fr.fills.begin() + pics->n_fills, pics->fills);
  }
#endif
  // A loaded source, else the first unfailed; one download each.
  uint32_t shown[::espn::kAppIcons];
  static_assert(::espn::kAppIcons <= ::espn::IconPins::kMax, "every shown logo gets a pin");
  char url[160];
  f.icon_n = 0;
  for (const ::espn::AppIcon &ic : fr.icons) {
    if (ic.url == nullptr || f.icon_n >= ::espn::kAppIcons)
      continue;
    uint8_t from = 0;
    size_t len;
    while ((len = ic.url(ic.key, ic.kind, from, url, sizeof url)) > 0 &&
           !this->logos_.ready(std::string_view(url, len), ic.px))
      from++;
    if (len == 0)
      from = 0;
    bool drawn = false;
    for (uint8_t k = from; (len = ic.url(ic.key, ic.kind, k, url, sizeof url)) > 0; k++) {
      const std::string_view u(url, len);
      image::Image *img = this->logos_.get(u, ic.px, ic.mark);
      if (img != nullptr) {
        f.icon_img[f.icon_n] = img;
        f.icon_xy[2 * f.icon_n] = ic.x;
        f.icon_xy[2 * f.icon_n + 1] = ic.y;
        shown[f.icon_n++] = ::espn::logo_key(url, len);
        drawn = true;
        break;
      }
      if (this->logos_.waiting(u, ic.px)) {
        this->icon_wait_ = true;
        break;
      }
    }
    // Drawn: its stand-in label goes
    if (drawn && ic.alt >= 0 && (size_t) ic.alt < f.texts.size())
      f.texts[ic.alt].text.clear();
  }
  this->logos_.pin_icons(shown, f.icon_n);
}

void GamedayComponent::redraw_(bool timed) {
  UpdateFields f;
  this->icon_wait_ = false;
  this->app_drawn_ms_ = millis();
  if (this->main_view_ == ::espn::MainView::CLOCK)
    f.clock = true;
  else
    this->app_fields_(f);
  // Only over a layout with a line along the bottom to put it in
  this->join_addr_shown_ = false;
  if (join_ticker_on(this->join_addr_ms_, millis()) && !(f.board && f.ticker.empty())) {
    f.ticker.insert(0, join_ticker_text(::espn::app_env().page_ip(), this->hostname()));
    this->join_addr_shown_ = true;
  }
  for (auto &cb : this->callbacks_)
    cb(f);
  if (!timed)
    this->rebuild_state_();
}

// The first flight read since boot is on the panel, or none is coming. The
// boot screen hold (boot.yaml) ends on the board_ready action.
void GamedayComponent::mark_board_ready_() {
  if (this->board_ready_)
    return;
  this->board_ready_ = true;
  ESP_LOGI(TAG, "Board ready %u ms after boot", (unsigned) millis());
  this->fire_action_("board_ready");
}

// One of the flights' own keys: false when it isn't.
bool GamedayComponent::app_set_(const std::string &key, const std::string &value) {
  ::espn::App *a = this->app_;
  const ::espn::AppSet r = a != nullptr ? a->set(key, value) : ::espn::AppSet::REFUSED;
  if (r == ::espn::AppSet::REFUSED)
    return false;
  if (r == ::espn::AppSet::CHANGED) {
    this->app_pref_.save((const uint8_t *) a->prefs(), a->prefs_size());
    this->app_more_pref_.save((const uint8_t *) a->more_prefs(), a->more_prefs_size());
    this->app_follow_pref_.save((const uint8_t *) a->follow_prefs(), a->follow_prefs_size());
    this->app_link_pref_.save((const uint8_t *) a->link_prefs(), a->link_prefs_size());
    this->generation_++;  // a read in flight was for before
    this->read_ms_ = 0;
    this->check_setup_done_();
    this->redraw_(true);  // apply_set_ rebuilds the state once
  }
  return true;
}

// ---- Device page routes -----------------------------------------------------------

// Serialises everything the page shows into state_json_. Main loop only; the
// HTTP task copies the finished string under the mutex.
void GamedayComponent::rebuild_state_() {
  JsonDocument doc(::espn::json_allocator());
  doc["name"] = this->hostname();
  doc["version"] = App.get_comment();
  doc["setup"] = this->flag_(FLAG_SETUP);
  // Columns, rows (2 for the 2x2), and wiring.
  doc["panels"] = this->panels_ != nullptr ? this->panels_->cols() : 0;
  doc["rows"] = this->panels_ != nullptr ? this->panels_->rows() : 1;
  doc["wiring"] = this->panels_ != nullptr ? this->panels_->wiring() : 0;
  doc["tz"] = this->prefs_.tz_index;
  doc["tz_name"] = ::espn::kTimezones[this->prefs_.tz_index].name;
  doc["tz_iana"] = ::espn::kTimezones[this->prefs_.tz_index].iana;
  doc["tz_auto"] = this->tz_auto();
  doc["bootaddr"] = this->show_boot_address();
  doc["clocksize"] = this->clock_large() ? 1 : 0;
  doc["textsize"] = this->text_large() ? 1 : 0;
#ifdef USE_UPDATE
  // Left out where nothing can be installed, so the page hides the switch.
  doc["autoupd"] = this->auto_update();
  // A release that rolled back here, after a manual install or an automatic
  // one; left out when there is none.
  if (this->update_mark_.failed[0] != '\0')
    doc["update_failed"] = (const char *) this->update_mark_.failed;
#endif
#ifdef GAMEDAY_BETA_CHANNEL
  doc["beta"] = this->follow_beta();
#endif
  int32_t lat = 0, lon = 0;
  const bool home = this->app_ != nullptr && this->app_->home(lat, lon, nullptr);
  this->land_home_.store(home ? ::espn::land_pack(::espn::land_e2(lat), ::espn::land_e2(lon)) : ::espn::kLandNoHome);
  doc["landmarks"] = this->land_state_(lat, lon, home);
  if (this->land_.p != nullptr) {
    doc["landmarks_n"] = this->land_.np;
    doc["landmarks_saved"] = this->land_saved_;
  }
  // The Wi-Fi wants a sign-in (captive.h); the page says how to
  // get the panel onto a network that works.
  doc["captive"] = this->captive_;
  doc["read_kb"] = (uint32_t) (this->read_bytes() / 1000);
  doc["reads"] = this->requests();
  // The clock came from a web reply's Date header (to within a second or two)
  // and no time server has answered yet; left out once one has.
  if (this->clock_approx_)
    doc["clock_approx"] = true;
  doc["idle"] = this->idle_prefs_.idle;
  doc["idledim"] = this->idle_prefs_.dim;
  doc["night"] = this->idle_prefs_.night_on != 0;
  doc["nightstart"] = ::espn::clock_hhmm(this->idle_prefs_.night_start);
  doc["nightend"] = ::espn::clock_hhmm(this->idle_prefs_.night_end);
  doc["nightbri"] = this->idle_prefs_.night_bri;
  doc["night_now"] = this->idle_.night;
  // Off until a plane comes near
  doc["dark"] = this->idle_.dim && this->idle_prefs_.dim == 0;
  doc["display_now"] = this->main_view_ == ::espn::MainView::CLOCK ? "clock" : "flights";
  if (this->app_ != nullptr)
    this->app_->state(doc["flights"].to<JsonObject>(), this->epoch_());
  // Straight into PSRAM, twice the room if it didn't fit
  StateJson out(this->state_json_.size() + 1024, '\0');
  size_t n;
  while ((n = serializeJson(doc, &out[0], out.size())) >= out.size())
    out.resize(out.size() * 2);
  out.resize(n);
  std::lock_guard<std::mutex> lock(this->state_mutex_);
  this->state_json_ = std::move(out);
}

GamedayComponent::StateJson GamedayComponent::current_state_json_() {
  std::lock_guard<std::mutex> lock(this->state_mutex_);
  return this->state_json_;
}

std::string GamedayComponent::health_json_() {
  ::espn::Health h{};
  h.uptime_s = esp_timer_get_time() / 1000000;
  h.start = this->start_reason_;
  h.boots = boot_log.boots;
  h.fault = (::espn::Restart) boot_log.fault;
  h.fault_ago = ::espn::boot_log_fault_ago(boot_log, (int64_t) ::time(nullptr), h.uptime_s);
  h.heap_kb = heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024.0f;
  h.block_kb = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024.0f;
  h.psram_kb = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024.0f;
#ifdef USE_WIFI
  auto *w = wifi::global_wifi_component;
  h.wifi = w != nullptr && w->is_connected();
  if (h.wifi)
    h.rssi = w->wifi_rssi();
#endif
#ifdef ESPHOME_PROJECT_VERSION
  h.version = ESPHOME_PROJECT_VERSION;
#else
  h.version = "";
#endif
  h.built = (int64_t) App.get_build_time();
#if defined(GAMEDAY_BETA_CHANNEL)
  h.channel = this->follow_beta() ? "beta" : "stable";
#elif defined(USE_UPDATE)
  h.channel = "stable";
#else
  h.channel = "none";
#endif
  // On the heap: httpd's stack has little room left
  std::string out(::espn::kHealthJsonSize, '\0');
  const int n = ::espn::health_json(&out[0], out.size(), h);
  if (n <= 0 || n >= (int) out.size())
    return "{}";
  out.resize(n - 1);
  const uint32_t at = this->answer_ms_.load();
  ::espn::health_app_json(out, "flights", this->read_status_.load(), at == 0 ? -1 : (int64_t) ((millis() - at) / 1000));
  // The heat and power keys go in before its closing brace (guard.h)
  char guard[::espn::kGuardJsonSize];
  int g = ::espn::guard_json_keys(guard, sizeof(guard), this->heat_.last_c, this->heat_.step, this->power_log_);
  if (g > 0 && g < (int) sizeof(guard))
    out.append(guard, g);
  out += '}';
  return out;
}

// Every loop for the link going down or up, every WIFI_SAMPLE_INTERVAL for
// the signal.
void GamedayComponent::wifi_tick_() {
#ifdef USE_WIFI
  auto *w = wifi::global_wifi_component;
  if (w == nullptr)
    return;
  const bool up = w->is_connected();
  const uint32_t now_ms = millis();
  const bool sample = now_ms - this->wifi_sample_ms_ >= WIFI_SAMPLE_INTERVAL;
  if (up == this->wifi_up_ && !sample)
    return;
  const uint32_t now_s = (uint32_t) (esp_timer_get_time() / 1000000);
  std::lock_guard<std::mutex> lock(this->wifi_mutex_);
  if (up != this->wifi_up_) {
    this->wifi_up_ = up;
    // The page shows the signal as soon as the link is back, not at the next sample.
    this->wifi_rssi_ = up ? w->wifi_rssi() : 0;
    if (up) {
      this->wifi_hist_.up(now_s);
      this->wifi_reason_seen_ = wifi_reason_seq.load();
    } else {
      // A link lost with no disconnect event (the IP went) has no cause.
      const int reason = wifi_reason_seq.load() != this->wifi_reason_seen_ ? wifi_reason.load() : 0;
      const ::espn::WifiCause cause = ::espn::wifi_cause(reason);
      this->wifi_hist_.down(now_s, cause);
      ESP_LOGI(TAG, "Wi-Fi lost: %s (reason %d), %u drop(s) since start", ::espn::wifi_cause_key(cause), reason,
               (unsigned) this->wifi_hist_.total());
    }
  }
  if (sample) {
    this->wifi_sample_ms_ = now_ms;
    this->wifi_rssi_ = up ? w->wifi_rssi() : 0;
    this->wifi_hist_.sample(now_s, up, this->wifi_rssi_);
  }
#endif
}

std::string GamedayComponent::wifi_json_() {
  const uint32_t now_s = (uint32_t) (esp_timer_get_time() / 1000000);
  std::lock_guard<std::mutex> lock(this->wifi_mutex_);
  return this->wifi_hist_.json(now_s, this->wifi_up_, this->wifi_rssi_);
}

bool GamedayComponent::canHandle(AsyncWebServerRequest *request) const {
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  return request->url_to(buf).starts_with("/gameday/");
}

void GamedayComponent::set_web_server_base(web_server_base::WebServerBase *base) {
  this->base_ = base;
  // Handlers run in add order; this precedes every setup().
  // Without the password: phones only offer the setup page when it opens
  // straight away.
  if (base != nullptr)
    base->add_handler_without_auth(&this->hotspot_handler_);
}

// ---- The setup hotspot (hotspot.h) -------------------------------------------

bool GamedayComponent::HotspotHandler::canHandle(AsyncWebServerRequest *request) const {
#ifdef USE_CAPTIVE_PORTAL
  auto *portal = captive_portal::global_captive_portal;
  if (portal == nullptr || !portal->is_active())
    return false;
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  return hotspot_route(true, network::is_connected(), request->method() == HTTP_GET, request->url_to(buf).str()) !=
         HotspotRoute::USUAL;
#else
  return false;
#endif
}

void GamedayComponent::HotspotHandler::handleRequest(AsyncWebServerRequest *request) {
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  if (panel_route(request->url_to(buf).str())) {
    request->send(404, "application/json", "{\"error\":\"not on the setup hotspot\"}");
    return;
  }
#ifdef USE_CAPTIVE_PORTAL
  // Answering OS internet checks makes phones offer the page.
  captive_portal::global_captive_portal->handleRequest(request);
#endif
}

void GamedayComponent::handleRequest(AsyncWebServerRequest *request) {
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef url = request->url_to(buf);
  if (url == StringRef("/gameday/state") && request->method() == HTTP_GET) {
    StateJson body = this->current_state_json_();
    // The cached document is rebuilt on changes; the health and Wi-Fi
    // numbers move all the time, so they go in fresh at its end.
    if (body.size() >= 2 && body.back() == '}') {
      body.pop_back();
      body += ",\"health\":";
      body += this->health_json_();
      body += ",\"wifi\":";
      body += this->wifi_json_();
#ifdef USE_GAMEDAY_ARCADE
      // Present only where the build has the arcade
      if (this->arcade_ != nullptr)
        body += arcade_starting() ? ",\"arcade\":1" : ",\"arcade\":0";
#endif
      body += '}';
    }
    request->send(200, "application/json", body.c_str());
    return;
  }
  // Free heap right now, in KiB, for bench and burn-in scripts. The Free Heap
  // sensors only read every 5 minutes so Home Assistant isn't logging them.
  if (url == StringRef("/gameday/heap") && request->method() == HTTP_GET) {
    char body[128];
    snprintf(body, sizeof(body), "{\"internal\":%.1f,\"block\":%.1f,\"psram\":%.1f,\"stack\":%u}",
             heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024.0f,
             heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024.0f,
             heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024.0f,
             (unsigned) this->loop_stack_free_.load(std::memory_order_relaxed));
    request->send(200, "application/json", body);
    return;
  }
  if (url == StringRef("/gameday/set") && request->method() == HTTP_POST) {
    this->handle_set_(request);
    return;
  }
  if (url == StringRef("/gameday/landmarks") && request->method() == HTTP_POST) {
    this->land_post_(request);
    return;
  }
  if (url == StringRef("/gameday/action") && request->method() == HTTP_POST) {
    std::string name = request->arg("do");
    if (name.empty()) {
      request->send(400, "application/json", "{\"error\":\"do is required\"}");
      return;
    }
    const bool known = name == "refresh" || name == "qc" || name == "colors" || name == "power_ok";
#ifdef USE_GAMEDAY_ARCADE
    if (name == "arcade" && this->arcade_ != nullptr) {
      const char *no = ::espn::arcade_refusal_body(this->arcade_->refusal());
      if (no != nullptr) {
        request->send(409, "application/json", no);
        return;
      }
      // Same press as Home Assistant's
      this->defer([this]() { this->arcade_->press(); });
      request->send(200, "application/json", "{\"ok\":true}");
      return;
    }
#endif
    if (!known) {
      request->send(404, "application/json", "{\"error\":\"unknown action\"}");
      return;
    }
    this->defer([this, name]() {
      if (name == "refresh")
        this->refresh_now();
      else if (name == "power_ok")
        this->clear_power_cap();
      for (auto &cb : this->action_callbacks_)
        cb(name);
    });
    request->send(200, "application/json", "{\"ok\":true}");
    return;
  }
#ifdef USE_GAMEDAY_SAVED_NETWORKS
  if (url == StringRef("/gameday/wifi")) {
    this->handle_wifi_(request);
    return;
  }
#endif
#ifdef USE_GAMEDAY_CRASH_REPORT
  auto *crash = crash_report::global_crash_report;
  if (url == StringRef("/gameday/crash") && crash != nullptr) {
    if (request->method() == HTTP_POST) {
      if (request->arg("clear") != "1") {
        request->send(400, "application/json", "{\"error\":\"clear=1 is required\"}");
        return;
      }
      crash->clear();
      request->send(200, "application/json", "{\"ok\":true}");
      return;
    }
    std::string body = crash->json();
    request->send(200, "application/json", body.c_str());
    return;
  }
#endif
  request->send(404, "application/json", "{\"error\":\"unknown route\"}");
}

#ifdef USE_GAMEDAY_SAVED_NETWORKS
// The saved networks, names only: a password never leaves the panel. The
// list is in the order the panel tries them. The page sends a new password in
// the POST body, never the URL.
void GamedayComponent::handle_wifi_(AsyncWebServerRequest *request) {
  auto *nets = saved_networks::global_saved_networks;
  if (nets == nullptr) {
    request->send(404, "application/json", "{\"error\":\"unknown route\"}");
    return;
  }
  if (request->method() == HTTP_POST) {
    if (request->hasParam("add")) {
      switch (nets->add(request->arg("add"), request->arg("password"))) {
        case saved_networks::AddResult::ADDED:
          request->send(200, "application/json", "{\"ok\":true,\"updated\":false}");
          break;
        case saved_networks::AddResult::UPDATED:
          request->send(200, "application/json", "{\"ok\":true,\"updated\":true}");
          break;
        case saved_networks::AddResult::BAD_NAME:
          request->send(400, "application/json", "{\"error\":\"name\"}");
          break;
        case saved_networks::AddResult::BAD_PASSWORD:
          request->send(400, "application/json", "{\"error\":\"password\"}");
          break;
        case saved_networks::AddResult::ALREADY_SAVED:
          request->send(409, "application/json", "{\"error\":\"saved\"}");
          break;
        case saved_networks::AddResult::FULL:
          request->send(409, "application/json", "{\"error\":\"full\"}");
          break;
      }
      return;
    }
    const std::string up = request->arg("up");
    std::string ssid = request->arg("forget");
    if (up.empty() && ssid.empty()) {
      request->send(400, "application/json", "{\"error\":\"add, up or forget is required\"}");
      return;
    }
    if (!(up.empty() ? nets->forget(ssid) : nets->move_up(up))) {
      request->send(404, "application/json", "{\"error\":\"not a saved network\"}");
      return;
    }
    request->send(200, "application/json", "{\"ok\":true}");
    return;
  }
  if (request->method() != HTTP_GET) {
    request->send(405, "application/json", "{\"error\":\"GET or POST\"}");
    return;
  }
  JsonDocument doc;
  JsonArray list = doc["networks"].to<JsonArray>();
  for (const auto &e : nets->list()) {
    JsonObject o = list.add<JsonObject>();
    o["ssid"] = e.ssid;
    o["connected"] = e.connected;
  }
  doc["max"] = (int) saved_networks::SavedNetworks::max();
  std::string body;
  serializeJson(doc, body);
  request->send(200, "application/json", body.c_str());
}
#endif

void GamedayComponent::handle_set_(AsyncWebServerRequest *request) {
  std::vector<std::pair<std::string, std::string>> kv;
  for (const char *key : ::espn::kSetKeys)
    if (request->hasParam(key))
      kv.emplace_back(key, request->arg(key));
  // Then the flights' own.
  for (const char *const *k = this->app_ != nullptr ? this->app_->set_keys() : nullptr; k != nullptr && *k != nullptr;
       k++)
    if (request->hasParam(*k))
      kv.emplace_back(*k, request->arg(*k));
  if (kv.empty()) {
    request->send(400, "application/json", "{\"error\":\"nothing to set\"}");
    return;
  }
  this->defer([this, kv]() { this->apply_set_(kv); });
  request->send(200, "application/json", "{\"ok\":true}");
}

void GamedayComponent::apply_set_(const std::vector<std::pair<std::string, std::string>> &kv) {
  ::espn::SetOp op;
  for (const auto &p : kv) {
    if (!::espn::parse_set(p.first, p.second, op)) {
      if (!this->app_set_(p.first, p.second))
        ESP_LOGW(TAG, "Ignoring %s=%s", p.first.c_str(), ::espn::app_log_value(this->app_, p.first, p.second));
      continue;
    }
    switch (op.kind) {
      case ::espn::SetKind::TZ:
        this->select_timezone(::espn::kTimezones[op.value].name);
        break;
      case ::espn::SetKind::TZ_AUTO:
        this->set_tz_auto(op.on);
        break;
      case ::espn::SetKind::PANELS:
        if (this->panels_ != nullptr)
          this->panels_->set_layout((uint8_t) op.value, (uint8_t) op.rows);
        break;
      case ::espn::SetKind::WIRING:
        if (this->panels_ != nullptr)
          this->panels_->set_wiring((uint8_t) op.value);
        break;
      case ::espn::SetKind::BOOTADDR:
        this->set_show_boot_address(op.on);
        break;
      case ::espn::SetKind::AUTOUPD:
        this->set_auto_update(op.on);
        break;
      case ::espn::SetKind::BETA:
        this->set_follow_beta(op.on);
        break;
      case ::espn::SetKind::CLOCK_SIZE:
        this->set_clock_size(op.value);
        break;
      case ::espn::SetKind::TEXT_SIZE:
        this->set_text_size(op.value);
        break;
      case ::espn::SetKind::IDLE:
        this->set_idle(op.value);
        break;
      case ::espn::SetKind::IDLE_DIM:
        this->set_idle_dim(op.value);
        break;
      case ::espn::SetKind::NIGHT:
        this->set_night(op.on);
        break;
      case ::espn::SetKind::NIGHT_START:
        this->set_night_start(op.value);
        break;
      case ::espn::SetKind::NIGHT_END:
        this->set_night_end(op.value);
        break;
      case ::espn::SetKind::NIGHT_BRI:
        this->set_night_bri(op.value);
        break;
    }
  }
  this->rebuild_state_();
}
// ---- Map landmarks (landmarks.h) -----------------------------------------------

static const char *const LAND_NS = "gd_land";

void GamedayComponent::land_load_() {
  nvs_handle_t h;
  if (nvs_open(LAND_NS, NVS_READONLY, &h) != ESP_OK)
    return;
  size_t n = 0;
  uint8_t *p = nullptr;
  if (nvs_get_blob(h, "set", nullptr, &n) == ESP_OK && n > 0 && n <= ::espn::kLandMaxBytes) {
    p = static_cast<uint8_t *>(heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (p != nullptr && nvs_get_blob(h, "set", p, &n) != ESP_OK) {
      heap_caps_free(p);
      p = nullptr;
    }
  }
  nvs_close(h);
  ::espn::LandSet set;
  if (p != nullptr && ::espn::land_check(p, n, set) == ::espn::LandError::OK) {
    this->land_ = set;
    this->land_.id = 1;
    this->land_saved_ = true;
    ::espn::app_env().land = &this->land_;
    ESP_LOGI(TAG, "Map landmarks: %u places, %u lines", (unsigned) set.np, (unsigned) set.nl);
    return;
  }
  heap_caps_free(p);
  if (n > 0 && nvs_open(LAND_NS, NVS_READWRITE, &h) == ESP_OK) {
    ESP_LOGW(TAG, "Saved map landmarks unreadable; dropped");
    nvs_erase_key(h, "set");
    nvs_commit(h);
    nvs_close(h);
  }
}

const char *GamedayComponent::land_state_(int32_t lat_e4, int32_t lon_e4, bool home) const {
  if (this->land_.p == nullptr)
    return "none";
  return home && this->land_.lat_e2 == ::espn::land_e2(lat_e4) && this->land_.lon_e2 == ::espn::land_e2(lon_e4)
             ? "ok"
             : "other";
}

void GamedayComponent::handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index,
                                  size_t total) {
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  if (request->url_to(buf) != StringRef("/gameday/landmarks"))
    return;
  if (index == 0) {
    this->land_got_ = 0;
    this->land_bad_ = total > ::espn::kLandMaxBytes;
  }
  if (this->land_bad_)
    return;
  if (this->land_stage_ == nullptr)
    this->land_stage_ =
        static_cast<uint8_t *>(heap_caps_malloc(::espn::kLandMaxBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (this->land_stage_ == nullptr || index != this->land_got_ || len > ::espn::kLandMaxBytes - index) {
    this->land_bad_ = true;
    return;
  }
  memcpy(this->land_stage_ + index, data, len);
  this->land_got_ += len;
}

void GamedayComponent::land_post_(AsyncWebServerRequest *request) {
  const size_t n = request->contentLength();
  const size_t got = this->land_got_;
  const bool bad = this->land_bad_;
  this->land_got_ = 0;
  this->land_bad_ = false;
  if (n > ::espn::kLandMaxBytes) {
    request->send(413, "application/json", "{\"error\":\"too big\"}");
    return;
  }
  ::espn::LandSet set;
  const ::espn::LandError e = bad || got != n || this->land_stage_ == nullptr ? ::espn::LandError::LENGTH
                                                                        : ::espn::land_check(this->land_stage_, n, set);
  if (e != ::espn::LandError::OK) {
    char body[48];
    snprintf(body, sizeof body, "{\"error\":\"%s\"}", ::espn::land_error_word(e));
    request->send(400, "application/json", body);
    return;
  }
  if (this->land_home_.load() != ::espn::land_pack(set.lat_e2, set.lon_e2)) {
    request->send(409, "application/json", "{\"error\":\"home changed\"}");
    return;
  }
  auto *p = static_cast<uint8_t *>(heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (p == nullptr) {
    request->send(503, "application/json", "{\"error\":\"no room\"}");
    return;
  }
  memcpy(p, this->land_stage_, n);
  this->defer([this, p, n]() { this->land_take_(p, n); });
  char body[64];
  snprintf(body, sizeof body, "{\"ok\":true,\"places\":%u,\"lines\":%u}", (unsigned) set.np, (unsigned) set.nl);
  request->send(200, "application/json", body);
}

void GamedayComponent::land_take_(uint8_t *p, size_t n) {
  ::espn::LandSet set;
  if (::espn::land_check(p, n, set) != ::espn::LandError::OK) {
    heap_caps_free(p);
    return;
  }
  uint8_t *old = const_cast<uint8_t *>(this->land_.p);
  set.id = this->land_.id + 1;
  this->land_ = set;
  ::espn::app_env().land = &this->land_;
  heap_caps_free(old);
  nvs_handle_t h;
  bool saved = nvs_open(LAND_NS, NVS_READWRITE, &h) == ESP_OK;
  if (saved) {
    saved = nvs_set_blob(h, "set", p, n) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
  }
  this->land_saved_ = saved;
  if (saved)
    ESP_LOGI(TAG, "Map landmarks saved: %u places, %u lines", (unsigned) set.np, (unsigned) set.nl);
  else
    ESP_LOGW(TAG, "Map landmarks not saved; kept until restart");
  this->rebuild_state_();
  this->redraw_(true);
}

}  // namespace gameday
}  // namespace esphome
