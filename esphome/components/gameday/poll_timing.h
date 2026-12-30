// How the panel backs off a host that fails. Pure, with no ESPHome
// includes, so the host tests compile it directly.
#pragma once

#include <cstdint>
#include <string>

namespace espn {

// The User-Agent on a request that sets none of its own, as the logo reads
// don't.
static constexpr const char *kUserAgent = "curl/8.0";

// ---- Backoff ------------------------------------------------------------------

// After an ordinary failure (timeout, 5xx, a parse that came up empty) the
// wait doubles from 30 s up to 10 min. After a host refuses the panel (403 or
// 429) it doubles from 5 min up to an hour, so a block or a rate limit never
// turns into every panel in the fleet hammering it.
static const uint32_t kBackoffBaseMs = 30 * 1000;
static const uint32_t kBackoffCapMs = 10 * 60 * 1000;
static const uint32_t kThrottleBaseMs = 5 * 60 * 1000;
static const uint32_t kThrottleCapMs = 60 * 60 * 1000;

inline bool is_throttle_status(int status) { return status == 403 || status == 429; }

// Retry-After in seconds, as milliseconds. 0 when it is missing, not a plain
// number of seconds (the HTTP-date form is ignored) or absurd.
inline uint32_t parse_retry_after_ms(const std::string &value) {
  if (value.empty() || value.size() > 6)
    return 0;
  uint32_t s = 0;
  for (char c : value) {
    if (c < '0' || c > '9')
      return 0;
    s = s * 10 + (uint32_t) (c - '0');
  }
  return s * 1000;
}

// The wait before the next read after `fails` failures in a row (1 for the
// first). `rnd` is any random number. The result lands somewhere in the upper
// half of the doubled delay, so panels that failed together (a host's outage,
// a router reboot) spread out instead of coming back in one wave. A
// Retry-After longer than that is honored up to the cap, with up to a quarter
// on top for the same reason.
inline uint32_t backoff_ms(uint32_t fails, bool throttled, uint32_t retry_after_ms, uint32_t rnd) {
  const uint32_t base = throttled ? kThrottleBaseMs : kBackoffBaseMs;
  const uint32_t cap = throttled ? kThrottleCapMs : kBackoffCapMs;
  uint32_t d = base;
  for (uint32_t i = 1; i < fails && d < cap; i++)
    d *= 2;
  if (d > cap)
    d = cap;
  uint32_t wait = d / 2 + rnd % (d / 2 + 1);
  if (throttled && retry_after_ms > wait) {
    uint32_t ra = retry_after_ms > cap ? cap : retry_after_ms;
    wait = ra + rnd % (ra / 4 + 1);
  }
  return wait;
}

// The run of failed reads since a host last answered.
struct Backoff {
  uint8_t streak{0};
  bool throttled{false};  // it said 403 or 429 since the last good read

  // A read failed: start the next, longer wait and return it. A refusal keeps
  // the longer schedule until a good read clears it.
  uint32_t fail(bool refused, uint32_t retry_after_ms, uint32_t rnd) {
    if (refused)
      this->throttled = true;
    if (this->streak < 255)
      this->streak++;
    return backoff_ms(this->streak, this->throttled, retry_after_ms, rnd);
  }
  void clear() {
    this->streak = 0;
    this->throttled = false;
  }
};

// Per host, so one host's refusal never holds back another.
struct HostWait {
  Backoff run;
  uint32_t since_ms{0};
  uint32_t wait_ms{0};  // 0: no wait running

  uint32_t fail(bool refused, uint32_t retry_after_ms, uint32_t rnd, uint32_t now) {
    this->wait_ms = this->run.fail(refused, retry_after_ms, rnd);
    this->since_ms = now;
    return this->wait_ms;
  }
  void clear() {
    this->run.clear();
    this->wait_ms = 0;
  }
  // Keeps the run, so another failure waits longer.
  void end_wait() { this->wait_ms = 0; }
  bool waiting(uint32_t now) const { return this->wait_ms != 0 && now - this->since_ms < this->wait_ms; }
  uint32_t left(uint32_t now) const { return this->waiting(now) ? this->wait_ms - (now - this->since_ms) : 0; }
};

}  // namespace espn
