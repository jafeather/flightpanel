// Sign-in (captive portal) Wi-Fi: bar, hotel and dorm networks that let the
// panel join and then hold everything behind a sign-in page. The flight reads
// are HTTPS, and a portal shows up there only as a failed handshake, the same
// as no internet at all. So after joining, the panel asks for the empty reply
// phones check with, over plain HTTP, where a portal has to answer with its
// redirect or its page. Pure, with no ESPHome includes, so the host tests compile it
// directly.
#pragma once

#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>

namespace espn {

// Android's own check: 204 with no body.
static const char *const kProbeHost = "connectivitycheck.gstatic.com";
static const char *const kProbeUrl = "http://connectivitycheck.gstatic.com/generate_204";

// While the panel is on a sign-in network it asks again this often, so it
// notices when someone registers it or the network opens up.
static const uint32_t kProbeCaptiveRecheckMs = 60 * 1000;
// While flight reads fail on a network that looked open, this often: a hotel's
// sign-in can run out a day after the panel joined.
static const uint32_t kProbeFailingRecheckMs = 2 * 60 * 1000;

enum class Probe : uint8_t {
  OPEN,     // the check's host answered
  CAPTIVE,  // something else answered in its place
  UNKNOWN,  // no answer, or one that proves nothing either way
};

inline const char *probe_name(Probe p) {
  return p == Probe::OPEN ? "open" : p == Probe::CAPTIVE ? "sign-in page" : "no answer";
}

namespace detail {

inline bool has_ci(const std::string &s, const char *needle) {
  const size_t n = strlen(needle);
  for (size_t i = 0; i + n <= s.size(); i++) {
    size_t k = 0;
    while (k < n && tolower((unsigned char) s[i + k]) == needle[k])
      k++;
    if (k == n)
      return true;
  }
  return false;
}

// The first character that isn't white space or a UTF-8 byte order mark.
inline char first_char(const std::string &body) {
  for (size_t i = 0; i < body.size(); i++) {
    unsigned char c = (unsigned char) body[i];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == 0xEF || c == 0xBB || c == 0xBF)
      continue;
    return (char) c;
  }
  return '\0';
}

// The host of an absolute URL, or of one that starts with "//", lower case;
// empty for a relative one. A "://" after the path has started is in the
// query ("/login?next=http://..."), not a scheme.
inline std::string url_host(const std::string &url) {
  size_t p;
  if (url.compare(0, 2, "//") == 0) {
    p = 2;
  } else {
    p = url.find("://");
    if (p == std::string::npos || url.find_first_of("/?#") < p)
      return "";
    p += 3;
  }
  size_t at = url.find('@', p);
  size_t end = url.find_first_of("/?#", p);
  if (at != std::string::npos && (end == std::string::npos || at < end))
    p = at + 1;
  end = url.find_first_of(":/?#", p);
  std::string host = url.substr(p, end == std::string::npos ? std::string::npos : end - p);
  for (auto &c : host)
    c = (char) tolower((unsigned char) c);
  return host;
}

}  // namespace detail

// What the plain HTTP read of kProbeUrl says about the network. status is the
// HTTP status (0 or less for no answer at all), location the Location header,
// body the first few hundred bytes. Only a clear portal answer is CAPTIVE:
// 511 (the status made for this), a redirect to some other host, or a page
// where nothing was expected. An error page proves nothing, so it is UNKNOWN,
// never CAPTIVE.
inline Probe classify_probe(int status, const std::string &location, const std::string &content_type,
                            const std::string &body) {
  if (status <= 0)
    return Probe::UNKNOWN;
  if (status == 511)
    return Probe::CAPTIVE;
  if (status == 204)
    return Probe::OPEN;
  if (status >= 300 && status < 400) {
    const std::string host = detail::url_host(location);
    if (host.empty())
      return Probe::UNKNOWN;  // none, or relative: the same host, whoever that is
    return host == kProbeHost ? Probe::OPEN : Probe::CAPTIVE;
  }
  const char c = detail::first_char(body);
  if (c == '{' || c == '[' || (c == '\0' && detail::has_ci(content_type, "json")))
    return Probe::OPEN;
  const bool page = c == '<' || (c == '\0' && detail::has_ci(content_type, "html"));
  if (page && status >= 200 && status < 300)
    return Probe::CAPTIVE;
  return Probe::UNKNOWN;
}

// Whether to read kProbeUrl now: once per join, then again while the panel is
// on a sign-in network, or while flight reads fail. since_ms is the time since
// the last probe this join.
inline bool probe_due(bool probed_this_join, bool captive, bool reads_failing, uint32_t since_ms) {
  if (!probed_this_join)
    return true;
  if (captive)
    return since_ms >= kProbeCaptiveRecheckMs;
  return reads_failing && since_ms >= kProbeFailingRecheckMs;
}

}  // namespace espn
