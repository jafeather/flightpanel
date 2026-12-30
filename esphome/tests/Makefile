# Host tests for the flight display. Needs g++ and the ArduinoJson single
# header next to this file (ArduinoJson.h, version 7.4.3 to match ESPHome).
CXX ?= g++
CXXFLAGS ?= -std=c++17 -O1 -Wall -Wextra -I../components/gameday -I.
# Link the GCC runtime in on Windows. Git Bash puts its own older
# libstdc++-6.dll ahead of the compiler's on PATH, and the mismatched
# runtime faults on the first ifstream.
ifeq ($(OS),Windows_NT)
LDFLAGS += -static
endif

all: build/test_main build/test_networks
	./build/test_main
	./build/test_networks

TESTS = test_main.cpp test_set.cpp test_flights.cpp test_plane_art.cpp test_layout.cpp test_apps.cpp \
	test_logo_decode.cpp test_request_size.cpp test_landmarks.cpp test_sky.cpp test_boot_brand.cpp test_arcade.cpp
SRCS = $(TESTS) ../components/gameday/flights.cpp ../components/gameday/follow.cpp ../components/gameday/weather.cpp ../components/gameday/app_flights.cpp ../components/gameday/plane_art.cpp ../components/gameday/landmarks.cpp ../components/gameday/sky.cpp

# The connect card's QR encoder, in C
QR_OBJ = build/qrcodegen.o
$(QR_OBJ): ../components/gameday/qrcodegen.c ../components/gameday/qrcodegen.h
	@mkdir -p build
	$(CC) -O1 -Wall -Wextra -c $< -o $@

build/test_main: $(SRCS) $(QR_OBJ) $(wildcard ../components/gameday/*.h) $(wildcard ../components/crash_report/*.h) ../components/panel_layout/layouts.h
	@mkdir -p build
	$(CXX) $(CXXFLAGS) $(SRCS) $(QR_OBJ) -o $@ $(LDFLAGS)

build/test_networks: test_networks.cpp ../components/saved_networks/network_list.h
	@mkdir -p build
	$(CXX) $(CXXFLAGS) -I../components/saved_networks test_networks.cpp -o $@ $(LDFLAGS)

# Not in all: palette PNGs through a firmware build's pngle
# PNGLE_DIR names one; LOGO_DIR=<dir> decodes real marks too
PNGLE_DIR ?= $(firstword $(wildcard ../firmware/.esphome/pio_components/idf/*/kikuchan98/pngle/src))
png: build/test_logo_png
	./build/test_logo_png
build/test_logo_png: test_logo_png.cpp logo_png.h ../components/gameday/logo_decode.h ../components/gameday/logo_icon.h
	@mkdir -p build
	@test -n "$(PNGLE_DIR)" || (echo "No pngle: build the firmware once or set PNGLE_DIR" && false)
	$(CC) -O1 -w -I$(PNGLE_DIR) -c $(PNGLE_DIR)/pngle.c -o build/pngle.o
	$(CC) -O1 -w -I$(PNGLE_DIR) -c $(PNGLE_DIR)/miniz.c -o build/miniz.o
	$(CXX) $(CXXFLAGS) -I$(PNGLE_DIR) test_logo_png.cpp build/pngle.o build/miniz.o -o $@ $(LDFLAGS)

# Not part of `all`: fuzzing. fuzz_flights runs mutated flight answers through
# the parsers and the frames; fuzz_set runs mutated set requests through the
# settings page's parser. Both build with the address and undefined behavior
# sanitizers, seeded from fixtures/ (fuzz_seeds.cpp).
# With clang's libFuzzer the run is coverage guided; without it (g++, Apple
# clang) fuzz_main.cpp mutates at random. A crash leaves its input in
# build/crash-* (libFuzzer: timeout-*, oom-* or leak-* for those failures);
# `./build/fuzz_flights build/crash-...` replays it.
#   make fuzz              about a minute, as CI runs it
#   make fuzz-long         30 minutes a target (FUZZ_LONG_TIME seconds)
FUZZ_CXX ?= $(shell command -v clang++ >/dev/null 2>&1 && echo clang++ || echo $(CXX))
FUZZ_TIME ?= 30
FUZZ_LONG_TIME ?= 1800
FUZZ_CXXFLAGS = -std=c++17 -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined \
	-fno-sanitize-recover=all -D_GLIBCXX_ASSERTIONS -I../components/gameday -I.
LIBFUZZER := $(shell echo 'extern "C" int LLVMFuzzerTestOneInput(const unsigned char *, unsigned long) { return 0; }' | \
	$(FUZZ_CXX) -x c++ -fsanitize=fuzzer - -o /dev/null 2>/dev/null && echo yes)
ifeq ($(LIBFUZZER),yes)
FUZZ_ENGINE = -fsanitize=fuzzer
FUZZ_DEPS =
else
FUZZ_ENGINE = fuzz_main.cpp
FUZZ_DEPS = fuzz_main.cpp
endif
PARSER_SRCS = $(filter-out $(TESTS),$(SRCS))
FUZZ_RUN = -max_total_time=$(FUZZ_TIME) -timeout=10 -rss_limit_mb=2048 -artifact_prefix=build/ -print_final_stats=1

build/fuzz_flights: fuzz_flights.cpp $(FUZZ_DEPS) $(QR_OBJ) $(PARSER_SRCS) $(wildcard ../components/gameday/*.h)
	@mkdir -p build
	$(FUZZ_CXX) $(FUZZ_CXXFLAGS) $(FUZZ_ENGINE) fuzz_flights.cpp $(PARSER_SRCS) $(QR_OBJ) -o $@

build/fuzz_set: fuzz_set.cpp $(FUZZ_DEPS) $(QR_OBJ) $(PARSER_SRCS) $(wildcard ../components/gameday/*.h) ../components/panel_layout/layouts.h
	@mkdir -p build
	$(FUZZ_CXX) $(FUZZ_CXXFLAGS) $(FUZZ_ENGINE) fuzz_set.cpp $(PARSER_SRCS) $(QR_OBJ) -o $@

build/fuzz_seeds: fuzz_seeds.cpp $(QR_OBJ) $(PARSER_SRCS) $(wildcard ../components/gameday/*.h)
	@mkdir -p build
	$(CXX) $(CXXFLAGS) fuzz_seeds.cpp $(PARSER_SRCS) $(QR_OBJ) -o $@ $(LDFLAGS)

build/seeds/.done: build/fuzz_seeds $(wildcard fixtures/*.json)
	rm -rf build/seeds
	./build/fuzz_seeds fixtures build/seeds/flights build/seeds/set
	@touch $@

fuzz: build/fuzz_flights build/fuzz_set build/seeds/.done
	@echo "Fuzzing with $(if $(LIBFUZZER),libFuzzer,fuzz_main.cpp) ($(FUZZ_CXX))"
	@mkdir -p build/corpus/flights build/corpus/set
	./build/fuzz_flights $(FUZZ_RUN) build/corpus/flights build/seeds/flights
	./build/fuzz_set $(FUZZ_RUN) -dict=fuzz_set.dict build/corpus/set build/seeds/set

fuzz-long:
	$(MAKE) fuzz FUZZ_TIME=$(FUZZ_LONG_TIME)

# Not part of `all`: unit checks under ASan and UBSan.
# Apple clang's ASan won't start: SANITIZE=undefined.
SANITIZE ?= address,undefined
SAN_CXXFLAGS = -std=c++17 -O1 -g -fno-omit-frame-pointer -fsanitize=$(SANITIZE) -fno-sanitize-recover=all \
	-D_GLIBCXX_ASSERTIONS -I../components/gameday -I.
build/test_main_san: $(SRCS) $(QR_OBJ) $(wildcard ../components/gameday/*.h) $(wildcard ../components/crash_report/*.h) ../components/panel_layout/layouts.h
	@mkdir -p build
	$(FUZZ_CXX) $(SAN_CXXFLAGS) $(SRCS) $(QR_OBJ) -o $@

sanitize: build/test_main_san
	./build/test_main_san

clean:
	rm -rf build
.PHONY: png all clean fuzz fuzz-long sanitize
