// The night clock's and the messages' places on each panel.
#include <algorithm>
#include <cstdio>
#include <string>

#include "board_layout.h"

using esphome::gameday::BoardFont;
using esphome::gameday::font_desc_bottom;
using esphome::gameday::font_ink_bottom;
using esphome::gameday::font_ink_top;
using esphome::gameday::font_px;
using esphome::gameday::font_rows;
using esphome::gameday::kBoardRows;

namespace {

int checks = 0;
int failures = 0;

#define LCHECK(cond)                                           \
  do {                                                         \
    checks++;                                                  \
    if (!(cond)) {                                             \
      failures++;                                              \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
    }                                                          \
  } while (0)

#define LCHECK_EQ(a, b)                                                                       \
  do {                                                                                        \
    checks++;                                                                                 \
    const std::string va = (a), vb = (b);                                                     \
    if (va != vb) {                                                                           \
      failures++;                                                                             \
      printf("FAIL %s:%d: %s: \"%s\" != \"%s\"\n", __FILE__, __LINE__, #a, va.c_str(), vb.c_str()); \
    }                                                                                         \
  } while (0)

void test_clock_page() {
  using esphome::gameday::clock_page_fonts;
  using esphome::gameday::ClockPageFonts;
  for (int w : {64, 128, 192, 256})
    for (int h : {64, 128}) {
      const ClockPageFonts n = clock_page_fonts(w, h, false), l = clock_page_fonts(w, h, true);
      LCHECK(n.time == BoardFont::S8 && n.date == BoardFont::S8);  // the theme's own font
      // "09:41 PM" and "Mon, Nov 09" fit the width
      LCHECK(8 * font_px(l.time) <= w && 11 * font_px(l.date) <= w);
      LCHECK(l.date <= BoardFont::S16);  // full glyphs for the day's letters
      LCHECK(font_rows(l.time) + 6 + font_rows(l.date) <= h);
      LCHECK(l.time == (w >= 128 ? BoardFont::S32 : BoardFont::S16));
      LCHECK(l.date == (w >= 128 ? BoardFont::S16 : BoardFont::S8));
    }
}

// The guard's warning line, its words centered between the rows.
void test_guard_line() {
  using esphome::gameday::guard_label_y;
  using esphome::gameday::guard_rows;
  LCHECK(esphome::gameday::guard_line_y(kBoardRows) == 55 && esphome::gameday::guard_line_y(kBoardRows, true) == 52);
  LCHECK(guard_label_y(false) == 0);
  for (bool large : {false, true}) {
    const int above = guard_label_y(large) + font_ink_top(BoardFont::S8);
    const int below = guard_rows(large) - 1 - (guard_label_y(large) + font_ink_bottom(BoardFont::S8));
    LCHECK(below - above >= 0 && below - above <= 1);
  }
}

void test_clock_card() {
  using esphome::gameday::clock_card_geom;
  using esphome::gameday::ClockCardGeom;
  LCHECK_EQ(esphome::gameday::clock_digits("12:45 PM"), "12:45");
  LCHECK_EQ(esphome::gameday::clock_ampm("12:45 PM"), "PM");
  LCHECK_EQ(esphome::gameday::clock_ampm("12:45"), "");
  for (int w : {64, 128, 192, 256})
    for (bool large : {false, true}) {
      const ClockCardGeom c = clock_card_geom(w, large);
      // The widest time, as its label shows it
      const std::string time = c.ampm ? "12:45" : "12:45 PM";
      LCHECK((int) time.size() * font_px(c.time_font) <= w);
      LCHECK(c.time_y + font_ink_top(c.time_font) >= 0);
      int bottom = c.time_y + font_ink_bottom(c.time_font);
      if (c.ampm) {
        LCHECK(c.ampm_y + font_ink_top(BoardFont::S8) > bottom);
        bottom = c.ampm_y + font_desc_bottom(BoardFont::S8);
      }
      LCHECK(c.sub_y + font_ink_top(c.sub_font) > bottom);
      // The date, clear of the last row
      LCHECK(c.sub_y + font_desc_bottom(c.sub_font) < kBoardRows);
      LCHECK(large == (c.time_font != BoardFont::S16));
    }
  LCHECK(clock_card_geom(64, true).ampm && !clock_card_geom(128, true).ampm);
  LCHECK(clock_card_geom(192, true).time_font == BoardFont::S32);
}

}  // namespace

int run_layout_tests(int &total_checks) {
  test_clock_page();
  test_guard_line();
  test_clock_card();
  total_checks += checks;
  printf("%d layout checks, %d failures\n", checks, failures);
  return failures;
}
