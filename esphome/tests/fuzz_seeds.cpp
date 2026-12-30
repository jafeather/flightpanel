// Builds the fuzz seeds from tests/fixtures: each flight answer cut to a few
// planes, so a mutation lands on something the parser reads, and the set
// requests from set_cases.json.
//   fuzz_seeds <fixtures folder> <flight seed folder> <set seed folder>
#include <ArduinoJson.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "land_set.h"

namespace fs = std::filesystem;

static std::string slurp(const fs::path &p) {
  std::ifstream f(p, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

static const size_t kMaxPlanes = 4;

int main(int argc, char **argv) {
  if (argc != 4) {
    fprintf(stderr, "usage: fuzz_seeds <fixtures> <flights out> <set out>\n");
    return 2;
  }
  fs::path fixtures = argv[1], flights_out = argv[2], set_out = argv[3];
  fs::create_directories(flights_out);
  fs::create_directories(set_out);

  size_t flight_seeds = 0;
  for (const auto &e : fs::directory_iterator(fixtures)) {
    if (e.path().filename().string().rfind("flights_", 0) != 0)
      continue;
    std::string json = slurp(e.path());
    JsonDocument doc;
    if (!deserializeJson(doc, json)) {
      for (const char *list : {"ac", "aircraft"}) {
        JsonArray planes = doc[list];
        while (planes.size() > kMaxPlanes)
          planes.remove(kMaxPlanes);
      }
      json.clear();
      serializeJson(doc, json);
    }
    std::ofstream(flights_out / e.path().filename(), std::ios::binary) << json;
    flight_seeds++;
  }

  JsonDocument cases;
  if (deserializeJson(cases, slurp(fixtures / "set_cases.json"))) {
    fprintf(stderr, "set_cases.json does not parse\n");
    return 1;
  }
  size_t set_seeds = 0;
  for (JsonObjectConst c : cases["cases"].as<JsonArrayConst>()) {
    std::string body;
    for (JsonArrayConst kv : c["set"].as<JsonArrayConst>())
      body += (body.empty() ? "" : "&") + std::string(kv[0] | "") + "=" + std::string(kv[1] | "");
    std::ofstream(set_out / ("case_" + std::to_string(set_seeds++) + ".txt"), std::ios::binary) << body;
  }
  const std::vector<uint8_t> land = land_sample();
  std::ofstream(set_out / "landmarks.bin", std::ios::binary).write((const char *) land.data(), (std::streamsize) land.size());
  set_seeds++;
  printf("%zu flight seeds, %zu set seeds\n", flight_seeds, set_seeds);
  return 0;
}
