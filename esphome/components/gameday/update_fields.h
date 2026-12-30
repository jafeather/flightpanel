// What the board shows now, apart from the component
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "esphome/components/image/image.h"

#include "apps.h"

namespace esphome {
namespace gameday {

// With neither board nor clock, the centered message.
struct UpdateFields {
  bool board{false};    // the display's own frame
  bool clock{false};    // the clock card, at night
  std::string message;
  std::string ticker;
  std::vector<::espn::AppText> texts;
  // Its loaded logos, with x, y pairs.
  image::Image *icon_img[::espn::kAppIcons]{};
  int16_t icon_xy[2 * ::espn::kAppIcons]{};
  uint8_t icon_n{0};
  std::vector<::espn::AppArt> art;
};

}  // namespace gameday
}  // namespace esphome
