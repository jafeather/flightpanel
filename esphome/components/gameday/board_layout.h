// Panel layout math; pure, so host tests compile it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace esphome::gameday {

static const int kPanelPx = 64;   // one panel, each way
static const int kBoardRows = 64;  // the board's height on every arrangement

// spleen_24/32 hold only clock, points and temperature glyphs.
enum class BoardFont : uint8_t { S8, S12, S16, S24, S32 };
// Metrics measured from the fonts' own bitmaps.
inline int font_px(BoardFont f) {
  static const int8_t k[] = {5, 6, 8, 12, 16};
  return k[(int) f];
}
inline int font_rows(BoardFont f) {
  static const int8_t k[] = {8, 12, 16, 24, 32};
  return k[(int) f];
}
inline int font_ink_top(BoardFont f) {
  static const int8_t k[] = {1, 1, 2, 4, 6};
  return k[(int) f];
}
inline int font_ink_bottom(BoardFont f) {
  static const int8_t k[] = {6, 8, 11, 18, 25};
  return k[(int) f];
}
// Lowest inked row, descenders included.
inline int font_desc_bottom(BoardFont f) {
  static const int8_t k[] = {7, 11, 14, 18, 25};
  return k[(int) f];
}

struct Sizes {
  bool clock{false};  // Large clock size
  bool text{false};   // Large text size
};

// A display filling a 2x2 lays out 128 rows.
static const int kTallRows = 128;
inline bool tall_board(int w, int h) { return h >= kTallRows && w < 192; }

// A 2x2 counts as two panels wide.
inline int board_px(int panels) { return panels > 0 ? panels * kPanelPx : kPanelPx; }

// Large text needs 12 rows to cover the ticker.
static const int kGuardRows = 9, kGuardRowsLarge = 12;
inline int guard_rows(bool large_text) { return large_text ? kGuardRowsLarge : kGuardRows; }
inline int guard_line_y(int h, bool large_text = false) { return h - guard_rows(large_text); }
inline int guard_label_y(bool large_text) { return (guard_rows(large_text) - kGuardRows + 1) / 2; }

// The clock card. One panel fits only the digits; AM/PM goes below.
struct ClockCardGeom {
  BoardFont time_font;
  int16_t time_y;
  bool ampm;  // AM or PM under the digits (spleen_8)
  int16_t ampm_y;
  BoardFont sub_font;
  int16_t sub_y;
};

inline ClockCardGeom clock_card_geom(int w, bool large_clock) {
  const bool wide = w >= 128;
  if (!large_clock)
    return wide ? ClockCardGeom{BoardFont::S16, 6, false, 0, BoardFont::S12, 26}
                : ClockCardGeom{BoardFont::S16, 14, false, 0, BoardFont::S8, 34};
  if (!wide)
    return ClockCardGeom{BoardFont::S24, 4, true, 25, BoardFont::S8, 35};
  if (w < 192)
    return ClockCardGeom{BoardFont::S24, 1, false, 0, BoardFont::S12, 24};
  return ClockCardGeom{BoardFont::S32, 0, false, 0, BoardFont::S12, 28};
}

// The Clock page: "09:41 PM" and "Mon, Nov 09"
static const int kPageTimeChars = 8, kPageDateChars = 11, kPageRowGap = 6;
struct ClockPageFonts {
  BoardFont time, date;
};

// Large: the widest fonts that fit, the date full-glyph
inline ClockPageFonts clock_page_fonts(int w, int h, bool large_clock) {
  ClockPageFonts p{BoardFont::S8, BoardFont::S8};
  if (!large_clock)
    return p;
  for (int f = (int) BoardFont::S32; f > (int) BoardFont::S8; f--)
    if (kPageTimeChars * font_px((BoardFont) f) <= w) {
      p.time = (BoardFont) f;
      break;
    }
  for (int f = (int) BoardFont::S16; f > (int) BoardFont::S8; f--)
    if (kPageDateChars * font_px((BoardFont) f) <= w) {
      p.date = (BoardFont) f;
      break;
    }
  while (p.date != BoardFont::S8 && font_rows(p.time) + kPageRowGap + font_rows(p.date) > h)
    p.date = (BoardFont) ((int) p.date - 1);
  while (p.time != BoardFont::S8 && font_rows(p.time) + kPageRowGap + font_rows(p.date) > h)
    p.time = (BoardFont) ((int) p.time - 1);
  return p;
}

inline std::string clock_digits(const std::string &time) { return time.substr(0, time.find(' ')); }
inline std::string clock_ampm(const std::string &time) {
  const size_t sp = time.find(' ');
  return sp == std::string::npos ? std::string() : time.substr(sp + 1);
}

// The centered message and the ticker along the bottom.
inline BoardFont msg_font(int w) { return w >= 128 ? BoardFont::S12 : BoardFont::S8; }
inline BoardFont ticker_font(bool large_text) { return large_text ? BoardFont::S12 : BoardFont::S8; }

}  // namespace esphome::gameday
