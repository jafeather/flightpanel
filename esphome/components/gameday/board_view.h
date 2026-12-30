// Board renderer; tested positions live in board_layout.h
#pragma once

#include "esphome/core/defines.h"

#ifdef USE_LVGL

#include <ctime>

#include "esphome/components/image/image.h"
#include "esphome/components/lvgl/lvgl_esphome.h"

#include "apps.h"
#include "board_layout.h"

namespace esphome::gameday {

struct UpdateFields;

// The frame's map, its drawn plane's sky and its fills
struct AppPics {
  ::espn::AppMap map;
  ::espn::AppSky sky;
  uint8_t n_fills{0};
  ::espn::AppFill fills[::espn::kAppFills]{};
};

struct BoardView {
  lv_obj_t *board{nullptr};     // what the display draws
  lv_obj_t *no_board{nullptr};  // the message and the clock card
  lv_obj_t *ticker{nullptr};
  lv_obj_t *msg{nullptr};
  lv_obj_t *clock_time{nullptr};
  lv_obj_t *clock_sub{nullptr};
  lv_obj_t *clock_ampm{nullptr};  // Large clock's AM/PM under digits, one panel only
  // Labels and logos, made on first use
  lv_obj_t *text[::espn::kAppTexts]{};
  lv_obj_t *icon[::espn::kAppIcons]{};
  // Pictures, painted into PSRAM
  struct Art {
    lv_obj_t *obj{nullptr};
    uint8_t *buf{nullptr};
    uint32_t cap{0};
    lv_image_dsc_t dsc{};
    uint32_t key{0};
  };
  Art art[::espn::kAppArt];
  // The fills, one canvas under all
  lv_obj_t *back{nullptr};
  uint16_t *back_buf{nullptr};
  size_t back_px{0};
  uint32_t back_key{0};
  // The radar's map, made on first use
  lv_obj_t *map{nullptr};
  uint16_t *map_buf{nullptr}, *map_next{nullptr};  // shown, and painted
  size_t map_px{0};
  ::espn::AppMap map_shown{};
  // A drawn plane's moving sky, made on first use
  lv_obj_t *sky{nullptr};
  uint16_t *sky_buf{nullptr}, *sky_next{nullptr};  // shown, and painted
  lv_timer_t *sky_timer{nullptr};
  ::espn::AppSky sky_shown{};
  uint32_t sky_t0{0};
  // Worst paint, paint plus blit, display refresh
  uint32_t sky_frames{0}, sky_worst_us{0}, sky_draw_us{0}, sky_refr_us{0};
  uint32_t sky_refr_t0{0};
  bool sky_hooked{false};
  const lv_font_t *f8{nullptr}, *f12{nullptr}, *f16{nullptr}, *f24{nullptr}, *f32{nullptr};
  AppPics *pics{nullptr};  // PSRAM, filled by the component; nullptr draws nothing
  int16_t w{0}, h{64};
  Sizes sizes;              // Clock size and Text size
  bool clock_split{false};  // time shows digits only; AM/PM goes in clock_ampm
};

// Follow-ups board_draw leaves to the page's scripts
struct DrawResult {
  bool ticker_changed{false};  // the ticker has a new line: time its scroll (tt_ticker_timing)
  bool clock_card{false};      // the clock card is up: fill its time (gd_clock_tick)
};

// The bound board, or nullptr before binding
BoardView *board_view();
// Copies bound into PSRAM; nullptr when out of memory
BoardView *board_view_set(const BoardView &bound);
// Builds the clock's AM/PM label, once
void board_build(BoardView &v);
void board_layout(BoardView &v, int w, int h, Sizes sizes);
DrawResult board_draw(BoardView &v, const UpdateFields &f);
// The clock card's time and date, while it shows
void clock_tick(const struct tm &t);

}  // namespace esphome::gameday

#endif  // USE_LVGL
