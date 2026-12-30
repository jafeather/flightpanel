// Every request line and User-Agent fit the HTTP send buffer.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <string>
#include <vector>

#include "app_flights.h"
#include "flights.h"

namespace {

int checks = 0;
int failures = 0;

#define RCHECK(cond, ...)                         \
  do {                                            \
    checks++;                                     \
    if (!(cond)) {                                \
      failures++;                                 \
      printf("FAIL %s:%d: ", __FILE__, __LINE__); \
      printf(__VA_ARGS__);                        \
      printf("\n");                               \
    }                                             \
  } while (0)

// http_request's buffer_size_tx, 512 when the YAML leaves it out.
int yaml_tx_size(bool &found_file) {
  std::ifstream f("../firmware/gameday-common.yaml");
  found_file = (bool) f;
  std::string line;
  bool in = false;
  while (std::getline(f, line)) {
    if (line.rfind("http_request:", 0) == 0) {
      in = true;
      continue;
    }
    if (!in || line.empty() || line[0] == '#')
      continue;
    if (line[0] != ' ')
      break;
    const size_t at = line.find("buffer_size_tx:");
    if (at != std::string::npos && line.find_first_not_of(' ') == at)
      return atoi(line.c_str() + at + strlen("buffer_size_tx:"));
  }
  return 512;
}

int g_tx = 512;

struct Spare {
  std::string what;
  int left{1 << 30};
};
std::vector<Spare> g_spare;

// The least room each named request had
void note(const char *what, int left) {
  for (Spare &s : g_spare)
    if (s.what == what) {
      if (left < s.left)
        s.left = left;
      return;
    }
  g_spare.push_back({what, left});
}

void fits(const char *what, const std::string &url, const std::string &agent, const char *method = "GET") {
  const size_t host = url.find("://");
  const size_t slash = url.find('/', host == std::string::npos ? 0 : host + 3);
  const std::string path = slash == std::string::npos ? "/" : url.substr(slash);
  const int line = (int) (strlen(method) + 1 + path.size() + strlen(" HTTP/1.1\r\n"));
  const int header = (int) (strlen("User-Agent: ") + agent.size() + strlen("\r\n"));
  // ESP-IDF 5.5.6 sends nothing unless line + header + 3 <= buffer
  const int left = g_tx - (line + header + 3);
  note(what, left);
  RCHECK(left >= 0, "%s misses the %d-byte send buffer by %d bytes (request line %d, User-Agent line %d): %s", what,
         g_tx, -left, line, header, url.c_str());
}

void requests(const std::string &version) {
  static const double kHomes[][2] = {{38.9399, -119.9772}, {-33.8688, 151.2093}, {-89.9999, -179.9999}, {5.0, 5.0}};
  const std::string agent = flights::caller_agent(version);
  for (const auto &h : kHomes) {
    flights::Home home;
    home.lat = (float) h[0];
    home.lon = (float) h[1];
    home.radius_nm = 250;
    fits("Flights fr24", flights::fr24_url(home), espn::kUserAgent);
    fits("Flights adsb.fi", flights::adsbfi_url(home), agent);
    fits("Flights adsb.lol", flights::adsblol_url(home), agent);
  }
  // Every tail number the list holds, each as long as one gets
  char tails[flights::kTails][flights::kTailMax + 1];
  for (auto &t : tails)
    snprintf(t, sizeof t, "%s", "WWWWWWWW");
  fits("Tails adsb.fi", flights::tails_url(flights::Source::ADSBFI, tails), agent);
  fits("Tails adsb.lol", flights::tails_url(flights::Source::ADSBLOL, tails), agent);
  // Google's one-time address after the script's own, at its usual longest
  fits("Calendar", "https://script.googleusercontent.com/macros/echo?user_content_key=" + std::string(1200, 'x'), espn::kUserAgent);
  fits("Flights adsbdb", flights::adsbdb_url("UAL12345"), agent);
}

}  // namespace

int run_request_size_tests(int &total_checks) {
  bool found = false;
  g_tx = yaml_tx_size(found);
  RCHECK(found, "reads ../firmware/gameday-common.yaml");
  // A release's version and a beta's longer one
  for (const char *version : {"2026.12.10", "2026.12.10-beta.999"})
    requests(version);
  if (getenv("REQUEST_SIZE_REPORT") != nullptr)
    for (const Spare &s : g_spare)
      printf("  %-26s %4d of %d bytes to spare\n", s.what.c_str(), s.left, g_tx);
  total_checks += checks;
  return failures;
}
