#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "poll_timing.h"

namespace espn {

struct LogoSlot {
  uint32_t used;  // millis() of the last lookup
  bool busy;      // queued or downloading
  bool pinned;    // on screen right now
};

// Index of the least recently used slot that can be dropped, or -1 when every
// slot is busy or on screen. `now` is millis(): ages, not raw stamps, keep the
// order right across the millis() wrap.
template<class V> inline int pick_evict_in(const V &slots, uint32_t now) {
  int best = -1;
  uint32_t best_age = 0;
  for (size_t i = 0; i < slots.size(); i++) {
    if (slots[i].busy || slots[i].pinned)
      continue;
    uint32_t age = now - slots[i].used;
    if (best < 0 || age > best_age) {
      best = (int) i;
      best_age = age;
    }
  }
  return best;
}


// The logos on screen: this drawing's, then the last one's.
struct IconPins {
  static constexpr size_t kMax = 8;
  uint32_t keys[2][kMax]{};
  uint8_t n[2]{};
  bool same(const uint32_t *k, size_t m) const {
    m = m < kMax ? m : kMax;
    return m == this->n[0] && std::equal(k, k + m, this->keys[0]);
  }
  // False when unchanged.
  bool set(const uint32_t *k, size_t m) {
    if (this->same(k, m))
      return false;
    m = m < kMax ? m : kMax;
    std::copy(this->keys[0], this->keys[0] + kMax, this->keys[1]);
    this->n[1] = this->n[0];
    std::copy(k, k + m, this->keys[0]);
    this->n[0] = (uint8_t) m;
    return true;
  }
  bool empty() const { return this->n[0] == 0 && this->n[1] == 0; }
  bool has(uint32_t key) const {
    for (int s = 0; s < 2; s++)
      for (uint8_t i = 0; i < this->n[s]; i++)
        if (this->keys[s][i] == key)
          return true;
    return false;
  }
};

// A logo that fails waits longer after each failure in a row, counted per
// logo so one missing logo never holds back the others or the flight reads:
// 30 s doubling to 10 min, and the longer 5 min to an hour after a 403 or 429. A logo that loads starts over.
inline void logo_failed(uint8_t &fails, uint32_t &wait_ms, bool throttled, uint32_t retry_after_ms, uint32_t rnd) {
  if (fails < 255)
    fails++;
  wait_ms = backoff_ms(fails, throttled, retry_after_ms, rnd);
}

inline void logo_loaded(uint8_t &fails, uint32_t &wait_ms) {
  fails = 0;
  wait_ms = 0;
}

inline bool logo_retry_due(uint32_t failed_ms, uint32_t wait_ms, uint32_t now) { return now - failed_ms >= wait_ms; }

// A logo its server doesn't have, asked for again hours later.
struct LogoMemo {
  uint32_t key;    // logo_key() of its URL
  uint32_t since;  // millis() when learned
};

static const size_t kLogoMemoCap = 64;
static const uint32_t kLogoNoneMs = 6u * 3600u * 1000u;

// FNV-1a, so a slot holds no URL
inline uint32_t logo_key(const char *s, size_t n) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n; i++) {
    h ^= (uint8_t) s[i];
    h *= 16777619u;
  }
  return h;
}

// Wait left for a logo known missing, else 0
template<class V> inline uint32_t memo_none_left(const V &memo, uint32_t key, uint32_t now) {
  for (const auto &m : memo)
    if (m.key == key && now - m.since < kLogoNoneMs)
      return kLogoNoneMs - (now - m.since);
  return 0;
}

template<class V> inline void memo_forget(V &memo, uint32_t key) {
  for (size_t i = 0; i < memo.size(); i++)
    if (memo[i].key == key) {
      memo.erase(memo.begin() + i);
      return;
    }
}

// A full memo replaces its oldest
template<class V> inline void memo_put(V &memo, uint32_t key, uint32_t now, size_t cap = kLogoMemoCap) {
  for (auto &m : memo)
    if (m.key == key) {
      m.since = now;
      return;
    }
  if (cap == 0)
    return;
  if (memo.size() < cap) {
    memo.push_back(LogoMemo{key, now});
    return;
  }
  size_t old = 0;
  for (size_t i = 1; i < memo.size(); i++)
    if (now - memo[i].since > now - memo[old].since)
      old = i;
  memo[old] = LogoMemo{key, now};
}

}  // namespace espn
