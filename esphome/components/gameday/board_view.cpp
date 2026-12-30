#include "board_view.h"

#ifdef USE_LVGL

#include <algorithm>
#include <cstring>
#include <new>
#include <string>

#include <esp_heap_caps.h>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include "board_layout.h"
#include "clock_card.h"
#include "landmarks.h"
#include "logo_lru.h"
#include "panel_text.h"
#include "sky.h"
#include "update_fields.h"

namespace esphome::gameday {

namespace {

// The view lives in PSRAM; only this pointer is static
BoardView *page_view = nullptr;

void show(lv_obj_t *o, bool on) {
  if (o == nullptr)
    return;
  if (on)
    lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
  else
    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

void put_pos(lv_obj_t *o, int x, int y) {
  if (o != nullptr)
    lv_obj_set_pos(o, x, y);
}

void put_width(lv_obj_t *o, int w) {
  if (o != nullptr)
    lv_obj_set_width(o, w);
}

void put_size(lv_obj_t *o, int w, int h) {
  if (o != nullptr)
    lv_obj_set_size(o, w, h);
}

void put_font(lv_obj_t *o, const lv_font_t *f) {
  if (o != nullptr && f != nullptr)
    lv_obj_set_style_text_font(o, f, 0);
}

const lv_font_t *font_of(const BoardView &v, BoardFont f) {
  const lv_font_t *p = f == BoardFont::S8    ? v.f8
                       : f == BoardFont::S12 ? v.f12
                       : f == BoardFont::S16 ? v.f16
                       : f == BoardFont::S24 ? v.f24
                                             : v.f32;
  return p != nullptr ? p : v.f16;
}

// An unchanged label is left alone
void put_changed(lv_obj_t *o, const char *t) {
  if (o == nullptr)
    return;
  const char *cur = lv_label_get_text(o);
  if (cur == nullptr || strcmp(cur, t) != 0)
    lv_label_set_text(o, t);
}

void put_color(lv_obj_t *o, uint32_t c) {
  if (o != nullptr)
    lv_obj_set_style_text_color(o, lv_color_hex(c), 0);
}

lv_obj_t *plain_label(lv_obj_t *parent, const lv_font_t *f) {
  lv_obj_t *l = lv_label_create(parent);
  lv_obj_remove_style_all(l);
  lv_obj_set_style_text_font(l, f, 0);
  lv_obj_set_style_text_color(l, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
  lv_label_set_text(l, "");
  return l;
}

// Each label in order; hidden past the frame's
void put_texts(BoardView &v, const UpdateFields &f) {
  const size_t n = f.board ? std::min(f.texts.size(), ::espn::kAppTexts) : 0;
  for (size_t i = 0; i < ::espn::kAppTexts; i++) {
    lv_obj_t *&l = v.text[i];
    if (i >= n) {
      if (l == nullptr)
        break;
      show(l, false);
      continue;
    }
    if (l == nullptr) {
      if (v.board == nullptr || v.f8 == nullptr)
        return;
      l = plain_label(v.board, v.f8);
    }
    const ::espn::AppText &t = f.texts[i];
    const lv_font_t *font = font_of(v, t.font);
    if (lv_obj_get_style_text_font(l, LV_PART_MAIN) != font)
      lv_obj_set_style_text_font(l, font, 0);
    if (lv_obj_get_style_x(l, LV_PART_MAIN) != t.x || lv_obj_get_style_y(l, LV_PART_MAIN) != t.y)
      lv_obj_set_pos(l, t.x, t.y);
    if (lv_obj_get_style_width(l, LV_PART_MAIN) != t.w)
      lv_obj_set_width(l, t.w);
    const lv_text_align_t align = t.align == ::espn::AppAlign::RIGHT    ? LV_TEXT_ALIGN_RIGHT
                                  : t.align == ::espn::AppAlign::CENTER ? LV_TEXT_ALIGN_CENTER
                                                                        : LV_TEXT_ALIGN_LEFT;
    if (lv_obj_get_style_text_align(l, LV_PART_MAIN) != align)
      lv_obj_set_style_text_align(l, align, 0);
    put_color(l, t.color);
    put_changed(l, t.text.c_str());
    show(l, true);
  }
}

// Each logo in order; hidden past the frame's
void put_icons(BoardView &v, const UpdateFields &f) {
  const size_t n = f.board ? std::min((size_t) f.icon_n, ::espn::kAppIcons) : 0;
  for (size_t i = 0; i < ::espn::kAppIcons; i++) {
    lv_obj_t *&o = v.icon[i];
    if (i >= n) {
      if (o == nullptr)
        break;
      show(o, false);
      continue;
    }
    if (o == nullptr) {
      if (v.board == nullptr)
        return;
      o = lv_image_create(v.board);
      lv_obj_remove_style_all(o);
    }
    const lv_image_dsc_t *src = f.icon_img[i]->get_lv_image_dsc();
    if (lv_image_get_src(o) != src)
      ::lv_image_set_src(o, src);
    const int16_t x = f.icon_xy[2 * i], y = f.icon_xy[2 * i + 1];
    if (lv_obj_get_style_x(o, LV_PART_MAIN) != x || lv_obj_get_style_y(o, LV_PART_MAIN) != y)
      lv_obj_set_pos(o, x, y);
    show(o, true);
  }
}

// Bottom up: the fills, the map, the sky
void sink_layers(BoardView &v) {
  for (lv_obj_t *o : {v.sky, v.map, v.back})
    if (o != nullptr)
      lv_obj_move_to_index(o, 0);
}

// The frame's boxes, painted once into one canvas
void put_back(BoardView &v, const UpdateFields &f) {
  const AppPics *pics = v.pics;
  if (!f.board || pics->n_fills == 0) {
    show(v.back, false);
    return;
  }
  int x0 = INT16_MAX, y0 = INT16_MAX, x1 = 0, y1 = 0;
  for (int i = 0; i < pics->n_fills; i++) {
    const ::espn::AppFill &b = pics->fills[i];
    x0 = std::min<int>(x0, std::max<int>(b.x, 0));
    y0 = std::min<int>(y0, std::max<int>(b.y, 0));
    x1 = std::max<int>(x1, std::min<int>(b.x + b.w, v.w));
    y1 = std::max<int>(y1, std::min<int>(b.y + b.h, v.h));
  }
  if (x1 <= x0 || y1 <= y0) {
    show(v.back, false);
    return;
  }
  const int bw = x1 - x0, bh = y1 - y0;
  const size_t n = (size_t) bw * bh;
  if (n > v.back_px) {
    // The canvas goes with its old buffer
    if (v.back != nullptr) {
      lv_obj_delete(v.back);
      v.back = nullptr;
    }
    heap_caps_free(v.back_buf);
    v.back_buf = static_cast<uint16_t *>(heap_caps_malloc(n * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    v.back_px = v.back_buf != nullptr ? n : 0;
    v.back_key = 0;
    if (v.back_buf == nullptr) {
      show(v.back, false);
      return;
    }
  }
  if (v.back == nullptr) {
    if (v.board == nullptr)
      return;
    v.back = lv_canvas_create(v.board);
    lv_obj_remove_flag(v.back, (lv_obj_flag_t) (LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    sink_layers(v);
  }
  const int16_t box[4] = {(int16_t) x0, (int16_t) y0, (int16_t) bw, (int16_t) bh};
  const uint32_t key = ::espn::logo_key(reinterpret_cast<const char *>(pics->fills), sizeof(::espn::AppFill) * pics->n_fills) ^
                       ::espn::logo_key(reinterpret_cast<const char *>(box), sizeof box) ^ pics->n_fills;
  if (key != v.back_key) {
    memset(v.back_buf, 0, n * 2);
    for (int i = 0; i < pics->n_fills; i++) {
      const ::espn::AppFill &b = pics->fills[i];
      const uint16_t c = ::espn::rgb565(b.color);
      for (int y = std::max<int>(b.y, y0); y < std::min<int>(b.y + b.h, y1); y++)
        for (int x = std::max<int>(b.x, x0); x < std::min<int>(b.x + b.w, x1); x++)
          v.back_buf[(y - y0) * bw + (x - x0)] = c;
    }
    lv_canvas_set_buffer(v.back, v.back_buf, bw, bh, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(v.back, x0, y0);
    lv_obj_set_size(v.back, bw, bh);
    lv_obj_invalidate(v.back);
    v.back_key = key;
  }
  show(v.back, true);
}

uint32_t art_key(const ::espn::AppArt &a) {
  const uint32_t v[] = {(uint32_t) (uintptr_t) a.bits, (uint32_t) (a.w | a.h << 8 | a.flip << 16 | a.scale << 17),
                        a.ink[0], a.ink[1], a.ink[2]};
  return ::espn::logo_key(reinterpret_cast<const char *>(v), sizeof(v)) | 1;
}

// Repainted in place: LVGL must not cache it.
static_assert(LV_CACHE_DEF_SIZE == 0, "put_art repaints one buffer; drop it from the image cache");

// The frame's pictures; each repainted only when it changes
void put_art(BoardView &v, const UpdateFields &f) {
  const size_t n = f.board ? std::min(f.art.size(), ::espn::kAppArt) : 0;
  for (size_t i = 0; i < ::espn::kAppArt; i++) {
    BoardView::Art &slot = v.art[i];
    if (i >= n) {
      if (slot.obj == nullptr)
        break;
      show(slot.obj, false);
      continue;
    }
    const ::espn::AppArt &a = f.art[i];
    const uint32_t w = (uint32_t) a.w * a.scale, h = (uint32_t) a.h * a.scale, bytes = w * h * 3;
    // Grown to fit; never shrunk
    if (bytes > slot.cap) {
      uint8_t *buf = static_cast<uint8_t *>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
      if (buf == nullptr)
        return;
      if (slot.obj != nullptr)
        ::lv_image_set_src(slot.obj, nullptr);
      heap_caps_free(slot.buf);
      slot.buf = buf;
      slot.cap = bytes;
      slot.key = 0;
    }
    if (slot.obj == nullptr) {
      if (v.board == nullptr)
        return;
      slot.obj = lv_image_create(v.board);
      lv_obj_remove_style_all(slot.obj);
    }
    const uint32_t key = art_key(a);
    if (key != slot.key) {
      ::espn::app_art_paint(a, slot.buf);
      lv_image_dsc_t &d = slot.dsc;
      d.header.magic = LV_IMAGE_HEADER_MAGIC;
      d.header.cf = LV_COLOR_FORMAT_RGB565A8;
      d.header.w = w;
      d.header.h = h;
      d.header.stride = w * 2;
      d.data_size = bytes;
      d.data = slot.buf;
      ::lv_image_set_src(slot.obj, &d);
      lv_obj_invalidate(slot.obj);
      slot.key = key;
    }
    if (lv_obj_get_style_x(slot.obj, LV_PART_MAIN) != a.x || lv_obj_get_style_y(slot.obj, LV_PART_MAIN) != a.y)
      lv_obj_set_pos(slot.obj, a.x, a.y);
    show(slot.obj, true);
  }
}

// Takes the painted pixels; redraws only the rows that changed
void blit(lv_obj_t *o, uint16_t *shown, const uint16_t *next, int bw, int bh, bool fresh) {
  if (fresh) {
    memcpy(shown, next, (size_t) bw * bh * 2);
    lv_obj_invalidate(o);
    return;
  }
  lv_area_t c;
  lv_obj_get_coords(o, &c);
  // Bands of changed rows, joined over short gaps
  int y0 = -1, y1 = -1, x0 = bw, x1 = -1, bands = 0;
  auto flush = [&]() {
    if (y0 < 0)
      return;
    // LVGL takes screen coordinates: the area's are offset
    lv_area_t a;
    lv_area_set(&a, c.x1 + x0, c.y1 + y0, c.x1 + x1, c.y1 + y1);
    lv_obj_invalidate_area(o, &a);
    bands++;
  };
  for (int y = 0; y < bh; y++) {
    uint16_t *a = shown + (size_t) y * bw;
    const uint16_t *b = next + (size_t) y * bw;
    if (memcmp(a, b, (size_t) bw * 2) == 0)
      continue;
    int l = 0, r = bw - 1;
    while (a[l] == b[l])
      l++;
    while (a[r] == b[r])
      r--;
    memcpy(a + l, b + l, (size_t) (r - l + 1) * 2);
    if (y0 >= 0 && (y - y1 > 3 && bands < 3)) {
      flush();
      y0 = -1;
    }
    if (y0 < 0) {
      y0 = y;
      x0 = l;
      x1 = r;
    }
    x0 = std::min(x0, l);
    x1 = std::max(x1, r);
    y1 = y;
  }
  flush();
}

// The map under the radar; only the pixels that changed redraw
void put_map(BoardView &v, const UpdateFields &f) {
  const ::espn::AppMap &map = v.pics->map;
  if (!f.board || map.w <= 0 || map.h <= 0) {
    show(v.map, false);
    return;
  }
  const size_t n = (size_t) map.w * map.h;
  bool fresh = false;
  if (n > v.map_px) {
    heap_caps_free(v.map_buf);
    heap_caps_free(v.map_next);
    v.map_buf = static_cast<uint16_t *>(heap_caps_malloc(n * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    v.map_next = static_cast<uint16_t *>(heap_caps_malloc(n * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    v.map_px = v.map_buf != nullptr && v.map_next != nullptr ? n : 0;
    if (v.map_px == 0) {
      show(v.map, false);
      return;
    }
    fresh = true;
  }
  if (v.map == nullptr) {
    if (v.board == nullptr)
      return;
    v.map = lv_canvas_create(v.board);
    lv_obj_remove_flag(v.map, (lv_obj_flag_t) (LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    sink_layers(v);
    fresh = true;
  }
  const ::espn::AppMap &was = v.map_shown;
  fresh = fresh || was.w != map.w || was.h != map.h || was.x != map.x || was.y != map.y;
  if (fresh) {
    lv_canvas_set_buffer(v.map, v.map_buf, map.w, map.h, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(v.map, map.x, map.y);
    lv_obj_set_size(v.map, map.w, map.h);
  }
  if (fresh || memcmp(&map, &was, sizeof map) != 0) {
    ::espn::Px565 p;
    p.px = v.map_next;
    p.w = p.stride = map.w;
    p.h = map.h;
    p.clip = ::espn::PxBox{0, 0, map.w, map.h};
    ::espn::map_paint(p, map, ::espn::app_env().land);
    blit(v.map, v.map_buf, v.map_next, map.w, map.h, fresh);
    v.map_shown = map;
  }
  show(v.map, true);
}

// The drawn plane's sky at this moment; still holds its first pose
void sky_draw(BoardView &v, bool fresh) {
  ::espn::AppSky s = v.sky_shown;
  if (::espn::app_env().still)
    s.flags |= ::espn::kSkyStill;
  ::espn::Px565 p;
  p.px = v.sky_next;
  p.w = p.stride = s.w;
  p.h = s.h;
  p.clip = ::espn::PxBox{0, 0, s.w, s.h};
  const uint32_t start = micros();
  ::espn::sky_paint(p, s, millis() - v.sky_t0);
  const uint32_t painted = micros();
  blit(v.sky, v.sky_buf, v.sky_next, s.w, s.h, fresh);
  v.sky_worst_us = std::max(v.sky_worst_us, painted - start);
  v.sky_draw_us = std::max(v.sky_draw_us, micros() - start);
  v.sky_frames++;
}

// The sky's times, when it leaves or changes size
void sky_report(BoardView &v) {
  if (v.sky_frames == 0)
    return;
  ESP_LOGD("gameday.sky", "Sky %ux%u: %u frames, worst paint %u us, paint+blit %u us, refresh %u us",
           (unsigned) v.sky_shown.w, (unsigned) v.sky_shown.h, (unsigned) v.sky_frames, (unsigned) v.sky_worst_us,
           (unsigned) v.sky_draw_us, (unsigned) v.sky_refr_us);
  v.sky_frames = v.sky_worst_us = v.sky_draw_us = v.sky_refr_us = 0;
}

// The display's whole redraw while the sky shows
void sky_refr(lv_event_t *e) {
  BoardView &v = *static_cast<BoardView *>(lv_event_get_user_data(e));
  const uint32_t now = micros();
  if (lv_event_get_code(e) == LV_EVENT_REFR_START) {
    v.sky_refr_t0 = now;
    return;
  }
  if (v.sky_refr_t0 == 0 || v.sky == nullptr || lv_obj_has_flag(v.sky, LV_OBJ_FLAG_HIDDEN))
    return;
  v.sky_refr_us = std::max(v.sky_refr_us, now - v.sky_refr_t0);
  v.sky_refr_t0 = 0;
}

void sky_tick(lv_timer_t *t) {
  BoardView &v = *static_cast<BoardView *>(lv_timer_get_user_data(t));
  // Hidden or another page: rests until the next frame
  if (v.sky == nullptr || lv_obj_has_flag(v.sky, LV_OBJ_FLAG_HIDDEN) ||
      lv_obj_get_screen(v.sky) != lv_screen_active()) {
    lv_timer_pause(t);
    return;
  }
  sky_draw(v, false);
  if (::espn::app_env().still)
    lv_timer_pause(t);
}

// The frame's moving sky, its own canvas and timer
void put_sky(BoardView &v, const UpdateFields &f) {
  const ::espn::AppSky &s = v.pics->sky;
  if (!f.board || s.w == 0 || s.h == 0) {
    sky_report(v);
    show(v.sky, false);
    if (v.sky_timer != nullptr)
      lv_timer_pause(v.sky_timer);
    return;
  }
  if (v.sky_buf == nullptr) {
    const size_t bytes = (size_t) ::espn::kAppSkyMaxW * ::espn::kAppSkyMaxH * 2;
    v.sky_buf = static_cast<uint16_t *>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    v.sky_next = static_cast<uint16_t *>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (v.sky_buf == nullptr || v.sky_next == nullptr) {
      heap_caps_free(v.sky_buf);
      heap_caps_free(v.sky_next);
      v.sky_buf = v.sky_next = nullptr;
      ESP_LOGW("gameday.sky", "No memory for the moving sky: %u bytes", (unsigned) (2 * bytes));
      return;
    }
  }
  if (v.sky == nullptr) {
    if (v.board == nullptr)
      return;
    v.sky = lv_canvas_create(v.board);
    lv_obj_remove_flag(v.sky, (lv_obj_flag_t) (LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    // Under the labels
    sink_layers(v);
    v.sky_shown = ::espn::AppSky();
  }
  if (!v.sky_hooked) {
    lv_display_t *d = lv_obj_get_display(v.sky);
    lv_display_add_event_cb(d, sky_refr, LV_EVENT_REFR_START, &v);
    lv_display_add_event_cb(d, sky_refr, LV_EVENT_REFR_READY, &v);
    v.sky_hooked = true;
  }
  ::espn::AppSky &was = v.sky_shown;
  const bool fresh = lv_obj_has_flag(v.sky, LV_OBJ_FLAG_HIDDEN) || was.x != s.x || was.y != s.y || was.w != s.w ||
                     was.h != s.h;
  if (fresh) {
    lv_canvas_set_buffer(v.sky, v.sky_buf, s.w, s.h, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(v.sky, s.x, s.y);
    lv_obj_set_size(v.sky, s.w, s.h);
  }
  if (memcmp(&s, &was, sizeof s) != 0) {
    // A new box or craft restarts; the rest updates
    if (fresh || was.kind != s.kind || was.flip != s.flip || was.scale != s.scale) {
      if (was.w != s.w || was.h != s.h)
        sky_report(v);
      v.sky_t0 = millis();
    }
    was = s;
  }
  show(v.sky, true);
  sky_draw(v, fresh);
  if (v.sky_timer == nullptr)
    v.sky_timer = lv_timer_create(sky_tick, ::espn::kSkyFrameMs, &v);
  if (v.sky_timer != nullptr && !::espn::app_env().still)
    lv_timer_resume(v.sky_timer);
}

}  // namespace

BoardView *board_view() { return page_view; }

BoardView *board_view_set(const BoardView &bound) {
  if (page_view == nullptr) {
    void *p = heap_caps_malloc_prefer(sizeof(BoardView), 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
    if (p == nullptr)
      return nullptr;
    page_view = new (p) BoardView(bound);
  } else {
    *page_view = bound;
  }
  return page_view;
}

void board_build(BoardView &v) {
  if (v.clock_ampm == nullptr && v.no_board != nullptr && v.clock_time != nullptr) {
    v.clock_ampm = plain_label(v.no_board, v.f8);
    lv_obj_add_flag(v.clock_ampm, LV_OBJ_FLAG_HIDDEN);
  }
}

void board_layout(BoardView &v, int w, int h, Sizes sizes) {
  v.w = (int16_t) w;
  v.h = (int16_t) h;
  v.sizes = sizes;
  put_size(v.no_board, w, h);
  put_size(v.board, w, h);
  // Centered so a three-line wrap still fits one panel
  put_width(v.msg, w);
  put_font(v.msg, font_of(v, msg_font(w)));
  if (v.msg != nullptr)
    lv_obj_align(v.msg, LV_ALIGN_CENTER, 0, 0);
  const ClockCardGeom c = clock_card_geom(w, sizes.clock);
  v.clock_split = c.ampm;
  put_width(v.clock_time, w);
  put_width(v.clock_sub, w);
  put_width(v.clock_ampm, w);
  put_font(v.clock_time, font_of(v, c.time_font));
  put_font(v.clock_sub, font_of(v, c.sub_font));
  put_pos(v.clock_time, 0, c.time_y);
  put_pos(v.clock_sub, 0, c.sub_y);
  put_pos(v.clock_ampm, 0, c.ampm_y);
  if (!c.ampm)
    show(v.clock_ampm, false);
  put_width(v.ticker, w);
  put_pos(v.ticker, 0, h - font_rows(ticker_font(sizes.text)));
}

DrawResult board_draw(BoardView &v, const UpdateFields &f) {
  DrawResult r;
  if (v.pics == nullptr)
    return r;
  // panel_text() so missing glyphs never draw as boxes
  const std::string ticker = panel_text(f.ticker);
  if (v.ticker != nullptr) {
    // Beside the display's own rows only spleen_8 fits
    const BoardFont font = f.board ? BoardFont::S8 : ticker_font(v.sizes.text);
    const lv_font_t *tf = font_of(v, font);
    if (tf != nullptr && lv_obj_get_style_text_font(v.ticker, LV_PART_MAIN) != tf) {
      lv_obj_set_style_text_font(v.ticker, tf, 0);
      r.ticker_changed = true;
    }
    const int ty = v.h - font_rows(font);
    if (lv_obj_get_style_y(v.ticker, LV_PART_MAIN) != ty)
      lv_obj_set_y(v.ticker, ty);
    const char *cur = lv_label_get_text(v.ticker);
    if (cur == nullptr || ticker != cur) {
      lv_label_set_text(v.ticker, ticker.c_str());
      r.ticker_changed = true;
    }
    // Whichever container shows keeps it scrolling
    lv_obj_t *host = f.board ? v.board : v.no_board;
    if (host != nullptr && lv_obj_get_parent(v.ticker) != host)
      lv_obj_set_parent(v.ticker, host);
  }
  show(v.no_board, !f.board);
  show(v.board, f.board);
  put_back(v, f);
  put_texts(v, f);
  put_icons(v, f);
  put_art(v, f);
  put_map(v, f);
  put_sky(v, f);
  if (f.clock) {
    put_color(v.clock_time, ::espn::kClockColor);
    put_color(v.clock_ampm, ::espn::kClockColor);
    r.clock_card = true;
  } else {
    put_changed(v.msg, panel_text(f.message).c_str());
  }
  show(v.msg, !f.clock);
  show(v.clock_time, f.clock);
  show(v.clock_sub, f.clock);
  show(v.clock_ampm, f.clock && v.clock_split);
  return r;
}

void clock_tick(const struct tm &t) {
  BoardView *v = page_view;
  if (v == nullptr || v->clock_time == nullptr || lv_obj_has_flag(v->clock_time, LV_OBJ_FLAG_HIDDEN))
    return;
  // Rewritten only on change, so once a minute
  const std::string time = ::espn::clock_time_text(t);
  put_changed(v->clock_time, v->clock_split ? clock_digits(time).c_str() : time.c_str());
  put_changed(v->clock_ampm, clock_ampm(time).c_str());
  put_changed(v->clock_sub, ::espn::clock_date_text(t).c_str());
}

}  // namespace esphome::gameday

#endif  // USE_LVGL
